/*
 * Unit tests for the in-band DTMF detector, driven with synthetic tones.
 */

#include "unity.h"
#include "audio/dtmf_detector.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SAMPLES (48000 * 10)

static int16_t g_pcm[MAX_SAMPLES];
static size_t g_len;
static char g_digits[64];
static int g_durations[64];
static int g_count;

static const char *KEYS = "123A456B789C*0#D";
static const double ROWS[4] = { 697.0, 770.0, 852.0, 941.0 };
static const double COLS[4] = { 1209.0, 1336.0, 1477.0, 1633.0 };

static void on_digit(char digit, int duration_ms, void *user)
{
    (void)user;
    if (g_count < 64) {
        g_digits[g_count] = digit;
        g_durations[g_count] = duration_ms;
        g_count++;
        g_digits[g_count] = '\0';
    }
}

void setUp(void)
{
    g_len = 0;
    g_count = 0;
    g_digits[0] = '\0';
    srand(1);
}

void tearDown(void) {}

static double amp(double dbfs)
{
    return 32767.0 * pow(10.0, dbfs / 20.0);
}

static void add_tones(unsigned rate, double f1, double db1, double f2, double db2,
                      int ms)
{
    size_t n = (size_t)rate * (size_t)ms / 1000;
    for (size_t i = 0; i < n && g_len < MAX_SAMPLES; i++, g_len++) {
        double t = (double)i / rate;
        double v = 0.0;
        if (f1 > 0) v += amp(db1) * sin(2 * M_PI * f1 * t);
        if (f2 > 0) v += amp(db2) * sin(2 * M_PI * f2 * t);
        g_pcm[g_len] = (int16_t)v;
    }
}

static void add_digit(unsigned rate, char key, double dbfs, double twist_db, int ms)
{
    const char *p = strchr(KEYS, key);
    TEST_ASSERT_NOT_NULL(p);
    int idx = (int)(p - KEYS);
    add_tones(rate, ROWS[idx / 4], dbfs, COLS[idx % 4], dbfs - twist_db, ms);
}

/* A digit as a PBX regenerates it through a wideband codec: clean for one
 * window, then the row tone overshoots and clips for 50 ms, then settles. */
static void add_overshooting_digit(unsigned rate, char key, int ms)
{
    const char *p = strchr(KEYS, key);
    TEST_ASSERT_NOT_NULL(p);
    int idx = (int)(p - KEYS);
    double row = ROWS[idx / 4], col = COLS[idx % 4];
    size_t start = g_len;
    add_tones(rate, row, -12.0, col, -12.0, 30);
    size_t hot = (size_t)rate * 50 / 1000;
    for (size_t i = 0; i < hot && g_len < MAX_SAMPLES; i++, g_len++) {
        double t = (double)(g_len - start) / rate;
        double v = amp(0.0) * sin(2 * M_PI * row * t) + amp(-16.0) * sin(2 * M_PI * col * t);
        g_pcm[g_len] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    add_tones(rate, row, -12.0, col, -12.0, ms - 80);
}

static void add_silence(unsigned rate, int ms)
{
    add_tones(rate, 0, 0, 0, 0, ms);
}

static void add_noise(double dbfs)
{
    double a = amp(dbfs) * sqrt(3.0);   /* uniform noise RMS = a / sqrt(3) */
    for (size_t i = 0; i < g_len; i++) {
        double v = g_pcm[i] + a * (2.0 * rand() / RAND_MAX - 1.0);
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        g_pcm[i] = (int16_t)v;
    }
}

/* Feed in 20 ms frames, as the conference bridge does. */
static void run(unsigned rate)
{
    vu_dtmf_detector_t *d = vu_dtmf_detector_create(rate, 0, on_digit, NULL);
    TEST_ASSERT_NOT_NULL(d);
    size_t frame = rate / 50;
    for (size_t off = 0; off < g_len; off += frame) {
        size_t n = g_len - off < frame ? g_len - off : frame;
        vu_dtmf_detector_feed(d, g_pcm + off, n);
    }
    vu_dtmf_detector_flush(d);
    vu_dtmf_detector_destroy(d);
}

static void all_digits_at(unsigned rate)
{
    add_silence(rate, 100);
    for (const char *k = KEYS; *k; k++) {
        add_digit(rate, *k, -10.0, 0.0, 100);
        add_silence(rate, 100);
    }
    run(rate);
    TEST_ASSERT_EQUAL_STRING(KEYS, g_digits);
    for (int i = 0; i < g_count; i++) {
        TEST_ASSERT_INT_WITHIN(30, 100, g_durations[i]);
    }
}

static void test_all_digits_16k(void) { all_digits_at(16000); }
static void test_all_digits_8k(void) { all_digits_at(8000); }
static void test_all_digits_48k(void) { all_digits_at(48000); }

static void test_duration_tracks_tone_length(void)
{
    add_digit(16000, '5', -10.0, 0.0, 250);
    add_silence(16000, 100);
    run(16000);
    TEST_ASSERT_EQUAL_STRING("5", g_digits);
    TEST_ASSERT_INT_WITHIN(30, 250, g_durations[0]);
}

static void test_short_digits(void)
{
    add_digit(16000, '1', -10.0, 0.0, 60);
    add_silence(16000, 60);
    add_digit(16000, '2', -10.0, 0.0, 60);
    add_silence(16000, 60);
    run(16000);
    TEST_ASSERT_EQUAL_STRING("12", g_digits);
}

static void test_too_short_is_ignored(void)
{
    add_digit(16000, '1', -10.0, 0.0, 25);
    add_silence(16000, 100);
    run(16000);
    TEST_ASSERT_EQUAL_INT(0, g_count);
}

static void test_repeated_digit_split_by_gap(void)
{
    add_digit(16000, '7', -10.0, 0.0, 100);
    add_silence(16000, 60);
    add_digit(16000, '7', -10.0, 0.0, 100);
    add_silence(16000, 100);
    run(16000);
    TEST_ASSERT_EQUAL_STRING("77", g_digits);
}

static void test_quiet_tones_ignored(void)
{
    add_digit(16000, '3', -45.0, 0.0, 200);
    run(16000);
    TEST_ASSERT_EQUAL_INT(0, g_count);
}

static void test_single_tones_ignored(void)
{
    add_tones(16000, 697.0, -10.0, 0, 0, 300);
    add_tones(16000, 1000.0, -10.0, 0, 0, 300);
    add_tones(16000, 1209.0, -10.0, 0, 0, 300);
    run(16000);
    TEST_ASSERT_EQUAL_INT(0, g_count);
}

static void test_dial_tone_ignored(void)
{
    add_tones(16000, 350.0, -10.0, 440.0, -10.0, 500);
    run(16000);
    TEST_ASSERT_EQUAL_INT(0, g_count);
}

static void test_noise_ignored(void)
{
    add_silence(16000, 2000);
    add_noise(-10.0);
    run(16000);
    TEST_ASSERT_EQUAL_INT(0, g_count);
}

static void test_digits_in_noise(void)
{
    for (const char *k = "159#"; *k; k++) {
        add_digit(16000, *k, -10.0, 0.0, 100);
        add_silence(16000, 100);
    }
    add_noise(-30.0);
    run(16000);
    TEST_ASSERT_EQUAL_STRING("159#", g_digits);
}

static void test_back_to_back_digits(void)
{
    for (const char *k = "590*#"; *k; k++) add_digit(16000, *k, -10.0, 0.0, 90);
    add_silence(16000, 100);
    run(16000);
    TEST_ASSERT_EQUAL_STRING("590*#", g_digits);
    for (int i = 0; i < g_count; i++) TEST_ASSERT_INT_WITHIN(30, 90, g_durations[i]);
}

static void test_overshoot_at_onset(void)
{
    for (const char *k = "1590*#"; *k; k++) add_overshooting_digit(16000, *k, 130);
    add_silence(16000, 100);
    run(16000);
    TEST_ASSERT_EQUAL_STRING("1590*#", g_digits);
    for (int i = 0; i < g_count; i++) TEST_ASSERT_INT_WITHIN(30, 130, g_durations[i]);
}

static void test_twist(void)
{
    add_digit(16000, '8', -10.0, 6.0, 100);    /* within limits */
    add_silence(16000, 100);
    add_digit(16000, '9', -10.0, 12.0, 100);   /* too much twist */
    add_silence(16000, 100);
    run(16000);
    TEST_ASSERT_EQUAL_STRING("8", g_digits);
}

static void test_rejects_bad_rate(void)
{
    TEST_ASSERT_NULL(vu_dtmf_detector_create(4000, 0, on_digit, NULL));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_all_digits_16k);
    RUN_TEST(test_all_digits_8k);
    RUN_TEST(test_all_digits_48k);
    RUN_TEST(test_duration_tracks_tone_length);
    RUN_TEST(test_short_digits);
    RUN_TEST(test_too_short_is_ignored);
    RUN_TEST(test_repeated_digit_split_by_gap);
    RUN_TEST(test_quiet_tones_ignored);
    RUN_TEST(test_single_tones_ignored);
    RUN_TEST(test_dial_tone_ignored);
    RUN_TEST(test_noise_ignored);
    RUN_TEST(test_digits_in_noise);
    RUN_TEST(test_twist);
    RUN_TEST(test_back_to_back_digits);
    RUN_TEST(test_overshoot_at_onset);
    RUN_TEST(test_rejects_bad_rate);
    return UNITY_END();
}
