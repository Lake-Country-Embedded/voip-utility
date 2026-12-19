/*
 * voip-utility - SIP VoIP Testing Utility
 * Imperative step executor implementation.
 */

#include "test/action_executor.h"
#include "core/dtmf.h"
#include "core/media.h"
#include "util/log.h"
#include "util/time_util.h"
#include <string.h>

extern int vu_is_running(void);

vu_error_t vu_action_execute(vu_call_manager_t *mgr, vu_account_t *caller,
                             const char *caller_uri, const vu_step_t *step,
                             vu_call_t *target, vu_call_t **out_new)
{
    if (!step) {
        VU_SET_ERROR(VU_ERR_INVALID_ARG, "step is NULL");
        return VU_ERR_INVALID_ARG;
    }

    switch (step->type) {
    case VU_STEP_MAKE_CALL: {
        if (!mgr || !caller || !caller_uri) {
            VU_SET_ERROR(VU_ERR_INVALID_ARG, "make_call missing caller/uri");
            return VU_ERR_INVALID_ARG;
        }
        vu_call_t *call = vu_call_make(mgr, caller, caller_uri);
        if (!call) return VU_ERR_CALL_FAILED;   /* error already set */
        if (out_new) *out_new = call;
        return VU_OK;
    }

    case VU_STEP_ANSWER:
        if (!target) { VU_SET_ERROR(VU_ERR_CALL_NOT_ACTIVE, "no call to answer"); return VU_ERR_CALL_NOT_ACTIVE; }
        return vu_call_answer(target, step->code ? step->code : 200);

    case VU_STEP_HANGUP:
        if (!target) return VU_OK;   /* nothing to hang up */
        return vu_call_hangup(target, step->code ? step->code : 200);

    case VU_STEP_WAIT: {
        uint64_t ms = (uint64_t)(step->wait_sec * 1000.0);
        if (ms == 0 && step->timeout_ms > 0) ms = (uint64_t)step->timeout_ms;
        /* Sleep in slices so a shutdown request is honored promptly. */
        uint64_t elapsed = 0;
        while (elapsed < ms && vu_is_running()) {
            uint64_t slice = (ms - elapsed < 100) ? (ms - elapsed) : 100;
            vu_sleep_ms(slice);
            elapsed += slice;
        }
        return VU_OK;
    }

    case VU_STEP_SEND_DTMF: {
        if (!target) { VU_SET_ERROR(VU_ERR_CALL_NOT_ACTIVE, "no call for dtmf"); return VU_ERR_CALL_NOT_ACTIVE; }
        if (step->str[0] == '\0') return VU_OK;
        vu_dtmf_opts_t opts = vu_dtmf_default_opts();
        if (step->dtmf_method[0] &&
            !vu_dtmf_method_parse(step->dtmf_method, &opts.method)) {
            VU_SET_ERROR(VU_ERR_INVALID_ARG, "unknown DTMF method '%s'", step->dtmf_method);
            return VU_ERR_INVALID_ARG;
        }
        if (step->dtmf_duration_ms > 0) opts.duration_ms = step->dtmf_duration_ms;
        if (step->inter_digit_ms > 0) {
            /* Send digit by digit with a gap so IVRs register each tone. */
            for (const char *p = step->str; *p; p++) {
                vu_error_t e = vu_dtmf_send_digit(target, *p, &opts);
                if (e != VU_OK) return e;
                vu_sleep_ms((uint64_t)(opts.method == VU_DTMF_INBAND
                                       ? opts.duration_ms + step->inter_digit_ms
                                       : step->inter_digit_ms));
            }
            return VU_OK;
        }
        return vu_dtmf_send(target, step->str, &opts);
    }

    case VU_STEP_PLAY_AUDIO:
        if (!target) { VU_SET_ERROR(VU_ERR_CALL_NOT_ACTIVE, "no call for play"); return VU_ERR_CALL_NOT_ACTIVE; }
        if (step->str[0] == '\0') return VU_OK;
        return vu_media_play_file(target, step->str, false) >= 0 ? VU_OK : VU_ERR_MEDIA_ERROR;

    case VU_STEP_RECORD_AUDIO:
        if (!target) { VU_SET_ERROR(VU_ERR_CALL_NOT_ACTIVE, "no call for record"); return VU_ERR_CALL_NOT_ACTIVE; }
        if (step->str[0] == '\0') return VU_OK;
        return vu_media_start_recording(target, step->str);

    default:
        /* Expectation steps are not executed here. */
        VU_SET_ERROR(VU_ERR_INVALID_ARG, "not an imperative step");
        return VU_ERR_INVALID_ARG;
    }
}
