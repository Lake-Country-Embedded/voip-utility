/*
 * voip-utility - SIP VoIP Testing Utility
 * Custom PJMEDIA audio port -> media tap glue.
 */

#include "audio/audio_port.h"
#include "util/log.h"
#include <string.h>

struct vu_audio_port {
    pjmedia_port base;
    pj_pool_t *pool;
    vu_media_tap_t *tap;
    uint32_t sample_rate;
};

static pj_status_t audio_port_put_frame(pjmedia_port *this_port, pjmedia_frame *frame);
static pj_status_t audio_port_get_frame(pjmedia_port *this_port, pjmedia_frame *frame);
static pj_status_t audio_port_on_destroy(pjmedia_port *this_port);

vu_audio_port_t *vu_audio_port_create(pj_pool_t *pool, uint32_t sample_rate,
                                      vu_media_tap_t *tap)
{
    if (!pool) return NULL;

    vu_audio_port_t *port = pj_pool_zalloc(pool, sizeof(vu_audio_port_t));
    if (!port) return NULL;

    port->pool = pool;
    port->tap = tap;
    port->sample_rate = sample_rate;

    pj_str_t name = pj_str("vu_audio_port");
    pj_status_t status = pjmedia_port_info_init(&port->base.info, &name,
                                                 0x56555450,  /* 'VUTP' signature */
                                                 sample_rate,
                                                 1,   /* mono */
                                                 16,  /* bits */
                                                 sample_rate * 20 / 1000); /* 20ms */
    if (status != PJ_SUCCESS) {
        return NULL;
    }

    port->base.put_frame = audio_port_put_frame;
    port->base.get_frame = audio_port_get_frame;
    port->base.on_destroy = audio_port_on_destroy;

    VU_LOG_DEBUG("Created audio tap port: sample_rate=%u", sample_rate);
    return port;
}

void vu_audio_port_destroy(vu_audio_port_t *port)
{
    (void)port;   /* port memory belongs to the pool */
}

pjmedia_port *vu_audio_port_get_pjmedia_port(vu_audio_port_t *port)
{
    return port ? &port->base : NULL;
}

/* Remote audio arrives here on the conference-bridge clock thread. Hand it to
 * the tap, which copies and returns immediately (no FFT on this thread). */
static pj_status_t audio_port_put_frame(pjmedia_port *this_port, pjmedia_frame *frame)
{
    vu_audio_port_t *port = (vu_audio_port_t *)this_port;

    if (frame->type != PJMEDIA_FRAME_TYPE_AUDIO || !frame->buf) {
        return PJ_SUCCESS;
    }

    if (port->tap) {
        vu_media_tap_feed(port->tap, (const int16_t *)frame->buf,
                          frame->size / sizeof(int16_t), 0);
    }
    return PJ_SUCCESS;
}

/* Receive-only: emit no audio back into the bridge. */
static pj_status_t audio_port_get_frame(pjmedia_port *this_port, pjmedia_frame *frame)
{
    (void)this_port;
    frame->type = PJMEDIA_FRAME_TYPE_NONE;
    return PJ_SUCCESS;
}

static pj_status_t audio_port_on_destroy(pjmedia_port *this_port)
{
    (void)this_port;
    return PJ_SUCCESS;
}
