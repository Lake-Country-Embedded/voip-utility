/*
 * voip-utility - SIP VoIP Testing Utility
 * SIP User Agent (PJSUA wrapper)
 */

#ifndef VU_SIP_UA_H
#define VU_SIP_UA_H

#include "util/error.h"
#include "config/config.h"
#include "core/dtmf_types.h"
#include <stdbool.h>
#include <pjsua-lib/pjsua.h>

/* Forward declarations */
struct vu_call;
struct vu_account;

/* UA state */
typedef enum {
    VU_UA_STATE_UNINITIALIZED = 0,
    VU_UA_STATE_INITIALIZING,
    VU_UA_STATE_RUNNING,
    VU_UA_STATE_SHUTTING_DOWN,
    VU_UA_STATE_STOPPED
} vu_ua_state_t;

/* Callback types */
typedef void (*vu_ua_on_reg_state_cb)(const char *account_id, int code, const char *reason);
typedef void (*vu_ua_on_incoming_call_cb)(int call_id, const char *from_uri, const char *to_uri);
typedef void (*vu_ua_on_call_state_cb)(int call_id, int state, int code, const char *reason);
typedef void (*vu_ua_on_call_media_state_cb)(int call_id, int media_state);
typedef void (*vu_ua_on_dtmf_digit_cb)(int call_id, char digit, int duration_ms,
                                       vu_dtmf_method_t method);

/* UA callbacks */
typedef struct vu_ua_callbacks {
    vu_ua_on_reg_state_cb on_reg_state;
    vu_ua_on_incoming_call_cb on_incoming_call;
    vu_ua_on_call_state_cb on_call_state;
    vu_ua_on_call_media_state_cb on_call_media_state;
    vu_ua_on_dtmf_digit_cb on_dtmf_digit;
    void *user_data;
} vu_ua_callbacks_t;

/* UA configuration */
typedef struct vu_ua_config {
    uint16_t sip_port;              /* Local SIP port (0 = auto) */
    uint16_t rtp_port_start;        /* RTP port range start (default 4000) */
    uint16_t rtp_port_count;        /* Number of RTP ports (default 100) */
    bool use_null_audio;            /* Use null audio device (no sound) */
    uint32_t log_level;             /* PJSIP log level (0-6) */

    /* TLS settings */
    char tls_ca_file[512];          /* CA certificate file (empty = not configured) */
    char tls_cert_file[512];        /* Client certificate file */
    char tls_key_file[512];         /* Client private key file */
    bool tls_verify_server;         /* Verify server certificate */
} vu_ua_config_t;

/*
 * Follow 3xx redirects (re-INVITE the Contact target) instead of ending the
 * call with the 3xx status. Off by default. May be set before vu_ua_init().
 */
void vu_ua_set_follow_redirects(bool follow);

/*
 * Deliver a DTMF digit to the registered callback, as if signalled. Used by
 * the in-band detector.
 */
void vu_ua_dispatch_dtmf(int call_id, char digit, int duration_ms,
                         vu_dtmf_method_t method);

/*
 * Get default UA configuration
 */
vu_ua_config_t vu_ua_default_config(void);

/*
 * Initialize the SIP User Agent
 */
vu_error_t vu_ua_init(const vu_ua_config_t *config);

/*
 * Restrict the active codec set to those whose codec id matches `spec`
 * (e.g. "PCMU/8000/1"). All other codecs are disabled (priority 0) and the
 * match is set to highest priority. A NULL/empty spec is a no-op (all codecs
 * left enabled). Must be called after vu_ua_init().
 */
vu_error_t vu_ua_set_codec_filter(const char *spec);

/*
 * Local port the UDP SIP transport is bound to (0 if not running).
 */
uint16_t vu_ua_get_udp_port(void);

/*
 * Shutdown the SIP User Agent
 */
void vu_ua_shutdown(void);

/*
 * Get current UA state
 */
vu_ua_state_t vu_ua_get_state(void);

/*
 * Check if UA is initialized and running
 */
bool vu_ua_is_running(void);

/*
 * Set callbacks
 */
void vu_ua_set_callbacks(const vu_ua_callbacks_t *callbacks);

/*
 * Set account manager for registration callbacks
 */
struct vu_account_manager;
void vu_ua_set_account_manager(struct vu_account_manager *mgr);

/*
 * Set call manager for call state callbacks
 */
struct vu_call_manager;
void vu_ua_set_call_manager(struct vu_call_manager *mgr);

/*
 * Process events (poll-based, use in main loop)
 * Returns number of events processed, or -1 on error.
 * timeout_ms: 0 = no wait, -1 = wait forever
 */
int vu_ua_poll(int timeout_ms);

/*
 * Get PJSUA pool (for memory allocation)
 */
pj_pool_t *vu_ua_get_pool(void);

/*
 * Get UDP transport ID (for account binding)
 * Returns -1 if no UDP transport is available
 */
pjsua_transport_id vu_ua_get_udp_transport_id(void);

/*
 * Get TCP transport ID (for account binding)
 * Returns -1 if no TCP transport is available
 */
pjsua_transport_id vu_ua_get_tcp_transport_id(void);

/*
 * Get TLS transport ID (for account binding)
 * Returns -1 if no TLS transport is available
 */
pjsua_transport_id vu_ua_get_tls_transport_id(void);

#endif /* VU_SIP_UA_H */
