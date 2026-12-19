/*
 * voip-utility - SIP VoIP Testing Utility
 * Call handling implementation
 */

#include "core/call.h"
#include "core/sip_ua.h"
#include "core/media.h"
#include "core/dtmf.h"
#include "core/dtmf_media.h"
#include "util/log.h"
#include "util/error.h"
#include "util/time_util.h"
#include "util/json_output.h"
#include <cJSON.h>
#include <string.h>
#include <stdio.h>
#include <pthread.h>

/* Set to 0 by the SIGINT/SIGTERM handler in main.c. Every wait loop must honour
 * it, or a signal cannot interrupt the wait and the process is left to be
 * killed with its SIP dialogs still open. */
extern int vu_is_running(void);

/* Guards the per-call DTMF buffer: PJSUA appends digits on a worker thread
 * while the main thread scans it. Held only for the buffer copy, never across
 * PJSIP calls. */
static pthread_mutex_t g_dtmf_lock = PTHREAD_MUTEX_INITIALIZER;

const char *vu_call_state_name(vu_call_state_t state)
{
    switch (state) {
    case VU_CALL_STATE_NULL:         return "null";
    case VU_CALL_STATE_CALLING:      return "calling";
    case VU_CALL_STATE_INCOMING:     return "incoming";
    case VU_CALL_STATE_EARLY:        return "early";
    case VU_CALL_STATE_CONNECTING:   return "connecting";
    case VU_CALL_STATE_CONFIRMED:    return "confirmed";
    case VU_CALL_STATE_DISCONNECTED: return "disconnected";
    default:                          return "unknown";
    }
}

const char *vu_call_media_state_name(vu_call_media_state_t state)
{
    switch (state) {
    case VU_CALL_MEDIA_NONE:        return "none";
    case VU_CALL_MEDIA_ACTIVE:      return "active";
    case VU_CALL_MEDIA_LOCAL_HOLD:  return "local_hold";
    case VU_CALL_MEDIA_REMOTE_HOLD: return "remote_hold";
    case VU_CALL_MEDIA_ERROR:       return "error";
    default:                         return "unknown";
    }
}

void vu_call_manager_init(vu_call_manager_t *mgr)
{
    if (!mgr) return;

    memset(mgr, 0, sizeof(*mgr));
    for (int i = 0; i < VU_MAX_CALLS; i++) {
        mgr->calls[i].pjsua_id = PJSUA_INVALID_ID;
    }
}

void vu_call_manager_cleanup(vu_call_manager_t *mgr)
{
    if (!mgr) return;

    vu_call_hangup_all(mgr);
    memset(mgr, 0, sizeof(*mgr));
}

/* Find a free call slot */
static vu_call_t *find_free_slot(vu_call_manager_t *mgr)
{
    for (int i = 0; i < VU_MAX_CALLS; i++) {
        vu_call_t *c = &mgr->calls[i];
        /* Reclaim disconnected slots (handle released) so a long-lived daemon
         * doesn't exhaust the pool; callers memset the slot before reuse. */
        if (c->pjsua_id == PJSUA_INVALID_ID &&
            (c->state == VU_CALL_STATE_NULL ||
             c->state == VU_CALL_STATE_DISCONNECTED)) {
            return c;
        }
    }
    return NULL;
}

vu_call_t *vu_call_make(vu_call_manager_t *mgr, vu_account_t *account,
                         const char *uri)
{
    if (!mgr || !account || !uri) {
        VU_SET_ERROR(VU_ERR_INVALID_ARG, "Invalid arguments");
        return NULL;
    }

    if (!vu_ua_is_running()) {
        VU_SET_ERROR(VU_ERR_NOT_INITIALIZED, "UA not initialized");
        return NULL;
    }

    if (account->pjsua_id == PJSUA_INVALID_ID) {
        VU_SET_ERROR(VU_ERR_NO_ACCOUNT, "Account not registered");
        return NULL;
    }

    vu_call_t *call = find_free_slot(mgr);
    if (!call) {
        VU_SET_ERROR(VU_ERR_NO_MEMORY, "No free call slots");
        return NULL;
    }

    /* Initialize call */
    memset(call, 0, sizeof(*call));
    call->pjsua_id = PJSUA_INVALID_ID;
    call->direction = VU_CALL_DIR_OUTBOUND;
    strncpy(call->remote_uri, uri, sizeof(call->remote_uri) - 1);
    strncpy(call->account_id, account->config.id, sizeof(call->account_id) - 1);
    call->start_time_ms = vu_time_now_ms();

    /* Make call - add transport parameter based on account config if not already present */
    char uri_buf[512];
    if (strstr(uri, "transport=") == NULL) {
        const char *transport = vu_transport_name(account->config.transport);
        snprintf(uri_buf, sizeof(uri_buf), "%s;transport=%s", uri, transport);
    } else {
        strncpy(uri_buf, uri, sizeof(uri_buf) - 1);
        uri_buf[sizeof(uri_buf) - 1] = '\0';
    }

    pj_str_t dest_uri = pj_str(uri_buf);
    pj_status_t status = pjsua_call_make_call(account->pjsua_id, &dest_uri,
                                               NULL, NULL, NULL, &call->pjsua_id);
    if (status != PJ_SUCCESS) {
        VU_SET_PJSIP_ERROR(VU_ERR_CALL_FAILED, status, "Failed to make call to %s", uri);
        call->pjsua_id = PJSUA_INVALID_ID;
        return NULL;
    }

    call->state = VU_CALL_STATE_CALLING;
    mgr->call_count++;

    VU_LOG_INFO("Making call: id=%d to=%s from=%s",
                call->pjsua_id, uri_buf, account->config.id);

    return call;
}

vu_error_t vu_call_answer(vu_call_t *call, int code)
{
    if (!call) {
        VU_SET_ERROR(VU_ERR_INVALID_ARG, "call is NULL");
        return VU_ERR_INVALID_ARG;
    }

    if (call->pjsua_id == PJSUA_INVALID_ID) {
        VU_SET_ERROR(VU_ERR_CALL_NOT_ACTIVE, "Call not active");
        return VU_ERR_CALL_NOT_ACTIVE;
    }

    pj_status_t status = pjsua_call_answer(call->pjsua_id, code, NULL, NULL);
    if (status != PJ_SUCCESS) {
        VU_SET_PJSIP_ERROR(VU_ERR_CALL_FAILED, status, "Failed to answer call");
        return VU_ERR_CALL_FAILED;
    }

    VU_LOG_INFO("Answered call: id=%d code=%d", call->pjsua_id, code);
    return VU_OK;
}

vu_error_t vu_call_hangup(vu_call_t *call, int code)
{
    if (!call) {
        VU_SET_ERROR(VU_ERR_INVALID_ARG, "call is NULL");
        return VU_ERR_INVALID_ARG;
    }

    /* Capture call ID atomically to avoid race with callback */
    pjsua_call_id call_id = call->pjsua_id;
    if (call_id == PJSUA_INVALID_ID) {
        return VU_OK;  /* Already hung up */
    }

    /* Free media while the handle is still valid: invalidating pjsua_id below
     * (to prevent a double hangup) stops the DISCONNECTED callback from doing
     * this cleanup itself, so it must happen here or the media would leak. */
    vu_media_stop_recording(call);
    vu_media_stop_playback(call, -1);
    vu_media_stop_tap(call);

    /* Mark as invalid before calling PJSIP to prevent double-hangup */
    call->pjsua_id = PJSUA_INVALID_ID;

    pjsua_call_hangup(call_id, code, NULL, NULL);

    VU_LOG_INFO("Hung up call: id=%d code=%d", call_id, code);

    call->end_time_ms = vu_time_now_ms();
    call->state = VU_CALL_STATE_DISCONNECTED;

    return VU_OK;
}

void vu_call_hangup_all(vu_call_manager_t *mgr)
{
    if (!mgr) return;

    for (int i = 0; i < VU_MAX_CALLS; i++) {
        if (mgr->calls[i].pjsua_id != PJSUA_INVALID_ID) {
            /* Release media before dropping the handle (see vu_call_hangup). */
            vu_media_stop_recording(&mgr->calls[i]);
            vu_media_stop_playback(&mgr->calls[i], -1);
            vu_media_stop_tap(&mgr->calls[i]);
        }
    }

    pjsua_call_hangup_all();

    for (int i = 0; i < VU_MAX_CALLS; i++) {
        if (mgr->calls[i].pjsua_id != PJSUA_INVALID_ID) {
            mgr->calls[i].end_time_ms = vu_time_now_ms();
            mgr->calls[i].state = VU_CALL_STATE_DISCONNECTED;
            mgr->calls[i].pjsua_id = PJSUA_INVALID_ID;
        }
    }
    mgr->call_count = 0;
}

vu_call_t *vu_call_find_by_pjsua_id(vu_call_manager_t *mgr, pjsua_call_id pjsua_id)
{
    if (!mgr || pjsua_id == PJSUA_INVALID_ID) return NULL;

    for (int i = 0; i < VU_MAX_CALLS; i++) {
        if (mgr->calls[i].pjsua_id == pjsua_id) {
            return &mgr->calls[i];
        }
    }
    return NULL;
}

vu_call_t *vu_call_find_active(vu_call_manager_t *mgr)
{
    if (!mgr) return NULL;

    for (int i = 0; i < VU_MAX_CALLS; i++) {
        if (mgr->calls[i].pjsua_id != PJSUA_INVALID_ID &&
            mgr->calls[i].state != VU_CALL_STATE_DISCONNECTED) {
            return &mgr->calls[i];
        }
    }
    return NULL;
}

vu_error_t vu_call_wait_state(vu_call_t *call, vu_call_state_t state, int timeout_sec)
{
    if (!call) {
        VU_SET_ERROR(VU_ERR_INVALID_ARG, "call is NULL");
        return VU_ERR_INVALID_ARG;
    }

    vu_timer_t timer;
    vu_timer_start(&timer, timeout_sec * 1000);

    while (!vu_timer_expired(&timer)) {
        if (call->state == state) {
            return VU_OK;
        }
        if (call->state == VU_CALL_STATE_DISCONNECTED) {
            VU_SET_ERROR(VU_ERR_CALL_FAILED, "Call disconnected");
            return VU_ERR_CALL_FAILED;
        }
        /* A signal must break the wait. Without this the loop ran to
         * `timeout_sec` regardless, so SIGTERM during an unanswered call could
         * not unwind to the teardown that CANCELs it: the process was killed
         * with the INVITE still outstanding and the callee kept ringing. A
         * device with no inbound ring timeout (the default) then rings until
         * something else hangs it up, and a single-call device rejects every
         * later call as busy. Every other wait loop in this tool already
         * checks this; this one did not. */
        if (!vu_is_running()) {
            VU_SET_ERROR(VU_ERR_CANCELLED, "Interrupted while waiting for call state %s",
                         vu_call_state_name(state));
            return VU_ERR_CANCELLED;
        }

        vu_ua_poll(100);
    }

    VU_SET_ERROR(VU_ERR_TIMEOUT, "Timeout waiting for call state %s",
                 vu_call_state_name(state));
    return VU_ERR_TIMEOUT;
}

vu_error_t vu_call_wait_connected(vu_call_t *call, int timeout_sec)
{
    return vu_call_wait_state(call, VU_CALL_STATE_CONFIRMED, timeout_sec);
}

vu_call_t *vu_call_wait_incoming(vu_call_manager_t *mgr, int timeout_sec)
{
    if (!mgr) return NULL;

    vu_timer_t timer;
    vu_timer_start(&timer, timeout_sec * 1000);

    while (!vu_timer_expired(&timer)) {
        for (int i = 0; i < VU_MAX_CALLS; i++) {
            if (mgr->calls[i].state == VU_CALL_STATE_INCOMING) {
                return &mgr->calls[i];
            }
        }
        /* Same reason as `vu_call_wait_state`: a signal must break the wait. */
        if (!vu_is_running()) {
            return NULL;
        }

        vu_ua_poll(100);
    }

    return NULL;
}

double vu_call_get_duration(const vu_call_t *call)
{
    if (!call) return 0;

    uint64_t end = call->end_time_ms;
    if (end == 0) {
        end = vu_time_now_ms();
    }

    uint64_t start = call->connect_time_ms;
    if (start == 0) {
        start = call->start_time_ms;
    }

    return (double)(end - start) / 1000.0;
}

struct cJSON *vu_call_to_json_result(const vu_call_t *call, int call_id,
                                     bool success, const char *error)
{
    cJSON *s = vu_json_event_create("call_result");
    if (!s) return NULL;

    cJSON_AddBoolToObject(s, "success", success);
    cJSON_AddNumberToObject(s, "call_id", call_id);

    if (call) {
        bool connected = call->connect_time_ms > 0;
        cJSON_AddBoolToObject(s, "connected", connected);
        if (call->remote_uri[0]) {
            cJSON_AddStringToObject(s, "remote_uri", call->remote_uri);
        }
        if (call->account_id[0]) {
            cJSON_AddStringToObject(s, "account", call->account_id);
        }
        if (call->redirected_to[0]) {
            cJSON_AddStringToObject(s, "redirected_to", call->redirected_to);
        }
        if (connected) {
            cJSON_AddNumberToObject(s, "connect_time_sec",
                (double)(call->connect_time_ms - call->start_time_ms) / 1000.0);
        }
        cJSON_AddNumberToObject(s, "duration_sec", vu_call_get_duration(call));
        if (call->last_status_code) {
            cJSON_AddNumberToObject(s, "hangup_code", call->last_status_code);
        }
        if (call->last_status_text[0]) {
            cJSON_AddStringToObject(s, "hangup_reason", call->last_status_text);
        }
        if (call->codec[0]) {
            cJSON_AddStringToObject(s, "codec", call->codec);
        }
        const char *rx = vu_call_get_dtmf_digits(call);
        if (rx && rx[0]) {
            cJSON_AddStringToObject(s, "dtmf_received", rx);
            cJSON *events = cJSON_AddArrayToObject(s, "dtmf_events");
            pthread_mutex_lock(&g_dtmf_lock);
            for (int i = 0; events && i < call->dtmf_count; i++) {
                cJSON *ev = cJSON_CreateObject();
                char d[2] = { call->dtmf_buffer[i], '\0' };
                cJSON_AddStringToObject(ev, "digit", d);
                cJSON_AddStringToObject(ev, "method",
                                        vu_dtmf_method_name(call->dtmf_methods[i]));
                cJSON_AddNumberToObject(ev, "duration_ms", call->dtmf_durations[i]);
                cJSON_AddItemToArray(events, ev);
            }
            pthread_mutex_unlock(&g_dtmf_lock);
        }
    } else {
        cJSON_AddBoolToObject(s, "connected", false);
    }

    if (error) {
        cJSON_AddStringToObject(s, "error", error);
    }
    return s;
}

void vu_call_on_state_change(vu_call_t *call, pjsua_call_info *ci)
{
    if (!call || !ci) return;

    call->last_status_code = ci->last_status;

    /* Convert PJSIP state to our state */
    switch (ci->state) {
    case PJSIP_INV_STATE_NULL:
        call->state = VU_CALL_STATE_NULL;
        break;
    case PJSIP_INV_STATE_CALLING:
        call->state = VU_CALL_STATE_CALLING;
        break;
    case PJSIP_INV_STATE_INCOMING:
        call->state = VU_CALL_STATE_INCOMING;
        break;
    case PJSIP_INV_STATE_EARLY:
        call->state = VU_CALL_STATE_EARLY;
        break;
    case PJSIP_INV_STATE_CONNECTING:
        call->state = VU_CALL_STATE_CONNECTING;
        break;
    case PJSIP_INV_STATE_CONFIRMED:
        call->state = VU_CALL_STATE_CONFIRMED;
        if (call->connect_time_ms == 0) {
            call->connect_time_ms = vu_time_now_ms();
        }
        break;
    case PJSIP_INV_STATE_DISCONNECTED:
        /* Cleanup media before marking call as disconnected */
        vu_media_stop_recording(call);
        vu_media_stop_playback(call, -1);
        vu_media_stop_tap(call);
        vu_dtmf_media_detach(call);
        call->state = VU_CALL_STATE_DISCONNECTED;
        call->end_time_ms = vu_time_now_ms();
        call->pjsua_id = PJSUA_INVALID_ID;
        break;
    }

    VU_LOG_DEBUG("Call %d state: %s", ci->id, vu_call_state_name(call->state));
}

void vu_call_on_media_state(vu_call_t *call, pjsua_call_info *ci)
{
    if (!call || !ci) return;

    switch (ci->media_status) {
    case PJSUA_CALL_MEDIA_NONE:
        call->media_state = VU_CALL_MEDIA_NONE;
        break;
    case PJSUA_CALL_MEDIA_ACTIVE:
        call->media_state = VU_CALL_MEDIA_ACTIVE;
        call->conf_port = ci->conf_slot;
        /* Record the negotiated audio codec (e.g. "PCMU/8000"). */
        {
            pjsua_stream_info si;
            if (pjsua_call_get_stream_info(ci->id, 0, &si) == PJ_SUCCESS &&
                si.type == PJMEDIA_TYPE_AUDIO) {
                const pj_str_t *enc = &si.info.aud.fmt.encoding_name;
                snprintf(call->codec, sizeof(call->codec), "%.*s/%u",
                         (int)enc->slen, enc->ptr, si.info.aud.fmt.clock_rate);
                VU_LOG_INFO("Call %d negotiated codec: %s", ci->id, call->codec);
            }
        }
        break;
    case PJSUA_CALL_MEDIA_LOCAL_HOLD:
        call->media_state = VU_CALL_MEDIA_LOCAL_HOLD;
        break;
    case PJSUA_CALL_MEDIA_REMOTE_HOLD:
        call->media_state = VU_CALL_MEDIA_REMOTE_HOLD;
        break;
    case PJSUA_CALL_MEDIA_ERROR:
        call->media_state = VU_CALL_MEDIA_ERROR;
        break;
    default:
        break;
    }

    VU_LOG_DEBUG("Call %d media: %s", ci->id, vu_call_media_state_name(call->media_state));
}

vu_call_t *vu_call_on_incoming(vu_call_manager_t *mgr, pjsua_call_id call_id,
                                pjsua_call_info *ci)
{
    if (!mgr || !ci) return NULL;

    vu_call_t *call = find_free_slot(mgr);
    if (!call) {
        VU_LOG_WARN("No free call slots for incoming call");
        pjsua_call_hangup(call_id, 486, NULL, NULL);  /* Busy Here */
        return NULL;
    }

    /* Initialize call */
    memset(call, 0, sizeof(*call));
    call->pjsua_id = call_id;
    call->direction = VU_CALL_DIR_INBOUND;
    call->state = VU_CALL_STATE_INCOMING;
    call->start_time_ms = vu_time_now_ms();

    /* Copy URIs */
    if (ci->remote_info.slen > 0) {
        size_t len = ci->remote_info.slen < sizeof(call->remote_uri) - 1
                     ? ci->remote_info.slen : sizeof(call->remote_uri) - 1;
        memcpy(call->remote_uri, ci->remote_info.ptr, len);
        call->remote_uri[len] = '\0';
    }
    if (ci->local_info.slen > 0) {
        size_t len = ci->local_info.slen < sizeof(call->local_uri) - 1
                     ? ci->local_info.slen : sizeof(call->local_uri) - 1;
        memcpy(call->local_uri, ci->local_info.ptr, len);
        call->local_uri[len] = '\0';
    }

    mgr->call_count++;

    VU_LOG_INFO("Incoming call: id=%d from=%s", call_id, call->remote_uri);
    return call;
}

void vu_call_on_dtmf_digit(vu_call_t *call, char digit, int duration_ms,
                           vu_dtmf_method_t method)
{
    if (!call) return;

    VU_LOG_INFO("Received DTMF digit '%c' (duration=%dms, method=%s) on call %d",
                digit, duration_ms, vu_dtmf_method_name(method), call->pjsua_id);

    pthread_mutex_lock(&g_dtmf_lock);
    if (call->dtmf_count < VU_MAX_DTMF_DIGITS) {
        call->dtmf_methods[call->dtmf_count] = method;
        call->dtmf_durations[call->dtmf_count] = duration_ms;
        call->dtmf_open = duration_ms < 0;
        call->dtmf_buffer[call->dtmf_count++] = digit;
        call->dtmf_buffer[call->dtmf_count] = '\0';
    } else {
        VU_LOG_WARN("DTMF buffer full, discarding digit '%c'", digit);
    }
    pthread_mutex_unlock(&g_dtmf_lock);
}

bool vu_call_close_dtmf(vu_call_t *call, char digit, int duration_ms)
{
    if (!call) return false;
    bool closed = false;
    pthread_mutex_lock(&g_dtmf_lock);
    int last = call->dtmf_count - 1;
    if (call->dtmf_open && last >= 0 && call->dtmf_buffer[last] == digit) {
        call->dtmf_durations[last] = duration_ms;
        call->dtmf_open = false;
        closed = true;
    }
    pthread_mutex_unlock(&g_dtmf_lock);
    return closed;
}

const char *vu_call_get_dtmf_digits(const vu_call_t *call)
{
    if (!call) return "";
    return call->dtmf_buffer;
}

void vu_call_clear_dtmf(vu_call_t *call)
{
    if (!call) return;
    call->dtmf_buffer[0] = '\0';
    call->dtmf_count = 0;
}

vu_error_t vu_call_wait_dtmf(vu_call_t *call, const char *pattern, int timeout_sec)
{
    if (!call || !pattern) {
        VU_SET_ERROR(VU_ERR_INVALID_ARG, "Invalid arguments");
        return VU_ERR_INVALID_ARG;
    }

    size_t pattern_len = strlen(pattern);
    if (pattern_len == 0) {
        return VU_OK;  /* Empty pattern matches immediately */
    }

    vu_timer_t timer;
    vu_timer_start(&timer, timeout_sec * 1000);

    while (!vu_timer_expired(&timer)) {
        /* Snapshot the buffer under the lock, then match on the copy so we
         * never scan a string being appended to by the worker thread. */
        char snapshot[VU_MAX_DTMF_DIGITS + 1];
        pthread_mutex_lock(&g_dtmf_lock);
        int have = call->dtmf_count;
        memcpy(snapshot, call->dtmf_buffer, (size_t)have + 1);
        pthread_mutex_unlock(&g_dtmf_lock);

        if (have >= (int)pattern_len && strstr(snapshot, pattern)) {
            VU_LOG_INFO("DTMF pattern '%s' matched", pattern);
            return VU_OK;
        }

        /* Check if call is still active */
        if (call->state == VU_CALL_STATE_DISCONNECTED) {
            VU_SET_ERROR(VU_ERR_CALL_NOT_ACTIVE, "Call disconnected while waiting for DTMF");
            return VU_ERR_CALL_NOT_ACTIVE;
        }

        vu_ua_poll(50);
    }

    VU_SET_ERROR(VU_ERR_TIMEOUT, "Timeout waiting for DTMF pattern '%s'", pattern);
    return VU_ERR_TIMEOUT;
}
