/*
 * voip-utility - SIP VoIP Testing Utility
 * Custom PJMEDIA audio port that forwards captured PCM to a media tap.
 *
 * This is the thin PJSIP glue for live analysis: a receive-only pjmedia_port
 * whose put_frame() hands each captured frame to a vu_media_tap_t (which does
 * the FFT/beep work off-thread). All analysis logic lives in media_tap.c.
 */

#ifndef VU_AUDIO_PORT_H
#define VU_AUDIO_PORT_H

#include "core/media_tap.h"
#include "util/error.h"
#include <pjmedia.h>

typedef struct vu_audio_port vu_audio_port_t;

/*
 * Create a receive-only pjmedia port at sample_rate that feeds captured audio
 * to `tap`. Allocated from `pool`; freed with the pool. Returns NULL on failure.
 */
vu_audio_port_t *vu_audio_port_create(pj_pool_t *pool, uint32_t sample_rate,
                                      vu_media_tap_t *tap);

void vu_audio_port_destroy(vu_audio_port_t *port);

/* Underlying pjmedia port for connecting to the conference bridge. */
pjmedia_port *vu_audio_port_get_pjmedia_port(vu_audio_port_t *port);

#endif /* VU_AUDIO_PORT_H */
