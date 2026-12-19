/*
 * voip-utility - SIP VoIP Testing Utility
 * In-band DTMF detector (Goertzel). PJSIP-free.
 */

#ifndef VU_DTMF_DETECTOR_H
#define VU_DTMF_DETECTOR_H

#include <stddef.h>
#include <stdint.h>

typedef struct vu_dtmf_detector vu_dtmf_detector_t;

/* Called when a digit ends, with how long it lasted. */
typedef void (*vu_dtmf_detect_cb)(char digit, int duration_ms, void *user);

/*
 * Create a detector for mono 16-bit PCM at sample_rate (8000..48000).
 * min_level_db is the quietest tone (per frequency, dBFS) that counts;
 * 0 selects the default (-36 dBFS).
 */
vu_dtmf_detector_t *vu_dtmf_detector_create(unsigned sample_rate,
                                            double min_level_db,
                                            vu_dtmf_detect_cb cb, void *user);

/* Feed any number of samples. The callback runs on the caller's thread. */
void vu_dtmf_detector_feed(vu_dtmf_detector_t *det, const int16_t *samples,
                           size_t count);

/* End a digit still in progress (e.g. at call end). */
void vu_dtmf_detector_flush(vu_dtmf_detector_t *det);

void vu_dtmf_detector_destroy(vu_dtmf_detector_t *det);

#endif /* VU_DTMF_DETECTOR_H */
