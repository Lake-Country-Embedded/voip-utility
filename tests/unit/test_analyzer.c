/*
 * Unit tests for the FFT analyzer's per-frame frequency detection.
 * These are sample-rate parameterized to guard the dynamic-rate work.
 */

#include "unity.h"
#include "audio/analyzer.h"
#include "wav_fixtures.h"

#include <stdlib.h>

void setUp(void) {}
void tearDown(void) {}

static vu_analyzer_config_t cfg_for(int sample_rate)
{
    vu_analyzer_config_t c = {
        .sample_rate = sample_rate,
        .fft_size = 512,
        .min_level_db = -40.0f,
        .freq_tolerance_hz = 50.0f,
    };
    return c;
}

/* Detect a pure tone within one FFT bin, at a given sample rate. */
static void assert_detects(int sample_rate, double freq_hz)
{
    vu_analyzer_config_t c = cfg_for(sample_rate);
    vu_analyzer_t *a = vu_analyzer_create(&c);
    TEST_ASSERT_NOT_NULL(a);

    int16_t buf[512];
    vu_test_gen_sine(buf, 512, freq_hz, sample_rate, 0.8);

    vu_freq_result_t r;
    TEST_ASSERT_TRUE(vu_analyzer_detect_frequency(a, buf, 512, &r));
    TEST_ASSERT_TRUE(r.valid);

    double bin_width = (double)sample_rate / 512.0;
    /* Peak is quantized to a bin; allow one bin of error. */
    TEST_ASSERT_FLOAT_WITHIN(bin_width, freq_hz, r.frequency);

    vu_analyzer_destroy(a);
}

void test_detect_1khz_at_8000(void)  { assert_detects(8000, 1000.0); }
void test_detect_1khz_at_16000(void) { assert_detects(16000, 1000.0); }
void test_detect_1khz_at_44100(void) { assert_detects(44100, 1000.0); }
void test_detect_400hz_at_8000(void) { assert_detects(8000, 400.0); }
void test_detect_2khz_at_16000(void) { assert_detects(16000, 2000.0); }

void test_silence_is_invalid(void)
{
    vu_analyzer_config_t c = cfg_for(16000);
    vu_analyzer_t *a = vu_analyzer_create(&c);
    int16_t buf[512];
    vu_test_gen_silence(buf, 512);

    vu_freq_result_t r;
    TEST_ASSERT_TRUE(vu_analyzer_detect_frequency(a, buf, 512, &r));
    TEST_ASSERT_FALSE(r.valid);
    vu_analyzer_destroy(a);
}

void test_level_silence_vs_tone(void)
{
    vu_analyzer_config_t c = cfg_for(16000);
    vu_analyzer_t *a = vu_analyzer_create(&c);

    int16_t tone[512], sil[512];
    vu_test_gen_sine(tone, 512, 1000.0, 16000, 0.8);
    vu_test_gen_silence(sil, 512);

    vu_level_result_t lt, ls;
    TEST_ASSERT_TRUE(vu_analyzer_calculate_level(a, tone, 512, &lt));
    TEST_ASSERT_TRUE(vu_analyzer_calculate_level(a, sil, 512, &ls));
    TEST_ASSERT_FALSE(lt.is_silence);
    TEST_ASSERT_TRUE(ls.is_silence);
    TEST_ASSERT_TRUE(lt.rms_db > ls.rms_db);
    vu_analyzer_destroy(a);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_detect_1khz_at_8000);
    RUN_TEST(test_detect_1khz_at_16000);
    RUN_TEST(test_detect_1khz_at_44100);
    RUN_TEST(test_detect_400hz_at_8000);
    RUN_TEST(test_detect_2khz_at_16000);
    RUN_TEST(test_silence_is_invalid);
    RUN_TEST(test_level_silence_vs_tone);
    return UNITY_END();
}
