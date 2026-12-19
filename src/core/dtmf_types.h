/*
 * voip-utility - SIP VoIP Testing Utility
 * DTMF method identifiers (shared by call, UA and DTMF modules).
 */

#ifndef VU_DTMF_TYPES_H
#define VU_DTMF_TYPES_H

typedef enum {
    VU_DTMF_RFC2833 = 0,    /* RFC 4733 (RFC 2833) telephone-events */
    VU_DTMF_INBAND,         /* Audio tones in the media stream */
    VU_DTMF_SIP_INFO        /* SIP INFO requests */
} vu_dtmf_method_t;

/* SIP INFO body formats */
typedef enum {
    VU_DTMF_INFO_RELAY = 0, /* application/dtmf-relay: Signal=..., Duration=... */
    VU_DTMF_INFO_DTMF       /* application/dtmf: the bare digit */
} vu_dtmf_info_type_t;

#endif /* VU_DTMF_TYPES_H */
