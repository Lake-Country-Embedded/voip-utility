/*
 * voip-utility - SIP VoIP Testing Utility
 * Expectation evaluation. A criterion compiles one expectation step into a
 * state machine fed live events, yielding a pass/fail verdict with timing.
 * PJSIP-free and unit-testable.
 */

#ifndef VU_CONDITION_EVAL_H
#define VU_CONDITION_EVAL_H

#include "test/test_parser.h"
#include "core/event_bus.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    VU_CRIT_PENDING = 0,
    VU_CRIT_PASSED,
    VU_CRIT_FAILED
} vu_crit_status_t;

typedef struct vu_criterion vu_criterion_t;

/*
 * Create a criterion for an expectation (or make_call outcome) step, targeting
 * events for `call_id`, armed at start_ms (wall-clock ms). Returns NULL if the
 * step is not an expectation. `call_id < 0` matches events for any call.
 */
vu_criterion_t *vu_criterion_create(const vu_step_t *step, int call_id, uint64_t start_ms);

/* Feed an event observed at now_ms (wall-clock ms). */
void vu_criterion_on_event(vu_criterion_t *c, const vu_event_t *ev, uint64_t now_ms);

/* Verdict at now_ms; applies timeouts / timing windows. */
vu_crit_status_t vu_criterion_status(vu_criterion_t *c, uint64_t now_ms);

/* Absolute wall-clock deadline (ms); the engine can wait at most until here. */
uint64_t vu_criterion_deadline(const vu_criterion_t *c);

/* Human-readable reason for the current verdict. */
const char *vu_criterion_reason(const vu_criterion_t *c);

/* Elapsed ms from arm to satisfaction (0 if not satisfied by timing). */
double vu_criterion_actual_ms(const vu_criterion_t *c);

void vu_criterion_destroy(vu_criterion_t *c);

#endif /* VU_CONDITION_EVAL_H */
