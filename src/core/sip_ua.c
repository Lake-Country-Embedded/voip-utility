/*
 * voip-utility - SIP VoIP Testing Utility
 * SIP User Agent implementation
 */

#include "core/sip_ua.h"
#include "core/account.h"
#include "core/call.h"
#include "core/dtmf.h"
#include "core/dtmf_media.h"
#include "util/log.h"
#include "util/error.h"
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>

/* Global UA state */
static struct {
    vu_ua_state_t state;
    vu_ua_callbacks_t callbacks;
    vu_account_manager_t *acc_mgr;
    vu_call_manager_t *call_mgr;
    pj_caching_pool cp;
    pj_pool_t *pool;
    pjsua_transport_id udp_transport_id;
    pjsua_transport_id tcp_transport_id;
    pjsua_transport_id tls_transport_id;
    bool initialized;
} g_ua = {
    .udp_transport_id = -1,
    .tcp_transport_id = -1,
    .tls_transport_id = -1,
};

/* Forward declarations for PJSUA callbacks */
static void on_reg_state(pjsua_acc_id acc_id);
static void on_incoming_call(pjsua_acc_id acc_id, pjsua_call_id call_id,
                             pjsip_rx_data *rdata);
static void on_call_state(pjsua_call_id call_id, pjsip_event *e);
static void on_call_media_state(pjsua_call_id call_id);
static void on_dtmf_event(pjsua_call_id call_id, const pjsua_dtmf_event *event);
static void on_call_tsx_state(pjsua_call_id call_id, pjsip_transaction *tsx, pjsip_event *e);
static pjsip_redirect_op on_call_redirected(pjsua_call_id call_id,
                                            const pjsip_uri *target,
                                            const pjsip_event *e);

static bool g_follow_redirects;

void vu_ua_set_follow_redirects(bool follow)
{
    g_follow_redirects = follow;
}

vu_ua_config_t vu_ua_default_config(void)
{
    vu_ua_config_t config = {
        .sip_port = 0,           /* Auto-select */
        .rtp_port_start = 4000,
        .rtp_port_count = 100,
        .use_null_audio = true,  /* No sound device by default */
        .log_level = 3,
        .tls_verify_server = false
    };
    return config;
}

vu_error_t vu_ua_init(const vu_ua_config_t *config)
{
    if (g_ua.initialized) {
        VU_SET_ERROR(VU_ERR_ALREADY_INITIALIZED, "UA already initialized");
        return VU_ERR_ALREADY_INITIALIZED;
    }

    vu_ua_config_t cfg = config ? *config : vu_ua_default_config();
    pj_status_t status;

    g_ua.state = VU_UA_STATE_INITIALIZING;

    /* Create PJSUA */
    status = pjsua_create();
    if (status != PJ_SUCCESS) {
        VU_SET_PJSIP_ERROR(VU_ERR_SIP_INIT, status, "pjsua_create failed");
        g_ua.state = VU_UA_STATE_UNINITIALIZED;
        return VU_ERR_SIP_INIT;
    }

    /* Configure PJSUA */
    pjsua_config ua_cfg;
    pjsua_logging_config log_cfg;
    pjsua_media_config media_cfg;

    pjsua_config_default(&ua_cfg);
    pjsua_logging_config_default(&log_cfg);
    pjsua_media_config_default(&media_cfg);

    /* Set callbacks */
    ua_cfg.cb.on_reg_state = on_reg_state;
    ua_cfg.cb.on_incoming_call = on_incoming_call;
    ua_cfg.cb.on_call_state = on_call_state;
    ua_cfg.cb.on_call_media_state = on_call_media_state;
    ua_cfg.cb.on_dtmf_event = on_dtmf_event;
    ua_cfg.cb.on_call_tsx_state = on_call_tsx_state;
    if (g_follow_redirects) {
        ua_cfg.cb.on_call_redirected = on_call_redirected;
    }

    /* Configure logging */
    log_cfg.level = cfg.log_level;
    log_cfg.console_level = cfg.log_level;
    log_cfg.msg_logging = PJ_FALSE;

    /* Configure media */
    media_cfg.clock_rate = 16000;
    media_cfg.snd_clock_rate = 16000;
    media_cfg.no_vad = PJ_TRUE;
    media_cfg.ec_tail_len = 0;

    /* Initialize PJSUA */
    status = pjsua_init(&ua_cfg, &log_cfg, &media_cfg);
    if (status != PJ_SUCCESS) {
        VU_SET_PJSIP_ERROR(VU_ERR_SIP_INIT, status, "pjsua_init failed");
        pjsua_destroy();
        g_ua.state = VU_UA_STATE_UNINITIALIZED;
        return VU_ERR_SIP_INIT;
    }

    /* Add UDP transport - bind to 0.0.0.0 for IPv4 */
    pjsua_transport_config transport_cfg;
    pjsua_transport_config_default(&transport_cfg);
    transport_cfg.port = cfg.sip_port;
    /* Explicitly bind to all IPv4 interfaces */
    transport_cfg.bound_addr = pj_str("0.0.0.0");

    status = pjsua_transport_create(PJSIP_TRANSPORT_UDP, &transport_cfg,
                                     &g_ua.udp_transport_id);
    if (status != PJ_SUCCESS) {
        VU_SET_PJSIP_ERROR(VU_ERR_SIP_TRANSPORT, status, "Failed to create UDP transport");
        pjsua_destroy();
        g_ua.state = VU_UA_STATE_UNINITIALIZED;
        return VU_ERR_SIP_TRANSPORT;
    }
    VU_LOG_DEBUG("Created UDP transport with ID %d", g_ua.udp_transport_id);

    /* Add TCP transport */
    {
        pjsua_transport_config tcp_cfg;
        pjsua_transport_config_default(&tcp_cfg);
        tcp_cfg.port = 0;  /* Auto-select */
        tcp_cfg.bound_addr = pj_str("0.0.0.0");

        status = pjsua_transport_create(PJSIP_TRANSPORT_TCP, &tcp_cfg,
                                         &g_ua.tcp_transport_id);
        if (status != PJ_SUCCESS) {
            VU_LOG_WARN("Failed to create TCP transport (status %d), TCP will be unavailable",
                        status);
            g_ua.tcp_transport_id = -1;
        } else {
            VU_LOG_DEBUG("Created TCP transport with ID %d", g_ua.tcp_transport_id);
        }
    }

    /* Always add a TLS transport. A TLS client only needs a CA when it
     * verifies the server cert; carriers like RingCentral require TLS but the
     * client can connect with verification disabled and no local cert/CA. The
     * cert/CA/verify settings below are still honored when provided. */
    {
        pjsua_transport_config tls_cfg;
        pjsua_transport_config_default(&tls_cfg);
        tls_cfg.port = 0;  /* Auto-select */
        tls_cfg.bound_addr = pj_str("0.0.0.0");

        tls_cfg.tls_setting.method = PJSIP_TLSV1_2_METHOD;

        if (cfg.tls_ca_file[0]) {
            tls_cfg.tls_setting.ca_list_file = pj_str(cfg.tls_ca_file);
        }
        if (cfg.tls_cert_file[0]) {
            tls_cfg.tls_setting.cert_file = pj_str(cfg.tls_cert_file);
        }
        if (cfg.tls_key_file[0]) {
            tls_cfg.tls_setting.privkey_file = pj_str(cfg.tls_key_file);
        }
        tls_cfg.tls_setting.verify_server = cfg.tls_verify_server ? PJ_TRUE : PJ_FALSE;
        tls_cfg.tls_setting.verify_client = PJ_FALSE;  /* We are the client */

        status = pjsua_transport_create(PJSIP_TRANSPORT_TLS, &tls_cfg,
                                         &g_ua.tls_transport_id);
        if (status != PJ_SUCCESS) {
            VU_LOG_WARN("Failed to create TLS transport (status %d), TLS will be unavailable",
                        status);
            g_ua.tls_transport_id = -1;
        } else {
            VU_LOG_DEBUG("Created TLS transport with ID %d", g_ua.tls_transport_id);
        }
    }

    /* Set null audio device if requested */
    if (cfg.use_null_audio) {
        status = pjsua_set_null_snd_dev();
        if (status != PJ_SUCCESS) {
            VU_LOG_WARN("Failed to set null audio device: %d", status);
            /* Continue anyway */
        }
    }

    /* Start PJSUA */
    status = pjsua_start();
    if (status != PJ_SUCCESS) {
        VU_SET_PJSIP_ERROR(VU_ERR_SIP_INIT, status, "pjsua_start failed");
        pjsua_destroy();
        g_ua.state = VU_UA_STATE_UNINITIALIZED;
        return VU_ERR_SIP_INIT;
    }

    /* Get memory pool */
    g_ua.pool = pjsua_pool_create("voip-utility", 4000, 4000);
    if (!g_ua.pool) {
        VU_SET_ERROR(VU_ERR_NO_MEMORY, "Failed to create memory pool");
        pjsua_destroy();
        g_ua.state = VU_UA_STATE_UNINITIALIZED;
        return VU_ERR_NO_MEMORY;
    }

    g_ua.state = VU_UA_STATE_RUNNING;
    g_ua.initialized = true;

    VU_LOG_INFO("SIP UA initialized");
    return VU_OK;
}

vu_error_t vu_ua_set_codec_filter(const char *spec)
{
    if (!spec || !*spec) {
        return VU_OK;  /* No filter requested: leave all codecs enabled. */
    }
    if (!g_ua.initialized) {
        VU_SET_ERROR(VU_ERR_NOT_INITIALIZED, "UA not initialized");
        return VU_ERR_NOT_INITIALIZED;
    }

    pjsua_codec_info codecs[PJMEDIA_CODEC_MGR_MAX_CODECS];
    unsigned count = PJ_ARRAY_SIZE(codecs);
    pj_status_t status = pjsua_enum_codecs(codecs, &count);
    if (status != PJ_SUCCESS) {
        VU_SET_PJSIP_ERROR(VU_ERR_SIP_INIT, status, "pjsua_enum_codecs failed");
        return VU_ERR_SIP_INIT;
    }

    /* Disable every codec, then re-enable only the requested one(s). */
    for (unsigned i = 0; i < count; i++) {
        pjsua_codec_set_priority(&codecs[i].codec_id, PJMEDIA_CODEC_PRIO_DISABLED);
    }

    /* `spec` may be a comma-separated list (e.g. "opus/48000/2,PCMU/8000/1").
     * Enable each one, giving earlier entries higher priority so the order in
     * the spec is the preference order PJSIP advertises. */
    char buf[256];
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    unsigned enabled = 0;
    pj_uint8_t prio = PJMEDIA_CODEC_PRIO_HIGHEST;
    char *saveptr = NULL;
    for (char *tok = strtok_r(buf, ",", &saveptr); tok;
         tok = strtok_r(NULL, ",", &saveptr)) {
        while (*tok == ' ') tok++;          /* trim leading spaces */
        if (*tok == '\0') continue;

        pj_str_t want = pj_str(tok);
        status = pjsua_codec_set_priority(&want, prio);
        if (status == PJ_SUCCESS) {
            enabled++;
            if (prio > PJMEDIA_CODEC_PRIO_NORMAL) prio--;  /* keep order, stay high */
        } else {
            VU_LOG_WARN("Codec '%s' not available, skipping", tok);
        }
    }

    if (enabled == 0) {
        VU_SET_ERROR(VU_ERR_INVALID_ARG,
                     "No codecs from filter '%s' are available", spec);
        return VU_ERR_INVALID_ARG;
    }

    VU_LOG_INFO("Codec filter applied: %u codec(s) enabled from '%s'", enabled, spec);
    return VU_OK;
}

void vu_ua_shutdown(void)
{
    if (!g_ua.initialized) {
        return;
    }

    VU_LOG_INFO("Shutting down SIP UA");
    g_ua.state = VU_UA_STATE_SHUTTING_DOWN;

    if (g_ua.pool) {
        pj_pool_release(g_ua.pool);
        g_ua.pool = NULL;
    }

    pjsua_destroy();

    g_ua.state = VU_UA_STATE_STOPPED;
    g_ua.initialized = false;
    memset(&g_ua.callbacks, 0, sizeof(g_ua.callbacks));
}

vu_ua_state_t vu_ua_get_state(void)
{
    return g_ua.state;
}

uint16_t vu_ua_get_udp_port(void)
{
    if (g_ua.state != VU_UA_STATE_RUNNING) return 0;
    pjsua_transport_info info;
    if (pjsua_transport_get_info(g_ua.udp_transport_id, &info) != PJ_SUCCESS) return 0;
    return (uint16_t)pj_sockaddr_get_port(&info.local_addr);
}

bool vu_ua_is_running(void)
{
    return g_ua.state == VU_UA_STATE_RUNNING;
}

void vu_ua_set_callbacks(const vu_ua_callbacks_t *callbacks)
{
    if (callbacks) {
        g_ua.callbacks = *callbacks;
    } else {
        memset(&g_ua.callbacks, 0, sizeof(g_ua.callbacks));
    }
}

void vu_ua_set_account_manager(vu_account_manager_t *mgr)
{
    g_ua.acc_mgr = mgr;
}

void vu_ua_set_call_manager(vu_call_manager_t *mgr)
{
    g_ua.call_mgr = mgr;
}

int vu_ua_poll(int timeout_ms)
{
    if (!g_ua.initialized) {
        return -1;
    }

    /* PJSUA handles events internally with worker threads,
     * but we can process application-level events here */
    if (timeout_ms > 0) {
        pj_time_val tv;
        tv.sec = timeout_ms / 1000;
        tv.msec = timeout_ms % 1000;
        pj_thread_sleep(timeout_ms);
    }

    return 0;
}

pj_pool_t *vu_ua_get_pool(void)
{
    return g_ua.pool;
}

/* PJSUA Callbacks */

static void on_reg_state(pjsua_acc_id acc_id)
{
    pjsua_acc_info info;
    pjsua_acc_get_info(acc_id, &info);

    VU_LOG_DEBUG("Registration state changed: acc=%d status=%d",
                 acc_id, info.status);

    /* Update account state via account manager */
    if (g_ua.acc_mgr) {
        vu_account_t *account = vu_account_find_by_pjsua_id(g_ua.acc_mgr, acc_id);
        if (account) {
            char reason[128] = "";
            if (info.status_text.slen > 0 && info.status_text.slen < sizeof(reason)) {
                memcpy(reason, info.status_text.ptr, info.status_text.slen);
                reason[info.status_text.slen] = '\0';
            }
            vu_account_on_reg_state(account, info.status, reason);
        }
    }

    if (g_ua.callbacks.on_reg_state) {
        g_ua.callbacks.on_reg_state("", info.status, "");
    }
}

static void on_incoming_call(pjsua_acc_id acc_id, pjsua_call_id call_id,
                             pjsip_rx_data *rdata)
{
    (void)rdata;

    pjsua_call_info ci;
    pjsua_call_get_info(call_id, &ci);

    char from_uri[256];
    char to_uri[256];
    pj_memcpy(from_uri, ci.remote_info.ptr,
              ci.remote_info.slen < 255 ? ci.remote_info.slen : 255);
    from_uri[ci.remote_info.slen < 255 ? ci.remote_info.slen : 255] = '\0';
    pj_memcpy(to_uri, ci.local_info.ptr,
              ci.local_info.slen < 255 ? ci.local_info.slen : 255);
    to_uri[ci.local_info.slen < 255 ? ci.local_info.slen : 255] = '\0';

    VU_LOG_INFO("Incoming call: id=%d from=%s to=%s", call_id, from_uri, to_uri);

    if (g_ua.callbacks.on_incoming_call) {
        g_ua.callbacks.on_incoming_call(call_id, from_uri, to_uri);
    }
}

static void on_call_state(pjsua_call_id call_id, pjsip_event *e)
{
    (void)e;

    pjsua_call_info ci;
    pj_status_t status = pjsua_call_get_info(call_id, &ci);
    if (status != PJ_SUCCESS) {
        VU_LOG_DEBUG("Failed to get call info for call %d", call_id);
        return;
    }

    VU_LOG_DEBUG("Call state changed: id=%d state=%d last_status=%d",
                 call_id, ci.state, ci.last_status);

    /* Update call state via call manager */
    if (g_ua.call_mgr) {
        vu_call_t *call = vu_call_find_by_pjsua_id(g_ua.call_mgr, call_id);
        if (call) {
            vu_call_on_state_change(call, &ci);
        }
    }

    if (g_ua.callbacks.on_call_state) {
        g_ua.callbacks.on_call_state(call_id, ci.state, ci.last_status, "");
    }
}

static void on_call_media_state(pjsua_call_id call_id)
{
    pjsua_call_info ci;
    pj_status_t status = pjsua_call_get_info(call_id, &ci);
    if (status != PJ_SUCCESS) {
        VU_LOG_DEBUG("Failed to get call info for media state, call %d", call_id);
        return;
    }

    VU_LOG_DEBUG("Call media state changed: id=%d media_status=%d",
                 call_id, ci.media_status);

    /* Record media state on the call object so vu_media_is_active() works and
     * call->conf_port is populated. */
    if (g_ua.call_mgr) {
        vu_call_t *call = vu_call_find_by_pjsua_id(g_ua.call_mgr, call_id);
        if (call) {
            vu_call_on_media_state(call, &ci);
        }
    }

    if (g_ua.callbacks.on_call_media_state) {
        g_ua.callbacks.on_call_media_state(call_id, ci.media_status);
    }

    /* Auto-connect to conference bridge when media is active */
    if (ci.media_status == PJSUA_CALL_MEDIA_ACTIVE) {
        pjsua_conf_connect(ci.conf_slot, 0);
        pjsua_conf_connect(0, ci.conf_slot);
        if (vu_dtmf_inband_detect_enabled() && g_ua.call_mgr) {
            vu_call_t *call = vu_call_find_by_pjsua_id(g_ua.call_mgr, call_id);
            if (call && vu_dtmf_media_start_detect(call) != VU_OK) {
                VU_LOG_WARN("In-band DTMF detection unavailable on call %d", call_id);
            }
        }
    }
}

void vu_ua_dispatch_dtmf(int call_id, char digit, int duration_ms,
                         vu_dtmf_method_t method)
{
    if (g_ua.callbacks.on_dtmf_digit) {
        g_ua.callbacks.on_dtmf_digit(call_id, digit, duration_ms, method);
    }
}

/* Map an INFO signal value ("5", "#", "16") to a digit; 0 if invalid. */
static char info_signal_digit(const char *v)
{
    while (*v == ' ' || *v == '\t') v++;
    if (strncmp(v, "16", 2) == 0) return 'R';
    if (*v && strchr("0123456789*#ABCDabcd", *v)) return (char)toupper((unsigned char)*v);
    return 0;
}

/* SIP INFO DTMF is handled here rather than by pjsua, whose dtmf-relay parser
 * keeps only the first character of Signal (so flash, 16, reads as 1) and which
 * ignores application/dtmf. Answering moves the transaction past TRYING, so
 * pjsua's own handler skips it. */
static void on_call_tsx_state(pjsua_call_id call_id, pjsip_transaction *tsx, pjsip_event *e)
{
    static const pj_str_t STR_APPLICATION = { "application", 11 };
    static const pj_str_t STR_DTMF = { "dtmf", 4 };
    static const pj_str_t STR_DTMF_RELAY = { "dtmf-relay", 10 };

    if (tsx->role != PJSIP_ROLE_UAS || tsx->state != PJSIP_TSX_STATE_TRYING ||
        pjsip_method_cmp(&tsx->method, &pjsip_info_method) != 0 ||
        e->body.tsx_state.type != PJSIP_EVENT_RX_MSG) {
        return;
    }
    pjsip_rx_data *rdata = e->body.tsx_state.src.rdata;
    pjsip_msg_body *body = rdata->msg_info.msg->body;
    if (!body || !body->len || pj_stricmp(&body->content_type.type, &STR_APPLICATION) != 0) {
        return;
    }
    bool relay = pj_stricmp(&body->content_type.subtype, &STR_DTMF_RELAY) == 0;
    if (!relay && pj_stricmp(&body->content_type.subtype, &STR_DTMF) != 0) return;

    char text[256];
    unsigned n = body->len < sizeof(text) - 1 ? body->len : sizeof(text) - 1;
    memcpy(text, body->data, n);
    text[n] = '\0';

    char digit = 0;
    int duration = -1;
    if (relay) {
        char *save = NULL;
        for (char *line = strtok_r(text, "\r\n", &save); line;
             line = strtok_r(NULL, "\r\n", &save)) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            if (strncasecmp(line, "Signal", 6) == 0) digit = info_signal_digit(eq + 1);
            else if (strncasecmp(line, "Duration", 8) == 0) duration = atoi(eq + 1);
        }
    } else {
        digit = info_signal_digit(text);
    }

    pjsip_tx_data *tdata;
    if (pjsip_endpt_create_response(tsx->endpt, rdata, digit ? 200 : 400, NULL, &tdata) == PJ_SUCCESS) {
        pjsip_tsx_send_msg(tsx, tdata);
    }
    if (digit) vu_ua_dispatch_dtmf(call_id, digit, duration, VU_DTMF_SIP_INFO);
}

/* A digit is reported when it starts (RFC 4733) or arrives whole (INFO); the
 * RFC 4733 end of event then fills in its duration. */
static void on_dtmf_event(pjsua_call_id call_id, const pjsua_dtmf_event *ev)
{
    bool end = (ev->flags & PJMEDIA_STREAM_DTMF_IS_END) != 0;
    bool update = (ev->flags & PJMEDIA_STREAM_DTMF_IS_UPDATE) != 0;
    int duration = ev->duration == PJSUA_UNKNOWN_DTMF_DURATION ? -1 : (int)ev->duration;
    vu_dtmf_method_t method = ev->method == PJSUA_DTMF_METHOD_SIP_INFO
                              ? VU_DTMF_SIP_INFO : VU_DTMF_RFC2833;

    VU_LOG_DEBUG("DTMF event: id=%d digit=%c duration=%d flags=%u",
                 call_id, (char)ev->digit, duration, ev->flags);

    static char open_digit[PJSUA_MAX_CALLS];
    if (call_id < 0 || call_id >= PJSUA_MAX_CALLS) return;

    if (end && open_digit[call_id] == (char)ev->digit) {
        open_digit[call_id] = 0;
        if (g_ua.call_mgr) {
            vu_call_t *call = vu_call_find_by_pjsua_id(g_ua.call_mgr, call_id);
            if (call) vu_call_close_dtmf(call, (char)ev->digit, duration);
        }
        return;
    }
    if (update && !end) return;
    open_digit[call_id] = end ? 0 : (char)ev->digit;
    vu_ua_dispatch_dtmf(call_id, (char)ev->digit, end ? duration : -1, method);
}

static pjsip_redirect_op on_call_redirected(pjsua_call_id call_id,
                                            const pjsip_uri *target,
                                            const pjsip_event *e)
{
    (void)e;
    char uri[VU_MAX_URI_LEN];
    int len = pjsip_uri_print(PJSIP_URI_IN_FROMTO_HDR, target, uri, sizeof(uri) - 1);
    uri[len > 0 ? len : 0] = '\0';
    VU_LOG_INFO("Call %d redirected to %s, following", call_id, uri);

    if (g_ua.call_mgr) {
        vu_call_t *call = vu_call_find_by_pjsua_id(g_ua.call_mgr, call_id);
        if (call) {
            snprintf(call->redirected_to, sizeof(call->redirected_to), "%s", uri);
        }
    }
    return PJSIP_REDIRECT_ACCEPT_REPLACE;
}

pjsua_transport_id vu_ua_get_udp_transport_id(void)
{
    if (!g_ua.initialized) {
        return -1;
    }
    return g_ua.udp_transport_id;
}

pjsua_transport_id vu_ua_get_tcp_transport_id(void)
{
    if (!g_ua.initialized) {
        return -1;
    }
    return g_ua.tcp_transport_id;
}

pjsua_transport_id vu_ua_get_tls_transport_id(void)
{
    if (!g_ua.initialized) {
        return -1;
    }
    return g_ua.tls_transport_id;
}
