/*
 * voip-utility - SIP VoIP Testing Utility
 * In-band DTMF on a call: a tone generator into the call and a detector on
 * the audio coming out of it, both on the conference bridge.
 */

#ifndef VU_DTMF_MEDIA_H
#define VU_DTMF_MEDIA_H

#include "util/error.h"
#include "core/call.h"

/* Play digits as tones into the call (asynchronous; returns at once). */
vu_error_t vu_dtmf_media_play(vu_call_t *call, const char *digits,
                              int on_ms, int off_ms);

/*
 * Detect in-band digits in the call's received audio. Detected digits are
 * dispatched like signalled ones (vu_ua_dispatch_dtmf, method inband).
 * Idempotent; follows the call to a new conference slot after a re-INVITE.
 */
vu_error_t vu_dtmf_media_start_detect(vu_call_t *call);

/* Remove the generator and detector (call end). */
void vu_dtmf_media_detach(vu_call_t *call);

#endif /* VU_DTMF_MEDIA_H */
