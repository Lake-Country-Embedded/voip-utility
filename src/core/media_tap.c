/*
 * voip-utility - SIP VoIP Testing Utility
 * Live media analysis tap implementation.
 */

#include "core/media_tap.h"
#include "audio/analyzer.h"
#include "audio/beep_detector.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

struct vu_media_tap {
    vu_event_bus_t *bus;
    unsigned sample_rate;
    int fft_size;
    int hop_size;
    int call_id;

    vu_analyzer_t *analyzer;
    vu_beep_detector_t *detector;

    /* Sample ring, guarded by lock. Producer = feed() (media thread);
     * consumer = the analysis thread. The lock is held only for the memcpy in
     * and out, never across the FFT. */
    int16_t *ring;
    size_t ring_cap;
    size_t ring_head;
    size_t ring_tail;
    size_t ring_count;
    uint64_t dropped;

    pthread_mutex_t lock;
    pthread_cond_t cond;
    pthread_t thread;
    bool running;
    bool thread_started;

    /* Analysis-thread-only state: overlapping window accumulation. */
    int16_t *window;
    int window_fill;
    uint64_t frame_index;
};

/* Analyze one full window and emit events. Runs on the analysis thread only. */
static void run_frame(vu_media_tap_t *tap)
{
    vu_freq_result_t fr;
    vu_level_result_t lr;
    vu_analyzer_detect_frequency(tap->analyzer, tap->window, (size_t)tap->fft_size, &fr);
    vu_analyzer_calculate_level(tap->analyzer, tap->window, (size_t)tap->fft_size, &lr);

    double t = (double)tap->frame_index * tap->hop_size / (double)tap->sample_rate;
    tap->frame_index++;

    /* True signal level for expect_audio-style checks. */
    vu_event_t lev;
    memset(&lev, 0, sizeof(lev));
    lev.type = VU_EV_MEDIA_LEVEL;
    lev.call_id = tap->call_id;
    lev.ts_ms = (uint64_t)(t * 1000.0);
    lev.u.level.rms_db = lr.rms_db;
    lev.u.level.silence = lr.is_silence;
    vu_event_bus_push(tap->bus, &lev);

    /* Beep detection uses the same gating as the offline pipeline: the level's
     * silence flag is derived from the spectral peak's validity, not the RMS,
     * so live and post-call beep counts agree. */
    vu_level_result_t beep_level;
    memset(&beep_level, 0, sizeof(beep_level));
    beep_level.rms_db = fr.magnitude_db;
    beep_level.is_silence = !fr.valid;

    vu_beep_event_t ev;
    if (vu_beep_detector_process(tap->detector, &fr, &beep_level, t, &ev)) {
        vu_event_t be;
        memset(&be, 0, sizeof(be));
        be.type = VU_EV_BEEP;
        be.call_id = tap->call_id;
        be.ts_ms = (uint64_t)(ev.end_time_sec * 1000.0);
        be.u.beep = ev;
        vu_event_bus_push(tap->bus, &be);
    }
}

/* Append hop_size fresh samples, processing a frame each time the overlapping
 * window is full (50% overlap, matching vu_analyzer_analyze_file). */
static void process_hop(vu_media_tap_t *tap, const int16_t *hop)
{
    memcpy(tap->window + tap->window_fill, hop, (size_t)tap->hop_size * sizeof(int16_t));
    tap->window_fill += tap->hop_size;

    if (tap->window_fill < tap->fft_size) return;   /* first-frame warmup */

    run_frame(tap);

    /* Slide the window left by one hop, keeping the overlap. */
    int keep = tap->fft_size - tap->hop_size;
    memmove(tap->window, tap->window + tap->hop_size, (size_t)keep * sizeof(int16_t));
    tap->window_fill = keep;
}

static void *analysis_main(void *arg)
{
    vu_media_tap_t *tap = (vu_media_tap_t *)arg;
    int16_t *hop = malloc((size_t)tap->hop_size * sizeof(int16_t));
    if (!hop) return NULL;

    for (;;) {
        pthread_mutex_lock(&tap->lock);
        while (tap->running && tap->ring_count < (size_t)tap->hop_size)
            pthread_cond_wait(&tap->cond, &tap->lock);
        if (!tap->running && tap->ring_count < (size_t)tap->hop_size) {
            pthread_mutex_unlock(&tap->lock);
            break;   /* stopping and no full hop left */
        }
        for (int i = 0; i < tap->hop_size; i++) {
            hop[i] = tap->ring[tap->ring_head];
            tap->ring_head = (tap->ring_head + 1) % tap->ring_cap;
            tap->ring_count--;
        }
        pthread_mutex_unlock(&tap->lock);

        process_hop(tap, hop);   /* FFT runs outside the lock */
    }

    free(hop);
    return NULL;
}

vu_media_tap_t *vu_media_tap_create(vu_event_bus_t *bus,
                                    unsigned sample_rate, int fft_size,
                                    const vu_beep_config_t *beep_cfg,
                                    int call_id)
{
    if (!bus || !beep_cfg || sample_rate == 0) return NULL;
    if (fft_size <= 0) fft_size = 512;

    vu_media_tap_t *tap = calloc(1, sizeof(*tap));
    if (!tap) return NULL;

    tap->bus = bus;
    tap->sample_rate = sample_rate;
    tap->fft_size = fft_size;
    tap->hop_size = fft_size / 2;
    tap->call_id = call_id;

    vu_analyzer_config_t acfg = vu_analyzer_default_config();
    acfg.sample_rate = (int)sample_rate;
    acfg.fft_size = fft_size;
    tap->analyzer = vu_analyzer_create(&acfg);
    tap->detector = vu_beep_detector_create(beep_cfg, sample_rate);

    /* ~4 seconds of headroom so realtime media never overflows the ring. */
    tap->ring_cap = (size_t)sample_rate * 4;
    tap->ring = malloc(tap->ring_cap * sizeof(int16_t));
    tap->window = malloc((size_t)fft_size * sizeof(int16_t));

    if (!tap->analyzer || !tap->detector || !tap->ring || !tap->window) {
        if (tap->analyzer) vu_analyzer_destroy(tap->analyzer);
        if (tap->detector) vu_beep_detector_destroy(tap->detector);
        free(tap->ring);
        free(tap->window);
        free(tap);
        return NULL;
    }

    pthread_mutex_init(&tap->lock, NULL);
    pthread_cond_init(&tap->cond, NULL);
    tap->running = true;
    if (pthread_create(&tap->thread, NULL, analysis_main, tap) != 0) {
        tap->running = false;
        vu_analyzer_destroy(tap->analyzer);
        vu_beep_detector_destroy(tap->detector);
        free(tap->ring);
        free(tap->window);
        pthread_cond_destroy(&tap->cond);
        pthread_mutex_destroy(&tap->lock);
        free(tap);
        return NULL;
    }
    tap->thread_started = true;
    return tap;
}

void vu_media_tap_feed(vu_media_tap_t *tap, const int16_t *samples,
                       size_t count, uint64_t ts_ms)
{
    (void)ts_ms;
    if (!tap || !samples || count == 0) return;

    pthread_mutex_lock(&tap->lock);
    for (size_t i = 0; i < count; i++) {
        if (tap->ring_count == tap->ring_cap) {
            tap->dropped++;
            continue;
        }
        tap->ring[tap->ring_tail] = samples[i];
        tap->ring_tail = (tap->ring_tail + 1) % tap->ring_cap;
        tap->ring_count++;
    }
    pthread_cond_signal(&tap->cond);
    pthread_mutex_unlock(&tap->lock);
}

void vu_media_tap_destroy(vu_media_tap_t *tap)
{
    if (!tap) return;

    if (tap->thread_started) {
        pthread_mutex_lock(&tap->lock);
        tap->running = false;
        pthread_cond_signal(&tap->cond);
        pthread_mutex_unlock(&tap->lock);
        pthread_join(tap->thread, NULL);
    }

    /* Emit a beep still active when the stream ended. */
    if (tap->detector) {
        double t = (double)tap->frame_index * tap->hop_size / (double)tap->sample_rate;
        vu_beep_event_t ev;
        if (vu_beep_detector_flush(tap->detector, t, &ev)) {
            vu_event_t be;
            memset(&be, 0, sizeof(be));
            be.type = VU_EV_BEEP;
            be.call_id = tap->call_id;
            be.ts_ms = (uint64_t)(ev.end_time_sec * 1000.0);
            be.u.beep = ev;
            vu_event_bus_push(tap->bus, &be);
        }
    }

    if (tap->analyzer) vu_analyzer_destroy(tap->analyzer);
    if (tap->detector) vu_beep_detector_destroy(tap->detector);
    free(tap->ring);
    free(tap->window);
    if (tap->thread_started) {
        pthread_cond_destroy(&tap->cond);
        pthread_mutex_destroy(&tap->lock);
    }
    free(tap);
}

uint64_t vu_media_tap_dropped(const vu_media_tap_t *tap)
{
    return tap ? tap->dropped : 0;
}
