/*
 * End-to-end analyzer + beep-detector tests over real WAV files at several
 * sample rates. Guards the dynamic-sample-rate fix: reported beep timing must
 * be correct and independent of the file's sample rate.
 */

#include "unity.h"
#include "audio/analyzer.h"
#include "audio/beep_detector.h"
#include "config/config.h"
#include "wav_fixtures.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

void setUp(void) {}
void tearDown(void) {}

/* Run the full analyze->beep pipeline over a freshly written beep WAV. */
static int count_beeps(uint32_t rate, int beeps, double tone_ms, double gap_ms,
                       double *first_duration_out)
{
    char tmpl[] = "/tmp/vu_wav_XXXXXX";
    int fd = mkstemp(tmpl);
    TEST_ASSERT_TRUE(fd >= 0);
    close(fd);
    TEST_ASSERT_EQUAL_INT(0, vu_test_write_beep_wav(tmpl, beeps, 1000.0,
                                                    tone_ms, gap_ms, rate));

    vu_analyzer_config_t acfg = vu_analyzer_default_config();
    vu_analysis_t analysis;
    bool ok = vu_analyzer_analyze_file_full(tmpl, &acfg, &analysis);
    unlink(tmpl);
    TEST_ASSERT_TRUE(ok);

    /* The analysis must report the file's real rate and matching framing. */
    TEST_ASSERT_EQUAL_UINT32(rate, analysis.sample_rate);
    TEST_ASSERT_EQUAL_INT(acfg.fft_size, analysis.fft_size);
    double fd_sec = vu_analysis_frame_duration_sec(&analysis);
    TEST_ASSERT_FLOAT_WITHIN(1e-6, (double)analysis.hop_size / rate, fd_sec);

    vu_config_t cfg = vu_config_defaults();
    vu_beep_detector_t *det = vu_beep_detector_create(&cfg.beep, analysis.sample_rate);
    TEST_ASSERT_NOT_NULL(det);

    vu_level_result_t level = {0};
    for (size_t i = 0; i < analysis.count; i++) {
        level.rms_db = analysis.frames[i].magnitude_db;
        level.is_silence = !analysis.frames[i].valid;
        vu_beep_event_t ev;
        vu_beep_detector_process(det, &analysis.frames[i], &level, i * fd_sec, &ev);
    }
    vu_beep_event_t tail;
    vu_beep_detector_flush(det, analysis.count * fd_sec, &tail);

    const vu_beep_result_t *r = vu_beep_detector_get_result(det);
    int n = r->valid_beep_count;
    if (first_duration_out && n > 0) *first_duration_out = r->beeps[0].duration_sec;

    vu_beep_detector_destroy(det);
    vu_analysis_free(&analysis);
    return n;
}

void test_three_beeps_at_8000(void)
{
    double dur = 0;
    TEST_ASSERT_EQUAL_INT(3, count_beeps(8000, 3, 200.0, 120.0, &dur));
    TEST_ASSERT_FLOAT_WITHIN(0.06, 0.20, dur);   /* ~200 ms, not 2x off */
}

void test_three_beeps_at_16000(void)
{
    double dur = 0;
    TEST_ASSERT_EQUAL_INT(3, count_beeps(16000, 3, 200.0, 120.0, &dur));
    TEST_ASSERT_FLOAT_WITHIN(0.06, 0.20, dur);
}

void test_three_beeps_at_44100(void)
{
    double dur = 0;
    TEST_ASSERT_EQUAL_INT(3, count_beeps(44100, 3, 200.0, 120.0, &dur));
    TEST_ASSERT_FLOAT_WITHIN(0.06, 0.20, dur);
}

/* Duration must be the same regardless of sample rate (the core of the fix). */
void test_duration_rate_independent(void)
{
    double d8 = 0, d16 = 0, d44 = 0;
    count_beeps(8000, 1, 300.0, 120.0, &d8);
    count_beeps(16000, 1, 300.0, 120.0, &d16);
    count_beeps(44100, 1, 300.0, 120.0, &d44);
    TEST_ASSERT_FLOAT_WITHIN(0.05, d8, d16);
    TEST_ASSERT_FLOAT_WITHIN(0.05, d8, d44);
}

/* Non-mono / non-16-bit files are rejected cleanly rather than mis-read. */
void test_stereo_rejected(void)
{
    char tmpl[] = "/tmp/vu_wav_XXXXXX";
    int fd = mkstemp(tmpl); TEST_ASSERT_TRUE(fd >= 0); close(fd);
    int16_t buf[2048];
    for (size_t i = 0; i < 2048; i++) buf[i] = 1000;
    TEST_ASSERT_EQUAL_INT(0, vu_test_write_wav(tmpl, buf, 2048, 16000, 2 /*stereo*/, 16));

    vu_analyzer_config_t acfg = vu_analyzer_default_config();
    vu_analysis_t analysis;
    bool ok = vu_analyzer_analyze_file_full(tmpl, &acfg, &analysis);
    unlink(tmpl);
    TEST_ASSERT_FALSE(ok);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_three_beeps_at_8000);
    RUN_TEST(test_three_beeps_at_16000);
    RUN_TEST(test_three_beeps_at_44100);
    RUN_TEST(test_duration_rate_independent);
    RUN_TEST(test_stereo_rejected);
    return UNITY_END();
}
