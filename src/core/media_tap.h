/*
 * voip-utility - SIP VoIP Testing Utility
 * Live media analysis tap. PCM fed from a call is FFT/beep-analyzed on a
 * dedicated thread, emitting MEDIA_LEVEL/BEEP events. feed() never blocks on
 * the FFT. PJSIP-free (the pjmedia_port glue lives in audio_port.c).
 */

#ifndef VU_MEDIA_TAP_H
#define VU_MEDIA_TAP_H

#include "config/config.h"        /* vu_beep_config_t */
#include "core/event_bus.h"
#include <stddef.h>
#include <stdint.h>

typedef struct vu_media_tap vu_media_tap_t;

/*
 * Create a tap that pushes events to `bus`. sample_rate is the PCM rate of the
 * frames that will be fed. fft_size <= 0 selects the default (512). beep_cfg
 * configures beep detection. call_id is stamped on emitted events. Spawns the
 * analysis thread. Returns NULL on failure.
 */
vu_media_tap_t *vu_media_tap_create(vu_event_bus_t *bus,
                                    unsigned sample_rate, int fft_size,
                                    const vu_beep_config_t *beep_cfg,
                                    int call_id);

/*
 * Feed mono 16-bit PCM captured at the tap's sample rate. Thread-safe and
 * non-blocking; if the analysis thread falls behind, excess samples are
 * dropped (counted by vu_media_tap_dropped). ts_ms is currently advisory —
 * event timing uses the tap's own frame clock for cadence consistency with
 * the offline analyzer.
 */
void vu_media_tap_feed(vu_media_tap_t *tap, const int16_t *samples,
                       size_t count, uint64_t ts_ms);

/*
 * Stop the analysis thread (draining queued full frames first), emit any beep
 * still in progress, and free all resources.
 */
void vu_media_tap_destroy(vu_media_tap_t *tap);

/* Number of PCM samples dropped because the ring was full (diagnostics). */
uint64_t vu_media_tap_dropped(const vu_media_tap_t *tap);

#endif /* VU_MEDIA_TAP_H */
