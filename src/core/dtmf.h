/*
 * voip-utility - SIP VoIP Testing Utility
 * DTMF handling
 */

#ifndef VU_DTMF_H
#define VU_DTMF_H

#include "util/error.h"
#include "core/call.h"
#include "core/dtmf_types.h"
#include <stdbool.h>

/* DTMF send options */
typedef struct vu_dtmf_opts {
    vu_dtmf_method_t method;
    int duration_ms;         /* Tone duration (default 100) */
    int gap_ms;              /* Gap between in-band digits (default 100) */
    vu_dtmf_info_type_t info_type;  /* SIP INFO body format */
} vu_dtmf_opts_t;

/*
 * Default DTMF options: the process-wide defaults set with
 * vu_dtmf_set_defaults(), else RFC 4733 at 100 ms.
 */
vu_dtmf_opts_t vu_dtmf_default_opts(void);

/* Set the process-wide defaults used when a sender passes NULL options. */
void vu_dtmf_set_defaults(const vu_dtmf_opts_t *opts);

/*
 * Detect in-band DTMF in the audio of every call (off by default, since a
 * far end that sends both RFC 4733 and tones would report each digit twice).
 */
void vu_dtmf_set_inband_detect(bool enabled);
bool vu_dtmf_inband_detect_enabled(void);

/*
 * Send DTMF digits on call. Digits are 0-9, *, #, A-D; R is a hook flash
 * (RFC 4733 event 16, or Signal=16 over SIP INFO; not available in-band).
 */
vu_error_t vu_dtmf_send(vu_call_t *call, const char *digits, const vu_dtmf_opts_t *opts);

/*
 * Send single DTMF digit
 */
vu_error_t vu_dtmf_send_digit(vu_call_t *call, char digit, const vu_dtmf_opts_t *opts);

/*
 * Get DTMF method name ("rfc4733", "inband", "info")
 */
const char *vu_dtmf_method_name(vu_dtmf_method_t method);

/*
 * Parse DTMF method from string. Returns false for an unknown name.
 */
bool vu_dtmf_method_parse(const char *str, vu_dtmf_method_t *out);

/*
 * Parse DTMF method from string (RFC 4733 for NULL or unknown names)
 */
vu_dtmf_method_t vu_dtmf_method_from_string(const char *str);

/* Parse a SIP INFO body format: "dtmf-relay" or "dtmf". */
bool vu_dtmf_info_type_parse(const char *str, vu_dtmf_info_type_t *out);

#endif /* VU_DTMF_H */
