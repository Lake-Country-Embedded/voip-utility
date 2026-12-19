/*
 * voip-utility - SIP VoIP Testing Utility
 * In-band DTMF generator and detector wiring.
 */

#include "core/dtmf_media.h"
#include "core/dtmf_types.h"
#include "core/sip_ua.h"
#include "audio/dtmf_detector.h"
#include "util/log.h"
#include <stdlib.h>
#include <string.h>

typedef struct dtmf_media dtmf_media_t;

typedef struct {
    pjmedia_port base;          /* must be first */
    dtmf_media_t *owner;
} det_port_t;

struct dtmf_media {
    pj_pool_t *pool;
    int call_id;
    unsigned clock_rate;
    unsigned samples_per_frame;

    pjmedia_port *tonegen;
    pjsua_conf_port_id tg_slot;
    pjsua_conf_port_id tg_dst;  /* call slot the generator feeds */

    det_port_t det_port;
    vu_dtmf_detector_t *det;
    pjsua_conf_port_id det_slot;
    pjsua_conf_port_id det_src; /* call slot the detector listens to */
};

static void on_detected(char digit, int duration_ms, void *user)
{
    dtmf_media_t *m = user;
    VU_LOG_INFO("In-band DTMF '%c' (%d ms) on call %d", digit, duration_ms, m->call_id);
    vu_ua_dispatch_dtmf(m->call_id, digit, duration_ms, VU_DTMF_INBAND);
}

static pj_status_t det_put_frame(pjmedia_port *port, pjmedia_frame *frame)
{
    det_port_t *p = (det_port_t *)port;
    if (frame->type == PJMEDIA_FRAME_TYPE_AUDIO && frame->buf && p->owner->det) {
        vu_dtmf_detector_feed(p->owner->det, (const int16_t *)frame->buf,
                              frame->size / sizeof(int16_t));
    }
    return PJ_SUCCESS;
}

static pj_status_t det_get_frame(pjmedia_port *port, pjmedia_frame *frame)
{
    (void)port;
    frame->type = PJMEDIA_FRAME_TYPE_NONE;
    return PJ_SUCCESS;
}

static pj_status_t det_on_destroy(pjmedia_port *port)
{
    (void)port;
    return PJ_SUCCESS;
}

static pjsua_conf_port_id call_slot(const vu_call_t *call)
{
    pjsua_call_info ci;
    if (call->pjsua_id == PJSUA_INVALID_ID ||
        pjsua_call_get_info(call->pjsua_id, &ci) != PJ_SUCCESS) {
        return PJSUA_INVALID_ID;
    }
    return ci.conf_slot;
}

static dtmf_media_t *get_media(vu_call_t *call)
{
    if (call->dtmf_media) return call->dtmf_media;

    pjsua_conf_port_info bridge;
    if (pjsua_conf_get_port_info(0, &bridge) != PJ_SUCCESS) return NULL;

    pj_pool_t *pool = pjsua_pool_create("vu_dtmf", 1024, 1024);
    if (!pool) return NULL;
    dtmf_media_t *m = calloc(1, sizeof(*m));
    if (!m) {
        pj_pool_release(pool);
        return NULL;
    }
    m->pool = pool;
    m->call_id = call->pjsua_id;
    m->clock_rate = bridge.clock_rate;
    m->samples_per_frame = bridge.samples_per_frame / bridge.channel_count;
    m->tg_slot = m->tg_dst = PJSUA_INVALID_ID;
    m->det_slot = m->det_src = PJSUA_INVALID_ID;
    call->dtmf_media = m;
    return m;
}

static void move_link(pjsua_conf_port_id from, pjsua_conf_port_id to,
                      pjsua_conf_port_id *linked, bool src_varies)
{
    /* src_varies: the call slot is the source (detector), else the sink. */
    pjsua_conf_port_id old = *linked;
    if (old != PJSUA_INVALID_ID) {
        if (src_varies) pjsua_conf_disconnect(old, to);
        else pjsua_conf_disconnect(from, old);
    }
    if (pjsua_conf_connect(from, to) == PJ_SUCCESS) {
        *linked = src_varies ? from : to;
    } else {
        *linked = PJSUA_INVALID_ID;
    }
}

vu_error_t vu_dtmf_media_play(vu_call_t *call, const char *digits,
                              int on_ms, int off_ms)
{
    if (!call || !digits) {
        VU_SET_ERROR(VU_ERR_INVALID_ARG, "Invalid arguments");
        return VU_ERR_INVALID_ARG;
    }
    pjsua_conf_port_id slot = call_slot(call);
    if (slot == PJSUA_INVALID_ID) {
        VU_SET_ERROR(VU_ERR_CALL_NOT_ACTIVE, "Call has no active media");
        return VU_ERR_CALL_NOT_ACTIVE;
    }
    dtmf_media_t *m = get_media(call);
    if (!m) {
        VU_SET_ERROR(VU_ERR_NO_MEMORY, "Failed to set up DTMF media");
        return VU_ERR_NO_MEMORY;
    }
    if (!m->tonegen) {
        pj_status_t st = pjmedia_tonegen_create(m->pool, m->clock_rate, 1,
                                                m->samples_per_frame, 16, 0,
                                                &m->tonegen);
        if (st == PJ_SUCCESS) {
            st = pjsua_conf_add_port(m->pool, m->tonegen, &m->tg_slot);
        }
        if (st != PJ_SUCCESS) {
            VU_SET_PJSIP_ERROR(VU_ERR_MEDIA_CONNECT, st, "Failed to create tone generator");
            return VU_ERR_MEDIA_CONNECT;
        }
    }
    if (m->tg_dst != slot) {
        move_link(m->tg_slot, slot, &m->tg_dst, false);
        if (m->tg_dst == PJSUA_INVALID_ID) {
            VU_SET_ERROR(VU_ERR_MEDIA_CONNECT, "Failed to connect tone generator");
            return VU_ERR_MEDIA_CONNECT;
        }
    }

    pjmedia_tone_digit tones[PJMEDIA_TONEGEN_MAX_DIGITS];
    size_t len = strlen(digits);
    for (size_t off = 0; off < len; off += PJMEDIA_TONEGEN_MAX_DIGITS) {
        unsigned n = 0;
        for (size_t i = off; i < len && n < PJMEDIA_TONEGEN_MAX_DIGITS; i++, n++) {
            memset(&tones[n], 0, sizeof(tones[n]));
            tones[n].digit = digits[i];
            tones[n].on_msec = (short)on_ms;
            tones[n].off_msec = (short)off_ms;
        }
        pj_status_t st = pjmedia_tonegen_play_digits(m->tonegen, n, tones, 0);
        if (st != PJ_SUCCESS) {
            VU_SET_PJSIP_ERROR(VU_ERR_CALL_FAILED, st, "Failed to queue in-band digits");
            return VU_ERR_CALL_FAILED;
        }
    }
    return VU_OK;
}

vu_error_t vu_dtmf_media_start_detect(vu_call_t *call)
{
    if (!call) return VU_ERR_INVALID_ARG;
    pjsua_conf_port_id slot = call_slot(call);
    if (slot == PJSUA_INVALID_ID) return VU_ERR_CALL_NOT_ACTIVE;
    dtmf_media_t *m = get_media(call);
    if (!m) return VU_ERR_NO_MEMORY;

    if (!m->det) {
        m->det = vu_dtmf_detector_create(m->clock_rate, 0, on_detected, m);
        if (!m->det) return VU_ERR_NO_MEMORY;
        pj_str_t name = pj_str("vu_dtmf_det");
        pjmedia_port_info_init(&m->det_port.base.info, &name, 0x56554454 /* VUDT */,
                               m->clock_rate, 1, 16, m->samples_per_frame);
        m->det_port.base.put_frame = det_put_frame;
        m->det_port.base.get_frame = det_get_frame;
        m->det_port.base.on_destroy = det_on_destroy;
        m->det_port.owner = m;
        pj_status_t st = pjsua_conf_add_port(m->pool, &m->det_port.base, &m->det_slot);
        if (st != PJ_SUCCESS) {
            vu_dtmf_detector_destroy(m->det);
            m->det = NULL;
            VU_SET_PJSIP_ERROR(VU_ERR_MEDIA_CONNECT, st, "Failed to add DTMF detector");
            return VU_ERR_MEDIA_CONNECT;
        }
    }
    if (m->det_src != slot) {
        move_link(slot, m->det_slot, &m->det_src, true);
        if (m->det_src == PJSUA_INVALID_ID) return VU_ERR_MEDIA_CONNECT;
        VU_LOG_INFO("In-band DTMF detection on call %d", call->pjsua_id);
    }
    return VU_OK;
}

void vu_dtmf_media_detach(vu_call_t *call)
{
    if (!call || !call->dtmf_media) return;
    dtmf_media_t *m = call->dtmf_media;
    call->dtmf_media = NULL;

    if (m->det_slot != PJSUA_INVALID_ID) {
        pjsua_conf_remove_port(m->det_slot);
    }
    if (m->tg_slot != PJSUA_INVALID_ID) {
        pjsua_conf_remove_port(m->tg_slot);
    }
    if (m->det) {
        vu_dtmf_detector_t *det = m->det;
        m->det = NULL;
        vu_dtmf_detector_flush(det);
        vu_dtmf_detector_destroy(det);
    }
    if (m->tonegen) {
        pjmedia_port_destroy(m->tonegen);
    }
    pj_pool_release(m->pool);
    free(m);
}
