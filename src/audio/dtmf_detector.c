/*
 * voip-utility - SIP VoIP Testing Utility
 * In-band DTMF detector.
 *
 * Goertzel power at the eight DTMF frequencies over a 25.6 ms window, taken
 * every 12.8 ms. A window holds a digit when one row and one column tone are
 * loud enough, within 8 dB of each other, clear of the other tones in their
 * group, and carry most of the window's energy (speech does not). A digit
 * starts after two windows agree and ends after two that do not. Once a digit
 * is seen, a window whose strongest pair is the same digit keeps it going even
 * if it fails the twist or clearance checks: tones regenerated through a
 * wideband codec overshoot and clip for tens of ms at onset. A window holding
 * a different digit ends the current one at once (digits sent back to back).
 */

#include "audio/dtmf_detector.h"
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define WINDOW_MS_X10  256      /* 25.6 ms: 205 samples at 8 kHz */
#define DEFAULT_MIN_DB (-36.0)
#define MAX_TWIST_DB   8.0
#define GROUP_CLEAR_DB 6.0
#define MIN_TONE_SHARE 0.6
#define HITS_TO_START  2
#define MISSES_TO_END  2

static const double ROWS[4] = { 697.0, 770.0, 852.0, 941.0 };
static const double COLS[4] = { 1209.0, 1336.0, 1477.0, 1633.0 };
static const char KEYS[4][4] = {
    { '1', '2', '3', 'A' },
    { '4', '5', '6', 'B' },
    { '7', '8', '9', 'C' },
    { '*', '0', '#', 'D' },
};

struct vu_dtmf_detector {
    unsigned rate;
    size_t window;              /* samples per window */
    size_t hop;                 /* samples between windows */
    double coeff_row[4];
    double coeff_col[4];
    double min_amp;             /* per-tone peak amplitude floor */
    float *buf;                 /* last `window` samples */
    size_t fill;
    vu_dtmf_detect_cb cb;
    void *user;

    char pending;               /* candidate not yet confirmed */
    int pending_hits;
    int pending_windows;        /* windows since the candidate appeared */
    char active;                /* confirmed digit, 0 when idle */
    int active_windows;
    int misses;
};

static double goertzel_amp(const float *x, size_t n, double coeff)
{
    double s1 = 0.0, s2 = 0.0;
    for (size_t i = 0; i < n; i++) {
        double s = x[i] + coeff * s1 - s2;
        s2 = s1;
        s1 = s;
    }
    double power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
    if (power < 0.0) power = 0.0;
    return 2.0 * sqrt(power) / (double)n;   /* sine peak amplitude */
}

static int best_of(const double amp[4], double *best, double *second)
{
    int idx = 0;
    for (int i = 1; i < 4; i++) {
        if (amp[i] > amp[idx]) idx = i;
    }
    *best = amp[idx];
    *second = 0.0;
    for (int i = 0; i < 4; i++) {
        if (i != idx && amp[i] > *second) *second = amp[i];
    }
    return idx;
}

static double db(double ratio)
{
    return 20.0 * log10(ratio > 1e-12 ? ratio : 1e-12);
}

/* The digit this window holds, or 0. `*loose` gets the strongest row/column
 * pair when both are above the level floor, whatever the other checks say. */
static char classify(vu_dtmf_detector_t *d, char *loose)
{
    *loose = 0;
    double ra[4], ca[4], energy = 0.0;
    for (size_t i = 0; i < d->window; i++) {
        energy += (double)d->buf[i] * d->buf[i];
    }
    if (energy <= 0.0) return 0;
    for (int i = 0; i < 4; i++) {
        ra[i] = goertzel_amp(d->buf, d->window, d->coeff_row[i]);
        ca[i] = goertzel_amp(d->buf, d->window, d->coeff_col[i]);
    }
    double rbest, rsec, cbest, csec;
    int r = best_of(ra, &rbest, &rsec);
    int c = best_of(ca, &cbest, &csec);

    if (rbest < d->min_amp || cbest < d->min_amp) return 0;
    *loose = KEYS[r][c];
    if (fabs(db(rbest / cbest)) > MAX_TWIST_DB) return 0;
    if (db(rbest / (rsec > 0 ? rsec : 1e-12)) < GROUP_CLEAR_DB) return 0;
    if (db(cbest / (csec > 0 ? csec : 1e-12)) < GROUP_CLEAR_DB) return 0;

    double tone_energy = (rbest * rbest + cbest * cbest) / 2.0 * (double)d->window;
    if (tone_energy / energy < MIN_TONE_SHARE) return 0;
    return KEYS[r][c];
}

static int window_ms(const vu_dtmf_detector_t *d, int windows)
{
    /* Windows overlap: n windows span (n-1) hops plus one window. */
    size_t samples = (size_t)(windows - 1) * d->hop + d->window;
    return (int)(samples * 1000 / d->rate);
}

static void end_digit(vu_dtmf_detector_t *d)
{
    if (d->active && d->cb) {
        d->cb(d->active, window_ms(d, d->active_windows), d->user);
    }
    d->active = 0;
    d->active_windows = 0;
    d->misses = 0;
}

static void step(vu_dtmf_detector_t *d, char got, char loose)
{
    if (d->active) {
        if (got == d->active || (!got && loose == d->active)) {
            d->active_windows++;
            d->misses = 0;
            return;
        }
        if (!got && ++d->misses < MISSES_TO_END) return;
        end_digit(d);
    }
    if (!got && d->pending && loose == d->pending) {
        d->pending_windows++;   /* still sounding; wait for a clean window */
        return;
    }
    if (got && got == d->pending) {
        d->pending_windows++;
        if (++d->pending_hits >= HITS_TO_START) {
            d->active = got;
            d->active_windows = d->pending_windows;
            d->pending = 0;
            d->pending_hits = 0;
            d->pending_windows = 0;
        }
    } else {
        d->pending = got;
        d->pending_hits = got ? 1 : 0;
        d->pending_windows = d->pending_hits;
    }
}

vu_dtmf_detector_t *vu_dtmf_detector_create(unsigned sample_rate,
                                            double min_level_db,
                                            vu_dtmf_detect_cb cb, void *user)
{
    if (sample_rate < 8000 || sample_rate > 48000) return NULL;
    vu_dtmf_detector_t *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->rate = sample_rate;
    d->window = (size_t)sample_rate * WINDOW_MS_X10 / 10000;
    d->hop = d->window / 2;
    d->buf = calloc(d->window, sizeof(float));
    if (!d->buf) {
        free(d);
        return NULL;
    }
    for (int i = 0; i < 4; i++) {
        d->coeff_row[i] = 2.0 * cos(2.0 * M_PI * ROWS[i] / sample_rate);
        d->coeff_col[i] = 2.0 * cos(2.0 * M_PI * COLS[i] / sample_rate);
    }
    double floor_db = min_level_db < 0.0 ? min_level_db : DEFAULT_MIN_DB;
    d->min_amp = 32768.0 * pow(10.0, floor_db / 20.0);
    d->cb = cb;
    d->user = user;
    return d;
}

void vu_dtmf_detector_feed(vu_dtmf_detector_t *d, const int16_t *samples,
                           size_t count)
{
    if (!d || !samples) return;
    for (size_t i = 0; i < count; i++) {
        d->buf[d->fill++] = (float)samples[i];
        if (d->fill == d->window) {
            char loose;
            char got = classify(d, &loose);
            step(d, got, loose);
            memmove(d->buf, d->buf + d->hop,
                    (d->window - d->hop) * sizeof(float));
            d->fill = d->window - d->hop;
        }
    }
}

void vu_dtmf_detector_flush(vu_dtmf_detector_t *d)
{
    if (!d) return;
    end_digit(d);
    d->pending = 0;
    d->pending_hits = 0;
    d->pending_windows = 0;
}

void vu_dtmf_detector_destroy(vu_dtmf_detector_t *d)
{
    if (!d) return;
    free(d->buf);
    free(d);
}
