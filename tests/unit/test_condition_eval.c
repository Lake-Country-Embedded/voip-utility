/*
 * Unit tests for expectation criteria. Fully deterministic: synthetic events
 * and explicit timestamps, no real clock or PJSIP.
 */

#include "unity.h"
#include "test/condition_eval.h"
#include "core/event_bus.h"

#include <string.h>

#define T0 1000ULL   /* arm time */

void setUp(void) {}
void tearDown(void) {}

static vu_step_t step(vu_step_type_t type)
{
    vu_step_t s;
    memset(&s, 0, sizeof(s));
    s.type = type;
    s.timeout_ms = 5000;
    s.tolerance_hz = 50;
    s.min_level_db = -40;
    return s;
}

static vu_event_t call_state_ev(int call_id, int state)
{
    vu_event_t e; memset(&e, 0, sizeof(e));
    e.type = VU_EV_CALL_STATE; e.call_id = call_id; e.u.call_state.state = state;
    return e;
}
static vu_event_t dtmf_ev(int call_id, char d)
{
    vu_event_t e; memset(&e, 0, sizeof(e));
    e.type = VU_EV_DTMF; e.call_id = call_id; e.u.dtmf.digit = d;
    return e;
}
static vu_event_t beep_ev(int call_id, double freq, double start_sec)
{
    vu_event_t e; memset(&e, 0, sizeof(e));
    e.type = VU_EV_BEEP; e.call_id = call_id;
    e.u.beep.frequency_hz = freq; e.u.beep.start_time_sec = start_sec;
    return e;
}
static vu_event_t level_ev(int call_id, float db, bool silence, uint64_t ts_ms)
{
    vu_event_t e; memset(&e, 0, sizeof(e));
    e.type = VU_EV_MEDIA_LEVEL; e.call_id = call_id; e.ts_ms = ts_ms;
    e.u.level.rms_db = db; e.u.level.silence = silence;
    return e;
}

void test_expect_state_connected(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_STATE);
    strcpy(s.str, "connected"); s.max_ms = 3000;
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    vu_event_t e = call_state_ev(5, VU_CS_CONNECTED);
    vu_criterion_on_event(c, &e, T0 + 800);
    TEST_ASSERT_EQUAL_INT(VU_CRIT_PASSED, vu_criterion_status(c, T0 + 800));
    TEST_ASSERT_FLOAT_WITHIN(1.0, 800.0, vu_criterion_actual_ms(c));
    vu_criterion_destroy(c);
}

void test_expect_state_too_early(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_STATE);
    strcpy(s.str, "connected"); s.min_ms = 500; s.max_ms = 3000;
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    vu_event_t e = call_state_ev(5, VU_CS_CONNECTED);
    vu_criterion_on_event(c, &e, T0 + 100);   /* before min */
    TEST_ASSERT_EQUAL_INT(VU_CRIT_FAILED, vu_criterion_status(c, T0 + 100));
    vu_criterion_destroy(c);
}

void test_expect_state_timeout(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_STATE);
    strcpy(s.str, "connected"); s.max_ms = 1000;
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    /* no event; past deadline */
    TEST_ASSERT_EQUAL_INT(VU_CRIT_FAILED, vu_criterion_status(c, T0 + 1500));
    vu_criterion_destroy(c);
}

void test_expect_state_wrong_call_ignored(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_STATE);
    strcpy(s.str, "connected"); s.max_ms = 3000;
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    vu_event_t e = call_state_ev(9, VU_CS_CONNECTED);   /* different call */
    vu_criterion_on_event(c, &e, T0 + 100);
    TEST_ASSERT_EQUAL_INT(VU_CRIT_PENDING, vu_criterion_status(c, T0 + 100));
    vu_criterion_destroy(c);
}

void test_expect_dtmf_match(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_DTMF);
    strcpy(s.str, "123");
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    vu_event_t a = dtmf_ev(5, '1'), b = dtmf_ev(5, '2'), d = dtmf_ev(5, '3');
    vu_criterion_on_event(c, &a, T0 + 10);
    vu_criterion_on_event(c, &b, T0 + 20);
    TEST_ASSERT_EQUAL_INT(VU_CRIT_PENDING, vu_criterion_status(c, T0 + 20));
    vu_criterion_on_event(c, &d, T0 + 30);
    TEST_ASSERT_EQUAL_INT(VU_CRIT_PASSED, vu_criterion_status(c, T0 + 30));
    vu_criterion_destroy(c);
}

void test_expect_dtmf_timeout(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_DTMF);
    strcpy(s.str, "123"); s.timeout_ms = 1000;
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    vu_event_t a = dtmf_ev(5, '1');
    vu_criterion_on_event(c, &a, T0 + 10);
    TEST_ASSERT_EQUAL_INT(VU_CRIT_FAILED, vu_criterion_status(c, T0 + 1200));
    vu_criterion_destroy(c);
}

void test_expect_beep_count(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_BEEP);
    s.count = 3; s.frequency_hz = 1000; s.window_ms = 5000;
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    vu_event_t b1 = beep_ev(5, 1005, 0.5), b2 = beep_ev(5, 995, 1.5), b3 = beep_ev(5, 1000, 2.5);
    vu_criterion_on_event(c, &b1, T0 + 500);
    vu_criterion_on_event(c, &b2, T0 + 1500);
    TEST_ASSERT_EQUAL_INT(VU_CRIT_PENDING, vu_criterion_status(c, T0 + 1500));
    vu_criterion_on_event(c, &b3, T0 + 2500);
    TEST_ASSERT_EQUAL_INT(VU_CRIT_PASSED, vu_criterion_status(c, T0 + 2500));
    vu_criterion_destroy(c);
}

void test_expect_beep_offtarget_ignored(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_BEEP);
    s.count = 1; s.frequency_hz = 1000; s.tolerance_hz = 50; s.window_ms = 1000;
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    vu_event_t off = beep_ev(5, 1500, 0.2);   /* out of tolerance */
    vu_criterion_on_event(c, &off, T0 + 200);
    TEST_ASSERT_EQUAL_INT(VU_CRIT_FAILED, vu_criterion_status(c, T0 + 1100));
    vu_criterion_destroy(c);
}

void test_expect_beep_cadence_fail(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_BEEP);
    s.count = 3; s.frequency_hz = 1000; s.cadence_ms = 1000; s.cadence_tol_ms = 100; s.window_ms = 5000;
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    vu_event_t b1 = beep_ev(5, 1000, 0.0), b2 = beep_ev(5, 1000, 1.0), b3 = beep_ev(5, 1000, 3.0);
    vu_criterion_on_event(c, &b1, T0 + 0);
    vu_criterion_on_event(c, &b2, T0 + 1000);   /* 1000ms ok */
    vu_criterion_on_event(c, &b3, T0 + 3000);   /* 2000ms interval -> cadence fail */
    TEST_ASSERT_EQUAL_INT(VU_CRIT_FAILED, vu_criterion_status(c, T0 + 3000));
    vu_criterion_destroy(c);
}

void test_expect_audio_sustained(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_AUDIO);
    s.min_level_db = -30; s.min_duration_ms = 500; s.window_ms = 5000;
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    /* loud frames spanning >= 500ms (tap ts_ms) */
    for (uint64_t ts = 0; ts <= 600; ts += 100) {
        vu_event_t e = level_ev(5, -20.0f, false, ts);
        vu_criterion_on_event(c, &e, T0 + ts);
    }
    TEST_ASSERT_EQUAL_INT(VU_CRIT_PASSED, vu_criterion_status(c, T0 + 600));
    vu_criterion_destroy(c);
}

void test_expect_audio_silence_timeout(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_AUDIO);
    s.min_level_db = -30; s.min_duration_ms = 500; s.window_ms = 1000;
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    for (uint64_t ts = 0; ts <= 900; ts += 100) {
        vu_event_t e = level_ev(5, -70.0f, true, ts);   /* silence */
        vu_criterion_on_event(c, &e, T0 + ts);
    }
    TEST_ASSERT_EQUAL_INT(VU_CRIT_FAILED, vu_criterion_status(c, T0 + 1100));
    vu_criterion_destroy(c);
}

void test_make_call_accepted(void)
{
    vu_step_t s = step(VU_STEP_MAKE_CALL);
    strcpy(s.str, "accepted");
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    vu_event_t e = call_state_ev(5, VU_CS_CONNECTED);
    vu_criterion_on_event(c, &e, T0 + 300);
    TEST_ASSERT_EQUAL_INT(VU_CRIT_PASSED, vu_criterion_status(c, T0 + 300));
    vu_criterion_destroy(c);
}

void test_make_call_rejected_but_accepted_fails(void)
{
    vu_step_t s = step(VU_STEP_MAKE_CALL);
    strcpy(s.str, "rejected");
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    vu_event_t e = call_state_ev(5, VU_CS_CONNECTED);
    vu_criterion_on_event(c, &e, T0 + 300);
    TEST_ASSERT_EQUAL_INT(VU_CRIT_FAILED, vu_criterion_status(c, T0 + 300));
    vu_criterion_destroy(c);
}

void test_expect_hangup_within_window(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_HANGUP);
    s.min_ms = 1000; s.max_ms = 5000;
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    vu_event_t e; memset(&e, 0, sizeof(e));
    e.type = VU_EV_CALL_ENDED; e.call_id = 5;
    vu_criterion_on_event(c, &e, T0 + 2000);
    TEST_ASSERT_EQUAL_INT(VU_CRIT_PASSED, vu_criterion_status(c, T0 + 2000));
    vu_criterion_destroy(c);
}

void test_expect_hangup_too_early(void)
{
    vu_step_t s = step(VU_STEP_EXPECT_HANGUP);
    s.min_ms = 2000; s.max_ms = 5000;
    vu_criterion_t *c = vu_criterion_create(&s, 5, T0);
    vu_event_t e; memset(&e, 0, sizeof(e));
    e.type = VU_EV_CALL_ENDED; e.call_id = 5;
    vu_criterion_on_event(c, &e, T0 + 500);   /* before min */
    TEST_ASSERT_EQUAL_INT(VU_CRIT_FAILED, vu_criterion_status(c, T0 + 500));
    vu_criterion_destroy(c);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_expect_state_connected);
    RUN_TEST(test_expect_state_too_early);
    RUN_TEST(test_expect_state_timeout);
    RUN_TEST(test_expect_state_wrong_call_ignored);
    RUN_TEST(test_expect_dtmf_match);
    RUN_TEST(test_expect_dtmf_timeout);
    RUN_TEST(test_expect_beep_count);
    RUN_TEST(test_expect_beep_offtarget_ignored);
    RUN_TEST(test_expect_beep_cadence_fail);
    RUN_TEST(test_expect_audio_sustained);
    RUN_TEST(test_expect_audio_silence_timeout);
    RUN_TEST(test_make_call_accepted);
    RUN_TEST(test_make_call_rejected_but_accepted_fails);
    RUN_TEST(test_expect_hangup_within_window);
    RUN_TEST(test_expect_hangup_too_early);
    return UNITY_END();
}
