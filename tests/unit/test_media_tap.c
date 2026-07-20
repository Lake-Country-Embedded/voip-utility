/*
 * Unit tests for the live media analysis tap.
 * Feeds synthetic PCM (as 20 ms frames, like the conference bridge would) and
 * asserts real-time BEEP and MEDIA_LEVEL events appear on the event bus.
 */

#include "unity.h"
#include "core/media_tap.h"
#include "core/event_bus.h"
#include "config/config.h"
#include "wav_fixtures.h"

#include <stdlib.h>

#define RATE 16000
#define FRAME 320   /* 20 ms @ 16 kHz */

void setUp(void) {}
void tearDown(void) {}

static vu_beep_config_t beep_cfg(void)
{
    vu_beep_config_t c = {
        .min_level_db = -40.0,
        .min_duration_sec = 0.05,
        .max_duration_sec = 5.0,
        .target_freq_hz = 0.0,
        .freq_tolerance_hz = 50.0,
        .gap_duration_sec = 0.1,
    };
    return c;
}

/* Feed a mono buffer to the tap in 20 ms chunks. */
static void feed_frames(vu_media_tap_t *tap, const int16_t *buf, size_t n)
{
    size_t off = 0;
    while (off < n) {
        size_t chunk = (n - off < FRAME) ? (n - off) : FRAME;
        vu_media_tap_feed(tap, buf + off, chunk, 0);
        off += chunk;
    }
}

/* Drain the bus, counting events by type. */
static void drain(vu_event_bus_t *bus, int *beeps, int *levels,
                  int *silence_levels, double *first_beep_freq)
{
    *beeps = *levels = *silence_levels = 0;
    *first_beep_freq = 0;
    vu_event_t e;
    while (vu_event_bus_try_pop(bus, &e)) {
        if (e.type == VU_EV_BEEP) {
            if (*beeps == 0) *first_beep_freq = e.u.beep.frequency_hz;
            (*beeps)++;
        } else if (e.type == VU_EV_MEDIA_LEVEL) {
            (*levels)++;
            if (e.u.level.silence) (*silence_levels)++;
        }
    }
}

void test_three_live_beeps(void)
{
    vu_event_bus_t *bus = vu_event_bus_create();
    vu_beep_config_t cfg = beep_cfg();
    vu_media_tap_t *tap = vu_media_tap_create(bus, RATE, 512, &cfg, 3);
    TEST_ASSERT_NOT_NULL(tap);

    /* 3 beeps: 300 ms tone @1000 Hz + 150 ms silence each. */
    size_t tone_n = RATE * 300 / 1000;
    size_t gap_n = RATE * 150 / 1000;
    size_t per = tone_n + gap_n;
    size_t total = per * 3;
    int16_t *buf = malloc(total * sizeof(int16_t));
    TEST_ASSERT_NOT_NULL(buf);
    for (int b = 0; b < 3; b++) {
        vu_test_gen_sine(buf + b * per, tone_n, 1000.0, RATE, 0.6);
        vu_test_gen_silence(buf + b * per + tone_n, gap_n);
    }

    feed_frames(tap, buf, total);
    vu_media_tap_destroy(tap);   /* joins the analysis thread (drains queue) */
    free(buf);

    int beeps, levels, sil, ignored;
    double freq;
    drain(bus, &beeps, &levels, &sil, &freq);

    TEST_ASSERT_EQUAL_INT(3, beeps);
    TEST_ASSERT_TRUE(levels > 0);         /* got level events */
    TEST_ASSERT_TRUE(sil > 0);            /* silence detected in the gaps */
    TEST_ASSERT_TRUE(levels > sil);       /* and non-silence during tones */
    TEST_ASSERT_FLOAT_WITHIN(50.0, 1000.0, freq);
    (void)ignored;

    vu_event_bus_destroy(bus);
}

void test_silence_yields_no_beeps(void)
{
    vu_event_bus_t *bus = vu_event_bus_create();
    vu_beep_config_t cfg = beep_cfg();
    vu_media_tap_t *tap = vu_media_tap_create(bus, RATE, 512, &cfg, 1);

    size_t n = RATE;   /* 1 s of silence */
    int16_t *buf = calloc(n, sizeof(int16_t));
    feed_frames(tap, buf, n);
    vu_media_tap_destroy(tap);
    free(buf);

    int beeps, levels, sil; double freq;
    drain(bus, &beeps, &levels, &sil, &freq);
    TEST_ASSERT_EQUAL_INT(0, beeps);
    TEST_ASSERT_TRUE(levels > 0);
    TEST_ASSERT_EQUAL_INT(levels, sil);   /* every frame flagged silence */

    vu_event_bus_destroy(bus);
}

void test_no_drops_under_normal_feed(void)
{
    vu_event_bus_t *bus = vu_event_bus_create();
    vu_beep_config_t cfg = beep_cfg();
    vu_media_tap_t *tap = vu_media_tap_create(bus, RATE, 512, &cfg, 1);

    size_t n = RATE / 2;   /* 0.5 s < 4 s ring */
    int16_t *buf = malloc(n * sizeof(int16_t));
    vu_test_gen_sine(buf, n, 1000.0, RATE, 0.5);
    feed_frames(tap, buf, n);
    uint64_t dropped = vu_media_tap_dropped(tap);
    vu_media_tap_destroy(tap);
    free(buf);

    TEST_ASSERT_EQUAL_UINT64(0, dropped);
    vu_event_bus_destroy(bus);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_three_live_beeps);
    RUN_TEST(test_silence_yields_no_beeps);
    RUN_TEST(test_no_drops_under_normal_feed);
    return UNITY_END();
}
