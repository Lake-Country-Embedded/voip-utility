/*
 * voip-utility - SIP VoIP Testing Utility
 * D-Bus control daemon implementation (sd-bus + sd-event).
 */

#include "daemon/dbus_service.h"
#include "core/sip_ua.h"
#include "core/account.h"
#include "core/call.h"
#include "core/dtmf.h"
#include "core/media.h"
#include "core/event_bus.h"
#include "core/media_tap.h"
#include "util/log.h"
#include "util/time_util.h"

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/epoll.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

/* Per-call live analysis tap tracking. */
typedef struct {
    int call_id;
    vu_media_tap_t *tap;
} tap_slot_t;

typedef struct {
    sd_bus *bus;
    sd_event *event;
    vu_event_bus_t *evbus;
    const vu_config_t *config;

    vu_account_manager_t acc_mgr;
    vu_call_manager_t call_mgr;

    tap_slot_t taps[VU_MAX_CALLS];
    uint64_t last_level_ms;
} vu_daemon_t;

static vu_daemon_t g_daemon;

/* ------------------------------------------------------------------ helpers */

static const char *status_name(int cs)
{
    switch (cs) {
    case VU_CS_IDLE:         return "idle";
    case VU_CS_CALLING:      return "calling";
    case VU_CS_RINGING:      return "ringing";
    case VU_CS_CONNECTED:    return "connected";
    case VU_CS_DISCONNECTED: return "disconnected";
    default:                 return "unknown";
    }
}

static int map_call_state(int pjsip_state)
{
    switch (pjsip_state) {
    case PJSIP_INV_STATE_CALLING:      return VU_CS_CALLING;
    case PJSIP_INV_STATE_INCOMING:     return VU_CS_CALLING;
    case PJSIP_INV_STATE_EARLY:        return VU_CS_RINGING;
    case PJSIP_INV_STATE_CONNECTING:   return VU_CS_CALLING;
    case PJSIP_INV_STATE_CONFIRMED:    return VU_CS_CONNECTED;
    case PJSIP_INV_STATE_DISCONNECTED: return VU_CS_DISCONNECTED;
    default:                           return VU_CS_IDLE;
    }
}

static void tap_attach(vu_daemon_t *d, int call_id)
{
    for (int i = 0; i < VU_MAX_CALLS; i++)
        if (d->taps[i].tap && d->taps[i].call_id == call_id) return;  /* already */

    vu_call_t *call = vu_call_find_by_pjsua_id(&d->call_mgr, call_id);
    if (!call) return;

    vu_beep_config_t bc = d->config->beep;
    vu_media_tap_t *tap = vu_media_tap_create(d->evbus, 16000, 512, &bc, call_id);
    if (!tap) return;
    if (vu_media_start_tap(call, tap) != VU_OK) {
        vu_media_tap_destroy(tap);
        return;
    }
    for (int i = 0; i < VU_MAX_CALLS; i++) {
        if (!d->taps[i].tap) { d->taps[i].tap = tap; d->taps[i].call_id = call_id; return; }
    }
    /* No slot (shouldn't happen): detach + destroy. */
    vu_media_stop_tap(call);
    vu_media_tap_destroy(tap);
}

static void tap_detach(vu_daemon_t *d, int call_id)
{
    for (int i = 0; i < VU_MAX_CALLS; i++) {
        if (d->taps[i].tap && d->taps[i].call_id == call_id) {
            /* The call's DISCONNECTED cleanup already removed the conf port;
             * just destroy the tap object (joins its analysis thread). */
            vu_media_tap_destroy(d->taps[i].tap);
            d->taps[i].tap = NULL;
            d->taps[i].call_id = 0;
            return;
        }
    }
}

static void tap_detach_all(vu_daemon_t *d)
{
    for (int i = 0; i < VU_MAX_CALLS; i++) {
        if (d->taps[i].tap) {
            vu_media_tap_destroy(d->taps[i].tap);
            d->taps[i].tap = NULL;
        }
    }
}

/* --------------------------------------------------------- PJSUA callbacks */

static void d_on_incoming(int call_id, const char *from, const char *to)
{
    vu_call_t *call = vu_call_find_by_pjsua_id(&g_daemon.call_mgr, call_id);
    if (!call) {
        pjsua_call_info ci;
        pjsua_call_get_info(call_id, &ci);
        vu_call_on_incoming(&g_daemon.call_mgr, call_id, &ci);
    }
    vu_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = VU_EV_INCOMING_CALL;
    e.call_id = call_id;
    e.ts_ms = vu_time_now_ms();
    strncpy(e.u.incoming.from, from ? from : "", sizeof(e.u.incoming.from) - 1);
    strncpy(e.u.incoming.to, to ? to : "", sizeof(e.u.incoming.to) - 1);
    vu_event_bus_push(g_daemon.evbus, &e);
}

static void d_on_call_state(int call_id, int state, int code, const char *reason)
{
    (void)reason;
    int cs = map_call_state(state);
    vu_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = VU_EV_CALL_STATE;
    e.call_id = call_id;
    e.ts_ms = vu_time_now_ms();
    e.u.call_state.state = cs;
    e.u.call_state.last_status = code;
    vu_event_bus_push(g_daemon.evbus, &e);

    if (cs == VU_CS_DISCONNECTED) {
        vu_event_t end;
        memset(&end, 0, sizeof(end));
        end.type = VU_EV_CALL_ENDED;
        end.call_id = call_id;
        end.ts_ms = e.ts_ms;
        end.u.ended.code = code;
        vu_event_bus_push(g_daemon.evbus, &end);
    }
}

static void d_on_media_state(int call_id, int media_status)
{
    vu_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = VU_EV_MEDIA_STATE;
    e.call_id = call_id;
    e.ts_ms = vu_time_now_ms();
    e.u.media_state.media_status = media_status;
    vu_event_bus_push(g_daemon.evbus, &e);
}

static void d_on_dtmf(int call_id, char digit, int duration_ms,
                      vu_dtmf_method_t method)
{
    vu_event_t e;
    memset(&e, 0, sizeof(e));
    e.type = VU_EV_DTMF;
    e.call_id = call_id;
    e.ts_ms = vu_time_now_ms();
    e.u.dtmf.digit = digit;
    e.u.dtmf.duration_ms = duration_ms;
    e.u.dtmf.method = (int)method;
    vu_event_bus_push(g_daemon.evbus, &e);
}

/* --------------------------------------------------- event bus -> signals */

static void handle_event(vu_daemon_t *d, const vu_event_t *ev)
{
    switch (ev->type) {
    case VU_EV_CALL_STATE:
        sd_bus_emit_signal(d->bus, VU_DBUS_PATH, VU_DBUS_IFACE, "CallStateChanged",
                           "is", ev->call_id, status_name(ev->u.call_state.state));
        break;
    case VU_EV_MEDIA_STATE:
        if (ev->u.media_state.media_status == PJSUA_CALL_MEDIA_ACTIVE)
            tap_attach(d, ev->call_id);
        break;
    case VU_EV_INCOMING_CALL:
        sd_bus_emit_signal(d->bus, VU_DBUS_PATH, VU_DBUS_IFACE, "IncomingCall",
                           "iss", ev->call_id, ev->u.incoming.from, ev->u.incoming.to);
        break;
    case VU_EV_DTMF: {
        char digit[2] = { ev->u.dtmf.digit, '\0' };
        sd_bus_emit_signal(d->bus, VU_DBUS_PATH, VU_DBUS_IFACE, "DtmfReceived",
                           "issi", ev->call_id, digit,
                           vu_dtmf_method_name((vu_dtmf_method_t)ev->u.dtmf.method),
                           ev->u.dtmf.duration_ms);
        break;
    }
    case VU_EV_BEEP:
        sd_bus_emit_signal(d->bus, VU_DBUS_PATH, VU_DBUS_IFACE, "BeepDetected",
                           "iddd", ev->call_id, ev->u.beep.frequency_hz,
                           ev->u.beep.duration_sec, ev->u.beep.avg_level_db);
        break;
    case VU_EV_MEDIA_LEVEL: {
        /* Throttle: level events arrive ~60/s; emit at most ~2/s. */
        uint64_t now = vu_time_now_ms();
        if (now - d->last_level_ms >= 500) {
            d->last_level_ms = now;
            sd_bus_emit_signal(d->bus, VU_DBUS_PATH, VU_DBUS_IFACE, "MediaLevel",
                               "idb", ev->call_id, (double)ev->u.level.rms_db,
                               ev->u.level.silence);
        }
        break;
    }
    case VU_EV_CALL_ENDED:
        sd_bus_emit_signal(d->bus, VU_DBUS_PATH, VU_DBUS_IFACE, "CallEnded",
                           "ii", ev->call_id, ev->u.ended.code);
        tap_detach(d, ev->call_id);
        break;
    default:
        break;
    }
}

static int on_evbus_readable(sd_event_source *s, int fd, uint32_t revents, void *userdata)
{
    (void)s; (void)fd; (void)revents;
    vu_daemon_t *d = userdata;
    vu_event_t ev;
    while (vu_event_bus_try_pop(d->evbus, &ev)) {
        handle_event(d, &ev);
    }
    return 0;
}

/* ------------------------------------------------------- D-Bus methods */

static int m_register_account(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    (void)e;
    vu_daemon_t *d = userdata;
    const char *id = NULL;
    int r = sd_bus_message_read(m, "s", &id);
    if (r < 0) return r;

    vu_account_t *acc = vu_account_find(&d->acc_mgr, id);
    if (!acc) return sd_bus_reply_method_return(m, "b", 0);
    bool ok = (vu_account_register(acc) == VU_OK);
    return sd_bus_reply_method_return(m, "b", ok);
}

static int m_make_call(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    (void)e;
    vu_daemon_t *d = userdata;
    const char *account = NULL, *uri = NULL;
    int r = sd_bus_message_read(m, "ss", &account, &uri);
    if (r < 0) return r;

    vu_account_t *acc = vu_account_find(&d->acc_mgr, account);
    if (!acc) return sd_bus_reply_method_return(m, "i", -1);
    vu_call_t *call = vu_call_make(&d->call_mgr, acc, uri);
    return sd_bus_reply_method_return(m, "i", call ? call->pjsua_id : -1);
}

static int m_answer(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    (void)e;
    vu_daemon_t *d = userdata;
    int call_id = 0, code = 200;
    int r = sd_bus_message_read(m, "ii", &call_id, &code);
    if (r < 0) return r;
    vu_call_t *c = vu_call_find_by_pjsua_id(&d->call_mgr, call_id);
    bool ok = c && vu_call_answer(c, code ? code : 200) == VU_OK;
    return sd_bus_reply_method_return(m, "b", ok);
}

static int m_hangup(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    (void)e;
    vu_daemon_t *d = userdata;
    int call_id = 0, code = 200;
    int r = sd_bus_message_read(m, "ii", &call_id, &code);
    if (r < 0) return r;
    vu_call_t *c = vu_call_find_by_pjsua_id(&d->call_mgr, call_id);
    bool ok = c && vu_call_hangup(c, code ? code : 200) == VU_OK;
    return sd_bus_reply_method_return(m, "b", ok);
}

static int m_send_dtmf(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    (void)e;
    vu_daemon_t *d = userdata;
    int call_id = 0;
    const char *digits = NULL;
    int r = sd_bus_message_read(m, "is", &call_id, &digits);
    if (r < 0) return r;
    vu_call_t *c = vu_call_find_by_pjsua_id(&d->call_mgr, call_id);
    bool ok = c && vu_dtmf_send(c, digits, NULL) == VU_OK;
    return sd_bus_reply_method_return(m, "b", ok);
}

/* SendDtmfWith(call, digits, method, duration_ms): method "" and duration 0
 * keep the defaults. */
static int m_send_dtmf_with(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    vu_daemon_t *d = userdata;
    int call_id = 0, duration_ms = 0;
    const char *digits = NULL, *method = NULL;
    int r = sd_bus_message_read(m, "issi", &call_id, &digits, &method, &duration_ms);
    if (r < 0) return r;
    vu_dtmf_opts_t opts = vu_dtmf_default_opts();
    if (method && *method && !vu_dtmf_method_parse(method, &opts.method)) {
        return sd_bus_error_setf(e, SD_BUS_ERROR_INVALID_ARGS,
                                 "unknown DTMF method '%s'", method);
    }
    if (duration_ms > 0) opts.duration_ms = duration_ms;
    vu_call_t *c = vu_call_find_by_pjsua_id(&d->call_mgr, call_id);
    bool ok = c && vu_dtmf_send(c, digits, &opts) == VU_OK;
    return sd_bus_reply_method_return(m, "b", ok);
}

static int m_play_file(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    (void)e;
    vu_daemon_t *d = userdata;
    int call_id = 0;
    const char *path = NULL;
    int r = sd_bus_message_read(m, "is", &call_id, &path);
    if (r < 0) return r;
    vu_call_t *c = vu_call_find_by_pjsua_id(&d->call_mgr, call_id);
    bool ok = c && vu_media_play_file(c, path, false) >= 0;
    return sd_bus_reply_method_return(m, "b", ok);
}

static int m_start_record(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    (void)e;
    vu_daemon_t *d = userdata;
    int call_id = 0;
    const char *path = NULL;
    int r = sd_bus_message_read(m, "is", &call_id, &path);
    if (r < 0) return r;
    vu_call_t *c = vu_call_find_by_pjsua_id(&d->call_mgr, call_id);
    bool ok = c && vu_media_start_recording(c, path) == VU_OK;
    return sd_bus_reply_method_return(m, "b", ok);
}

static int m_stop_record(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    (void)e;
    vu_daemon_t *d = userdata;
    int call_id = 0;
    int r = sd_bus_message_read(m, "i", &call_id);
    if (r < 0) return r;
    vu_call_t *c = vu_call_find_by_pjsua_id(&d->call_mgr, call_id);
    if (c) vu_media_stop_recording(c);
    return sd_bus_reply_method_return(m, "b", c != NULL);
}

static int m_get_sip_port(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    (void)userdata; (void)e;
    return sd_bus_reply_method_return(m, "q", vu_ua_get_udp_port());
}

static int m_list_calls(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    (void)e;
    vu_daemon_t *d = userdata;
    sd_bus_message *reply = NULL;
    int r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'a', "(isss)");
    if (r < 0) return r;
    for (int i = 0; i < VU_MAX_CALLS; i++) {
        vu_call_t *c = &d->call_mgr.calls[i];
        if (c->pjsua_id == PJSUA_INVALID_ID) continue;
        sd_bus_message_append(reply, "(isss)", c->pjsua_id,
                              vu_call_state_name(c->state),
                              c->remote_uri, c->account_id);
    }
    r = sd_bus_message_close_container(reply);
    if (r < 0) return r;
    r = sd_bus_send(NULL, reply, NULL);
    sd_bus_message_unref(reply);
    return r;
}

static int m_get_call(sd_bus_message *m, void *userdata, sd_bus_error *e)
{
    (void)e;
    vu_daemon_t *d = userdata;
    int call_id = 0;
    int r = sd_bus_message_read(m, "i", &call_id);
    if (r < 0) return r;
    vu_call_t *c = vu_call_find_by_pjsua_id(&d->call_mgr, call_id);
    if (!c) {
        return sd_bus_reply_method_return(m, "bisssxxx", 0, call_id, "none", "", "",
                                          (int64_t)0, (int64_t)0, (int64_t)0);
    }
    return sd_bus_reply_method_return(m, "bisssxxx", 1, c->pjsua_id,
                                      vu_call_state_name(c->state),
                                      c->remote_uri, c->account_id,
                                      (int64_t)c->start_time_ms,
                                      (int64_t)c->connect_time_ms,
                                      (int64_t)c->end_time_ms);
}

static const sd_bus_vtable manager_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("RegisterAccount", "s",  "b", m_register_account, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("MakeCall",        "ss", "i", m_make_call,        SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Answer",          "ii", "b", m_answer,           SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Hangup",          "ii", "b", m_hangup,           SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SendDtmf",        "is", "b", m_send_dtmf,        SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SendDtmfWith",    "issi", "b", m_send_dtmf_with, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("PlayFile",        "is", "b", m_play_file,        SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("StartRecord",     "is", "b", m_start_record,     SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("StopRecord",      "i",  "b", m_stop_record,      SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ListCalls",       "",   "a(isss)", m_list_calls, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetCall",         "i",  "bisssxxx", m_get_call,  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetSipPort",      "",   "q", m_get_sip_port,     SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("CallStateChanged", "is",  0),
    SD_BUS_SIGNAL("IncomingCall",     "iss", 0),
    SD_BUS_SIGNAL("DtmfReceived",     "issi", 0),
    SD_BUS_SIGNAL("BeepDetected",     "iddd", 0),
    SD_BUS_SIGNAL("MediaLevel",       "idb", 0),
    SD_BUS_SIGNAL("CallEnded",        "ii",  0),
    SD_BUS_VTABLE_END
};

static int on_signal(sd_event_source *s, const struct signalfd_siginfo *si, void *userdata)
{
    (void)s; (void)si; (void)userdata;
    VU_LOG_INFO("Daemon: received termination signal, shutting down");
    return sd_event_exit(g_daemon.event, 0);
}

/* ---------------------------------------------------------------- lifecycle */

vu_error_t vu_daemon_run(const vu_config_t *config, bool system_bus,
                         const char *bus_name, uint16_t sip_port,
                         const char *codecs)
{
    if (!bus_name || !*bus_name) bus_name = VU_DBUS_NAME;

    /* SIGINT/SIGTERM go to the event loop. Block them before the UA starts its
     * threads so every thread inherits the mask; otherwise the kernel hands the
     * signal to a worker thread and the loop never sees it. */
    sigset_t ss;
    sigemptyset(&ss);
    sigaddset(&ss, SIGINT);
    sigaddset(&ss, SIGTERM);
    sigprocmask(SIG_BLOCK, &ss, NULL);

    memset(&g_daemon, 0, sizeof(g_daemon));
    g_daemon.config = config;

    /* Init the SIP UA (TLS config from the loaded config). */
    vu_ua_config_t ua_cfg = vu_ua_default_config();
    strncpy(ua_cfg.tls_ca_file, config->tls_ca_file, sizeof(ua_cfg.tls_ca_file) - 1);
    strncpy(ua_cfg.tls_cert_file, config->tls_cert_file, sizeof(ua_cfg.tls_cert_file) - 1);
    strncpy(ua_cfg.tls_key_file, config->tls_key_file, sizeof(ua_cfg.tls_key_file) - 1);
    ua_cfg.tls_verify_server = config->tls_verify_server;
    ua_cfg.sip_port = sip_port;
    if (vu_ua_init(&ua_cfg) != VU_OK) {
        VU_LOG_ERROR("Daemon: failed to initialize SIP UA");
        return VU_ERR_SIP_INIT;
    }
    if (codecs && vu_ua_set_codec_filter(codecs) != VU_OK) {
        VU_LOG_ERROR("Daemon: failed to apply codec filter '%s'", codecs);
        vu_ua_shutdown();
        return VU_ERR_INVALID_ARG;
    }
    VU_LOG_INFO("Daemon: SIP UDP transport on port %u", vu_ua_get_udp_port());

    g_daemon.evbus = vu_event_bus_create();
    if (!g_daemon.evbus) { vu_ua_shutdown(); return VU_ERR_NO_MEMORY; }

    vu_ua_callbacks_t cb = {0};
    cb.on_incoming_call = d_on_incoming;
    cb.on_call_state = d_on_call_state;
    cb.on_call_media_state = d_on_media_state;
    cb.on_dtmf_digit = d_on_dtmf;
    vu_ua_set_callbacks(&cb);

    vu_account_manager_init(&g_daemon.acc_mgr, config);
    vu_call_manager_init(&g_daemon.call_mgr);
    vu_ua_set_account_manager(&g_daemon.acc_mgr);
    vu_ua_set_call_manager(&g_daemon.call_mgr);

    /* Register configured accounts (best effort). */
    vu_account_register_all(&g_daemon.acc_mgr);

    vu_error_t result = VU_OK;
    sd_bus_slot *vtable_slot = NULL;
    sd_event_source *io_src = NULL;
    int r;

    r = system_bus ? sd_bus_open_system(&g_daemon.bus) : sd_bus_open_user(&g_daemon.bus);
    if (r < 0) {
        VU_LOG_ERROR("Daemon: failed to connect to %s bus: %s",
                     system_bus ? "system" : "user", strerror(-r));
        result = VU_ERR_IO;
        goto cleanup;
    }

    r = sd_bus_add_object_vtable(g_daemon.bus, &vtable_slot, VU_DBUS_PATH, VU_DBUS_IFACE,
                                 manager_vtable, &g_daemon);
    if (r < 0) { result = VU_ERR_IO; goto cleanup; }

    r = sd_bus_request_name(g_daemon.bus, bus_name, 0);
    if (r < 0) {
        VU_LOG_ERROR("Daemon: failed to acquire name %s: %s (already running?)",
                     bus_name, strerror(-r));
        result = VU_ERR_BUSY;
        goto cleanup;
    }

    r = sd_event_new(&g_daemon.event);
    if (r < 0) { result = VU_ERR_IO; goto cleanup; }

    r = sd_bus_attach_event(g_daemon.bus, g_daemon.event, SD_EVENT_PRIORITY_NORMAL);
    if (r < 0) { result = VU_ERR_IO; goto cleanup; }

    /* Wake the loop when the internal event bus has events to drain. */
    r = sd_event_add_io(g_daemon.event, &io_src, vu_event_bus_fd(g_daemon.evbus),
                        EPOLLIN, on_evbus_readable, &g_daemon);
    if (r < 0) { result = VU_ERR_IO; goto cleanup; }

    sd_event_add_signal(g_daemon.event, NULL, SIGINT, on_signal, &g_daemon);
    sd_event_add_signal(g_daemon.event, NULL, SIGTERM, on_signal, &g_daemon);

    VU_LOG_INFO("Daemon: ready on %s (%s bus). Ctrl+C to stop.",
                bus_name, system_bus ? "system" : "session");

    r = sd_event_loop(g_daemon.event);
    if (r < 0) {
        VU_LOG_ERROR("Daemon: event loop exited with error: %s", strerror(-r));
        result = VU_ERR_IO;
    }

cleanup:
    VU_LOG_INFO("Daemon: shutting down");
    vu_call_hangup_all(&g_daemon.call_mgr);
    vu_ua_poll(300);
    tap_detach_all(&g_daemon);

    if (io_src) sd_event_source_unref(io_src);
    if (vtable_slot) sd_bus_slot_unref(vtable_slot);
    if (g_daemon.bus) sd_bus_unref(g_daemon.bus);
    if (g_daemon.event) sd_event_unref(g_daemon.event);

    vu_ua_set_call_manager(NULL);
    vu_ua_set_account_manager(NULL);
    vu_call_manager_cleanup(&g_daemon.call_mgr);
    vu_account_manager_cleanup(&g_daemon.acc_mgr);

    if (g_daemon.evbus) vu_event_bus_destroy(g_daemon.evbus);
    vu_ua_shutdown();
    return result;
}
