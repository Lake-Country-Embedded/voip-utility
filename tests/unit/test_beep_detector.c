/*
 * Unit tests for the beep detector state machine.
 * Drives the detector with synthetic frequency/level frames so behavior is
 * deterministic and independent of FFT/PJSIP.
 */

#include "unity.h"
#include "audio/beep_detector.h"
#include "config/config.h"

#define FRAME_DT 0.02   /* 20 ms per frame */

static vu_beep_config_t base_config(void)
{
    vu_beep_config_t c = {
        .min_level_db = -40.0,
        .min_duration_sec = 0.05,
        .max_duration_sec = 5.0,
        .target_freq_hz = 0.0,     /* any frequency */
        .freq_tolerance_hz = 50.0,
        .gap_duration_sec = 0.1,
    };
    return c;
}

/* Feed one frame. tone=true => a valid tone frame at freq/level_db. */
static void feed(vu_beep_detector_t *d, double time, bool tone,
                 double freq, double level_db)
{
    vu_freq_result_t fr = {
        .frequency = (float)freq,
        .magnitude_db = (float)(tone ? level_db : -90.0),
        .valid = tone,
    };
    vu_level_result_t lr = {
        .rms_db = (float)(tone ? level_db : -90.0),
        .peak_db = (float)(tone ? level_db : -90.0),
        .is_silence = !tone,
    };
    vu_beep_detector_process(d, &fr, &lr, time, NULL);
}

/* Feed n tone frames then m silence frames starting at *time (advanced). */
static void feed_run(vu_beep_detector_t *d, double *time, int n_tone, int n_sil,
                     double freq, double level_db)
{
    for (int i = 0; i < n_tone; i++) { feed(d, *time, true, freq, level_db); *time += FRAME_DT; }
    for (int i = 0; i < n_sil;  i++) { feed(d, *time, false, freq, level_db); *time += FRAME_DT; }
}

void setUp(void) {}
void tearDown(void) {}

void test_single_beep_counted(void)
{
    vu_beep_config_t c = base_config();
    vu_beep_detector_t *d = vu_beep_detector_create(&c, 16000);
    TEST_ASSERT_NOT_NULL(d);

    double t = 0.0;
    feed_run(d, &t, 10, 5, 1000.0, -20.0);   /* 0.2 s tone */

    const vu_beep_result_t *r = vu_beep_detector_get_result(d);
    TEST_ASSERT_EQUAL_INT(1, r->valid_beep_count);
    vu_beep_detector_destroy(d);
}

void test_three_beeps_counted(void)
{
    vu_beep_config_t c = base_config();
    vu_beep_detector_t *d = vu_beep_detector_create(&c, 16000);
    double t = 0.0;
    feed_run(d, &t, 10, 5, 1000.0, -20.0);
    feed_run(d, &t, 10, 5, 1000.0, -20.0);
    feed_run(d, &t, 10, 5, 1000.0, -20.0);

    const vu_beep_result_t *r = vu_beep_detector_get_result(d);
    TEST_ASSERT_EQUAL_INT(3, r->valid_beep_count);
    vu_beep_detector_destroy(d);
}

void test_too_short_beep_rejected(void)
{
    vu_beep_config_t c = base_config();
    vu_beep_detector_t *d = vu_beep_detector_create(&c, 16000);
    double t = 0.0;
    feed_run(d, &t, 1, 5, 1000.0, -20.0);    /* 0.02 s < 0.05 min */

    const vu_beep_result_t *r = vu_beep_detector_get_result(d);
    TEST_ASSERT_EQUAL_INT(0, r->valid_beep_count);
    vu_beep_detector_destroy(d);
}

void test_too_long_beep_rejected(void)
{
    vu_beep_config_t c = base_config();
    c.max_duration_sec = 0.1;   /* tight upper bound */
    vu_beep_detector_t *d = vu_beep_detector_create(&c, 16000);
    double t = 0.0;
    feed_run(d, &t, 20, 5, 1000.0, -20.0);   /* 0.4 s > 0.1 max */

    const vu_beep_result_t *r = vu_beep_detector_get_result(d);
    TEST_ASSERT_EQUAL_INT(0, r->valid_beep_count);
    vu_beep_detector_destroy(d);
}

/* Regression: a tone that runs to the last frame must be emitted via flush(). */
void test_trailing_beep_requires_flush(void)
{
    vu_beep_config_t c = base_config();
    vu_beep_detector_t *d = vu_beep_detector_create(&c, 16000);

    double t = 0.0;
    feed_run(d, &t, 10, 0, 1000.0, -20.0);   /* tone, no trailing silence */

    /* Before flush: streaming machine never saw tone->silence, so 0. */
    TEST_ASSERT_EQUAL_INT(0, vu_beep_detector_get_result(d)->valid_beep_count);

    vu_beep_event_t ev;
    bool got = vu_beep_detector_flush(d, t, &ev);
    TEST_ASSERT_TRUE(got);
    TEST_ASSERT_EQUAL_INT(1, vu_beep_detector_get_result(d)->valid_beep_count);
    vu_beep_detector_destroy(d);
}

/* Regression: peak_level_db must be the max, not the average. */
void test_peak_level_is_max_not_average(void)
{
    vu_beep_config_t c = base_config();
    vu_beep_detector_t *d = vu_beep_detector_create(&c, 16000);

    double t = 0.0;
    feed(d, t, true, 1000.0, -30.0); t += FRAME_DT;
    feed(d, t, true, 1000.0, -10.0); t += FRAME_DT;   /* peak here */
    feed(d, t, true, 1000.0, -30.0); t += FRAME_DT;
    feed(d, t, false, 1000.0, 0.0);  t += FRAME_DT;   /* end beep */

    const vu_beep_result_t *r = vu_beep_detector_get_result(d);
    TEST_ASSERT_EQUAL_INT(1, r->valid_beep_count);
    TEST_ASSERT_FLOAT_WITHIN(0.001, -10.0, r->beeps[0].peak_level_db);
    /* average is (-30-10-30)/3 = -23.3, strictly below the peak */
    TEST_ASSERT_TRUE(r->beeps[0].peak_level_db > r->beeps[0].avg_level_db);
    vu_beep_detector_destroy(d);
}

/* target_freq_hz set: only tones within tolerance count. */
void test_target_frequency_gating(void)
{
    vu_beep_config_t c = base_config();
    c.target_freq_hz = 1000.0;
    c.freq_tolerance_hz = 50.0;
    vu_beep_detector_t *d = vu_beep_detector_create(&c, 16000);

    double t = 0.0;
    feed_run(d, &t, 10, 5, 1200.0, -20.0);   /* off-target: ignored */
    TEST_ASSERT_EQUAL_INT(0, vu_beep_detector_get_result(d)->valid_beep_count);

    feed_run(d, &t, 10, 5, 1000.0, -20.0);   /* on-target: counted */
    TEST_ASSERT_EQUAL_INT(1, vu_beep_detector_get_result(d)->valid_beep_count);
    vu_beep_detector_destroy(d);
}

void test_reset_clears_state(void)
{
    vu_beep_config_t c = base_config();
    vu_beep_detector_t *d = vu_beep_detector_create(&c, 16000);
    double t = 0.0;
    feed_run(d, &t, 10, 5, 1000.0, -20.0);
    TEST_ASSERT_EQUAL_INT(1, vu_beep_detector_get_result(d)->valid_beep_count);

    vu_beep_detector_reset(d);
    TEST_ASSERT_EQUAL_INT(0, vu_beep_detector_get_result(d)->valid_beep_count);
    vu_beep_detector_destroy(d);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_single_beep_counted);
    RUN_TEST(test_three_beeps_counted);
    RUN_TEST(test_too_short_beep_rejected);
    RUN_TEST(test_too_long_beep_rejected);
    RUN_TEST(test_trailing_beep_requires_flush);
    RUN_TEST(test_peak_level_is_max_not_average);
    RUN_TEST(test_target_frequency_gating);
    RUN_TEST(test_reset_clears_state);
    return UNITY_END();
}
