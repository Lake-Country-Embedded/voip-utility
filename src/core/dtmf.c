/*
 * voip-utility - SIP VoIP Testing Utility
 * DTMF handling implementation
 */

#include "core/dtmf.h"
#include "core/dtmf_media.h"
#include "core/sip_ua.h"
#include "util/log.h"
#include "util/error.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

static vu_dtmf_opts_t g_defaults = {
    .method = VU_DTMF_RFC2833,
    .duration_ms = 100,
    .gap_ms = 100,
    .info_type = VU_DTMF_INFO_RELAY,
};
static bool g_inband_detect;

const char *vu_dtmf_method_name(vu_dtmf_method_t method)
{
    switch (method) {
    case VU_DTMF_RFC2833:  return "rfc4733";
    case VU_DTMF_INBAND:   return "inband";
    case VU_DTMF_SIP_INFO: return "info";
    default:               return "unknown";
    }
}

bool vu_dtmf_method_parse(const char *str, vu_dtmf_method_t *out)
{
    if (!str || !out) return false;
    if (strcasecmp(str, "rfc4733") == 0 || strcasecmp(str, "rfc2833") == 0 ||
        strcasecmp(str, "rtp") == 0) {
        *out = VU_DTMF_RFC2833;
    } else if (strcasecmp(str, "inband") == 0 || strcasecmp(str, "audio") == 0) {
        *out = VU_DTMF_INBAND;
    } else if (strcasecmp(str, "info") == 0 || strcasecmp(str, "sip_info") == 0) {
        *out = VU_DTMF_SIP_INFO;
    } else {
        return false;
    }
    return true;
}

vu_dtmf_method_t vu_dtmf_method_from_string(const char *str)
{
    vu_dtmf_method_t m = VU_DTMF_RFC2833;
    vu_dtmf_method_parse(str, &m);
    return m;
}

bool vu_dtmf_info_type_parse(const char *str, vu_dtmf_info_type_t *out)
{
    if (!str || !out) return false;
    if (strcasecmp(str, "dtmf-relay") == 0) {
        *out = VU_DTMF_INFO_RELAY;
    } else if (strcasecmp(str, "dtmf") == 0) {
        *out = VU_DTMF_INFO_DTMF;
    } else {
        return false;
    }
    return true;
}

vu_dtmf_opts_t vu_dtmf_default_opts(void)
{
    return g_defaults;
}

void vu_dtmf_set_defaults(const vu_dtmf_opts_t *opts)
{
    if (opts) g_defaults = *opts;
}

void vu_dtmf_set_inband_detect(bool enabled)
{
    g_inband_detect = enabled;
}

bool vu_dtmf_inband_detect_enabled(void)
{
    return g_inband_detect;
}

static bool valid_digits(const char *digits, bool allow_flash)
{
    for (const char *p = digits; *p; p++) {
        char c = *p;
        if ((c >= '0' && c <= '9') || c == '*' || c == '#' ||
            (c >= 'A' && c <= 'D') || (c >= 'a' && c <= 'd')) {
            continue;
        }
        if (allow_flash && (c == 'R' || c == 'r')) continue;
        return false;
    }
    return *digits != '\0';
}

static vu_error_t send_info(vu_call_t *call, const char *digits,
                            const vu_dtmf_opts_t *opt)
{
    const pj_str_t INFO = pj_str("INFO");
    for (const char *p = digits; *p; p++) {
        char signal[4];
        bool flash = (*p == 'R' || *p == 'r');
        if (flash) {
            snprintf(signal, sizeof(signal), "16");
        } else {
            snprintf(signal, sizeof(signal), "%c", *p);
        }

        char body[80];
        pjsua_msg_data md;
        pjsua_msg_data_init(&md);
        if (opt->info_type == VU_DTMF_INFO_DTMF) {
            md.content_type = pj_str("application/dtmf");
            snprintf(body, sizeof(body), "%s", signal);
        } else {
            md.content_type = pj_str("application/dtmf-relay");
            snprintf(body, sizeof(body), "Signal=%s\r\nDuration=%d\r\n",
                     signal, opt->duration_ms);
        }
        md.msg_body = pj_str(body);

        pj_status_t status = pjsua_call_send_request(call->pjsua_id, &INFO, &md);
        if (status != PJ_SUCCESS) {
            VU_SET_PJSIP_ERROR(VU_ERR_CALL_FAILED, status, "Failed to send DTMF INFO");
            return VU_ERR_CALL_FAILED;
        }
    }
    return VU_OK;
}

vu_error_t vu_dtmf_send(vu_call_t *call, const char *digits, const vu_dtmf_opts_t *opts)
{
    if (!call || !digits) {
        VU_SET_ERROR(VU_ERR_INVALID_ARG, "Invalid arguments");
        return VU_ERR_INVALID_ARG;
    }

    if (call->pjsua_id == PJSUA_INVALID_ID) {
        VU_SET_ERROR(VU_ERR_CALL_NOT_ACTIVE, "Call not active");
        return VU_ERR_CALL_NOT_ACTIVE;
    }

    vu_dtmf_opts_t opt = opts ? *opts : vu_dtmf_default_opts();
    if (opt.duration_ms <= 0) opt.duration_ms = g_defaults.duration_ms;
    if (opt.gap_ms < 0) opt.gap_ms = g_defaults.gap_ms;

    if (!valid_digits(digits, opt.method != VU_DTMF_INBAND)) {
        VU_SET_ERROR(VU_ERR_INVALID_ARG, "Invalid DTMF digits for %s: '%s'",
                     vu_dtmf_method_name(opt.method), digits);
        return VU_ERR_INVALID_ARG;
    }

    VU_LOG_INFO("Sending DTMF '%s' on call %d (method=%s, duration=%dms)",
                digits, call->pjsua_id, vu_dtmf_method_name(opt.method),
                opt.duration_ms);

    switch (opt.method) {
    case VU_DTMF_SIP_INFO:
        return send_info(call, digits, &opt);
    case VU_DTMF_INBAND:
        return vu_dtmf_media_play(call, digits, opt.duration_ms, opt.gap_ms);
    case VU_DTMF_RFC2833:
    default:
        break;
    }

    pjsua_call_send_dtmf_param param;
    pjsua_call_send_dtmf_param_default(&param);
    param.method = PJSUA_DTMF_METHOD_RFC2833;
    param.digits = pj_str((char *)digits);
    param.duration = (unsigned)opt.duration_ms;

    pj_status_t status = pjsua_call_send_dtmf(call->pjsua_id, &param);
    if (status != PJ_SUCCESS) {
        VU_SET_PJSIP_ERROR(VU_ERR_CALL_FAILED, status, "Failed to send DTMF");
        return VU_ERR_CALL_FAILED;
    }

    return VU_OK;
}

vu_error_t vu_dtmf_send_digit(vu_call_t *call, char digit, const vu_dtmf_opts_t *opts)
{
    char digits[2] = {digit, '\0'};
    return vu_dtmf_send(call, digits, opts);
}
