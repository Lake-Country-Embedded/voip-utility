/*
 * voip-utility - SIP VoIP Testing Utility
 * Expectation evaluation implementation.
 */

#include "test/condition_eval.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct vu_criterion {
    vu_step_t step;
    int call_id;
    uint64_t start_ms;
    uint64_t deadline_ms;
    vu_crit_status_t status;
    char reason[192];
    double actual_ms;

    /* Accumulators. */
    char dtmf_buf[128];
    int dtmf_len;
    int target_state;         /* vu_call_status_t for expect_state */
    int beeps;                /* matching beeps seen */
    double last_beep_start_ms;
    bool audio_in_run;
    double audio_run_start_ms;
    bool saw_ringing;         /* make_call */
};

static int state_from_string(const char *s)
{
    if (!s) return VU_CS_CONNECTED;
    if (strcmp(s, "connected") == 0) return VU_CS_CONNECTED;
    if (strcmp(s, "ringing") == 0)   return VU_CS_RINGING;
    if (strcmp(s, "calling") == 0)   return VU_CS_CALLING;
    if (strcmp(s, "idle") == 0 || strcmp(s, "disconnected") == 0) return VU_CS_DISCONNECTED;
    return VU_CS_CONNECTED;
}

static void set_reason(vu_criterion_t *c, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->reason, sizeof(c->reason), fmt, ap);
    va_end(ap);
}

vu_criterion_t *vu_criterion_create(const vu_step_t *step, int call_id, uint64_t start_ms)
{
    if (!step) return NULL;

    vu_criterion_t *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->step = *step;
    c->call_id = call_id;
    c->start_ms = start_ms;
    c->status = VU_CRIT_PENDING;

    int timeout = step->timeout_ms > 0 ? step->timeout_ms : 10000;
    int window = step->window_ms > 0 ? step->window_ms : timeout;

    switch (step->type) {
    case VU_STEP_EXPECT_STATE:
        c->target_state = state_from_string(step->str);
        c->deadline_ms = start_ms + (uint64_t)(step->max_ms > 0 ? step->max_ms : timeout);
        set_reason(c, "did not reach state '%s' in time", step->str);
        break;
    case VU_STEP_MAKE_CALL:
        c->deadline_ms = start_ms + (uint64_t)timeout;
        set_reason(c, "call did not reach outcome '%s' in time", step->str);
        break;
    case VU_STEP_EXPECT_DTMF:
        c->deadline_ms = start_ms + (uint64_t)timeout;
        if (step->str[0] == '\0') { c->status = VU_CRIT_PASSED; set_reason(c, "empty pattern"); }
        else set_reason(c, "DTMF '%s' not received", step->str);
        break;
    case VU_STEP_EXPECT_BEEP:
        c->deadline_ms = start_ms + (uint64_t)window;
        set_reason(c, "expected %d beep(s), got 0", step->count);
        break;
    case VU_STEP_EXPECT_AUDIO:
        c->deadline_ms = start_ms + (uint64_t)window;
        set_reason(c, "no sustained audio >= %.0f dB for %d ms",
                   step->min_level_db, step->min_duration_ms);
        break;
    case VU_STEP_EXPECT_HANGUP:
        c->deadline_ms = start_ms + (uint64_t)(step->max_ms > 0 ? step->max_ms : timeout);
        set_reason(c, "no remote hangup within window");
        break;
    default:
        /* Not an expectation. */
        free(c);
        return NULL;
    }
    return c;
}

static bool matches_call(const vu_criterion_t *c, const vu_event_t *ev)
{
    return c->call_id < 0 || ev->call_id == c->call_id;
}

static void pass(vu_criterion_t *c, uint64_t now_ms, const char *why)
{
    c->status = VU_CRIT_PASSED;
    c->actual_ms = (double)(now_ms - c->start_ms);
    set_reason(c, "%s", why);
}

static void fail(vu_criterion_t *c, const char *why)
{
    c->status = VU_CRIT_FAILED;
    set_reason(c, "%s", why);
}

void vu_criterion_on_event(vu_criterion_t *c, const vu_event_t *ev, uint64_t now_ms)
{
    if (!c || !ev || c->status != VU_CRIT_PENDING) return;
    if (!matches_call(c, ev)) return;

    const vu_step_t *s = &c->step;

    switch (s->type) {
    case VU_STEP_EXPECT_STATE:
        if (ev->type == VU_EV_CALL_STATE && ev->u.call_state.state == c->target_state) {
            double elapsed = (double)(now_ms - c->start_ms);
            if (s->min_ms > 0 && elapsed < s->min_ms) {
                fail(c, "reached state too early");
            } else {
                pass(c, now_ms, "reached expected state");
            }
        }
        break;

    case VU_STEP_MAKE_CALL: {
        if (ev->type != VU_EV_CALL_STATE && ev->type != VU_EV_CALL_ENDED) break;
        int st = (ev->type == VU_EV_CALL_STATE) ? ev->u.call_state.state : VU_CS_DISCONNECTED;
        bool want_accepted = strcmp(s->str, "accepted") == 0 || s->str[0] == '\0';
        bool want_ringing  = strcmp(s->str, "ringing") == 0;
        bool want_rejected = strcmp(s->str, "rejected") == 0;

        if (st == VU_CS_RINGING) c->saw_ringing = true;

        if (want_accepted) {
            if (st == VU_CS_CONNECTED) pass(c, now_ms, "call accepted");
            else if (st == VU_CS_DISCONNECTED) fail(c, "call failed/rejected, expected accept");
        } else if (want_ringing) {
            if (st == VU_CS_RINGING || st == VU_CS_CONNECTED) pass(c, now_ms, "call rang");
            else if (st == VU_CS_DISCONNECTED) fail(c, "call ended before ringing");
        } else if (want_rejected) {
            if (st == VU_CS_DISCONNECTED) pass(c, now_ms, "call rejected as expected");
            else if (st == VU_CS_CONNECTED) fail(c, "call accepted, expected rejection");
        }
        break;
    }

    case VU_STEP_EXPECT_DTMF:
        if (ev->type == VU_EV_DTMF && c->dtmf_len < (int)sizeof(c->dtmf_buf) - 1) {
            c->dtmf_buf[c->dtmf_len++] = ev->u.dtmf.digit;
            c->dtmf_buf[c->dtmf_len] = '\0';
            if (strstr(c->dtmf_buf, s->str)) pass(c, now_ms, "DTMF pattern matched");
        }
        break;

    case VU_STEP_EXPECT_BEEP:
        if (ev->type == VU_EV_BEEP) {
            double freq = ev->u.beep.frequency_hz;
            if (s->frequency_hz > 0 && fabs(freq - s->frequency_hz) > s->tolerance_hz) {
                break;  /* off-target beep: ignore */
            }
            double start_ms = ev->u.beep.start_time_sec * 1000.0;
            if (s->cadence_ms > 0 && c->beeps >= 1) {
                double interval = start_ms - c->last_beep_start_ms;
                double tol = s->cadence_tol_ms > 0 ? s->cadence_tol_ms : 150;
                if (fabs(interval - s->cadence_ms) > tol) {
                    fail(c, "beep cadence out of tolerance");
                    break;
                }
            }
            c->last_beep_start_ms = start_ms;
            c->beeps++;
            if (c->beeps >= s->count) pass(c, now_ms, "beep count/cadence satisfied");
        }
        break;

    case VU_STEP_EXPECT_AUDIO:
        if (ev->type == VU_EV_MEDIA_LEVEL) {
            bool loud = !ev->u.level.silence && ev->u.level.rms_db >= s->min_level_db;
            if (loud) {
                if (!c->audio_in_run) {
                    c->audio_in_run = true;
                    c->audio_run_start_ms = (double)ev->ts_ms;
                } else if ((double)ev->ts_ms - c->audio_run_start_ms >= s->min_duration_ms) {
                    pass(c, now_ms, "sustained audio detected");
                }
            } else {
                c->audio_in_run = false;
            }
        }
        break;

    case VU_STEP_EXPECT_HANGUP:
        if (ev->type == VU_EV_CALL_ENDED ||
            (ev->type == VU_EV_CALL_STATE && ev->u.call_state.state == VU_CS_DISCONNECTED)) {
            double elapsed = (double)(now_ms - c->start_ms);
            if (s->min_ms > 0 && elapsed < s->min_ms) fail(c, "remote hung up too early");
            else pass(c, now_ms, "remote hung up within window");
        }
        break;

    default:
        break;
    }
}

vu_crit_status_t vu_criterion_status(vu_criterion_t *c, uint64_t now_ms)
{
    if (!c) return VU_CRIT_FAILED;
    if (c->status == VU_CRIT_PENDING && now_ms >= c->deadline_ms) {
        /* Deadline hit while still pending -> failure (reason already set to
         * the expectation-specific timeout message; refine beep count). */
        if (c->step.type == VU_STEP_EXPECT_BEEP) {
            set_reason(c, "expected %d beep(s), got %d", c->step.count, c->beeps);
        } else if (c->step.type == VU_STEP_EXPECT_DTMF) {
            set_reason(c, "DTMF '%s' not received (got '%s')", c->step.str, c->dtmf_buf);
        }
        c->status = VU_CRIT_FAILED;
    }
    return c->status;
}

uint64_t vu_criterion_deadline(const vu_criterion_t *c) { return c ? c->deadline_ms : 0; }
const char *vu_criterion_reason(const vu_criterion_t *c) { return c ? c->reason : ""; }
double vu_criterion_actual_ms(const vu_criterion_t *c) { return c ? c->actual_ms : 0.0; }
void vu_criterion_destroy(vu_criterion_t *c) { free(c); }
