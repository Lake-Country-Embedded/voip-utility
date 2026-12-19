/*
 * voip-utility - SIP VoIP Testing Utility
 * Thread-safe event bus. Producers (PJSUA/media-thread callbacks) push events;
 * a consumer waits on them in-process (condvar) or via an eventfd (sd_event).
 */

#ifndef VU_EVENT_BUS_H
#define VU_EVENT_BUS_H

#include "audio/beep_detector.h"   /* vu_beep_event_t */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Event types mirror the json_output event set. */
typedef enum {
    VU_EV_NONE = 0,
    VU_EV_REG_STATE,
    VU_EV_INCOMING_CALL,
    VU_EV_CALL_STATE,
    VU_EV_MEDIA_STATE,
    VU_EV_DTMF,
    VU_EV_BEEP,
    VU_EV_MEDIA_LEVEL,
    VU_EV_CALL_ENDED
} vu_event_type_t;

/*
 * PJSIP-free call status carried in VU_EV_CALL_STATE events, so consumers
 * (condition_eval) don't need to pull in pjsua headers. The SIP layer maps its
 * vu_call_state_t onto these when it pushes events.
 */
typedef enum {
    VU_CS_IDLE = 0,
    VU_CS_CALLING,
    VU_CS_RINGING,
    VU_CS_CONNECTED,
    VU_CS_DISCONNECTED
} vu_call_status_t;

typedef struct vu_event {
    vu_event_type_t type;
    uint64_t ts_ms;         /* producer timestamp (ms) */
    int call_id;            /* associated pjsua call id, or -1 */
    union {
        struct { int code; } reg;
        struct { char from[128]; char to[128]; } incoming;
        struct { int state; int last_status; } call_state;  /* state = vu_call_status_t */
        struct { int media_status; } media_state;
        struct { char digit; int duration_ms; int method; } dtmf;
        vu_beep_event_t beep;
        struct { float rms_db; bool silence; } level;
        struct { int code; char reason[64]; } ended;
    } u;
} vu_event_t;

typedef struct vu_event_bus vu_event_bus_t;

/* Create/destroy. Returns NULL on allocation failure. */
vu_event_bus_t *vu_event_bus_create(void);
void vu_event_bus_destroy(vu_event_bus_t *bus);

/*
 * Push a copy of *ev onto the queue. Thread-safe; safe to call from a PJSUA
 * worker thread. Returns false on allocation failure.
 */
bool vu_event_bus_push(vu_event_bus_t *bus, const vu_event_t *ev);

/*
 * Wait up to timeout_ms for an event, dequeuing into *out.
 *   timeout_ms < 0  -> wait indefinitely
 *   timeout_ms == 0 -> poll (non-blocking)
 * Returns true if an event was dequeued, false on timeout.
 */
bool vu_event_bus_wait(vu_event_bus_t *bus, int timeout_ms, vu_event_t *out);

/* Non-blocking dequeue. Returns true if an event was available. */
bool vu_event_bus_try_pop(vu_event_bus_t *bus, vu_event_t *out);

/*
 * eventfd for external poll loops (readable while the queue is non-empty).
 * Returns -1 if unavailable (in-process waiting still works). Do not read it
 * directly; the bus keeps the counter in sync as events are dequeued.
 */
int vu_event_bus_fd(const vu_event_bus_t *bus);

/* Number of queued events (diagnostics / tests). */
size_t vu_event_bus_pending(vu_event_bus_t *bus);

#endif /* VU_EVENT_BUS_H */
