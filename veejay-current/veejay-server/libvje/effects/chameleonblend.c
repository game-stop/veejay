/* 
 * Linux VeeJay
 * EffecTV - Realtime Digital Video Effector
 * Copyright (C) 2001-2006 FUKUCHI Kentaro
 *
 * ChameleonTV - Vanishing into the wall!!
 * Copyright (C) 2003 FUKUCHI Kentaro
 *
 * Ported to veejay by Niels Elburg 
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License , or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307 , USA.
 */

#include "common.h"
#include <libsubsample/subsample.h>
#include "softblur.h"
#include "chameleonblend.h"
#include "motionmap.h"

#define CHAMELEON_BLEND_MAX_PLANES 64

typedef struct {
    int last_mode_;
    int N__;
    int n__;
    void *motionmap;
    int has_bg;
    int32_t *sum;
    uint8_t *timebuffer;
    int plane;
    int planes;
    int planes_depth;
    int plane_mask;
    uint8_t *bgimage[4];
} chameleonblend_t;

static inline int chameleonblend_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void chameleonblend_reset_history(chameleonblend_t *c, int len)
{
    if(!c)
        return;

    if(c->sum)
        veejay_memset(c->sum, 0, sizeof(int32_t) * len);

    if(c->timebuffer)
        veejay_memset(c->timebuffer, 0,
                      (size_t)len * (size_t)c->planes);

    c->plane = 0;
}

vj_effect *chameleonblend_init(int w, int h)
{
    vj_effect *ve = (vj_effect *) vj_calloc(sizeof(vj_effect));

    ve->num_params = 1;
    ve->defaults = (int *) vj_calloc(sizeof(int) * ve->num_params);
    ve->limits[0] = (int *) vj_calloc(sizeof(int) * ve->num_params);
    ve->limits[1] = (int *) vj_calloc(sizeof(int) * ve->num_params);

    ve->limits[0][0] = 0; ve->limits[1][0] = 1; ve->defaults[0] = 0;

    ve->description = "ChameleonMixTV (EffectTV)";
    ve->sub_format = 1;
    ve->static_bg = 1;
    ve->extra_frame = 1;
    ve->has_user = 0;
    ve->motion = 1;
    ve->param_description = vje_build_param_list(ve->num_params, "Appearing/Dissapearing");

    {
        const vj_beat_param_hint_t beat_hints[] = {
            VJ_BEAT_HINT_V2(VJ_BEAT_SELECTOR, VJ_BEAT_F_REJECT | VJ_BEAT_F_STRUCTURAL | VJ_BEAT_F_REBUILDS_STATE, VJ_BEAT_SRC_NONE, VJ_BEAT_OP_NONE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_LINEAR, VJ_BEAT_SOFT_UNSET, VJ_BEAT_SOFT_UNSET, 0, 0, 0, 0, 0, 0, 0, VJ_BEAT_COST_STRUCTURAL, -1000, 0, 0, VJ_BEAT_GROUP_NONE, 0)
        };
        ve->beat_hints = vje_build_beat_hint_list_v2(ve->num_params, beat_hints);
    }

    (void) w;
    (void) h;

    return ve;
}

int chameleonblend_prepare(void *ptr, VJFrame *frame)
{
    chameleonblend_t *c = (chameleonblend_t*) ptr;

    const int uv_len = frame->ssm ? frame->len : frame->uv_len;
    veejay_memcpy(c->bgimage[0], frame->data[0], frame->len);
    veejay_memcpy(c->bgimage[1], frame->data[1], uv_len);
    veejay_memcpy(c->bgimage[2], frame->data[2], uv_len);
    if(!frame->ssm)
        chroma_supersample(SSM_422_444, frame, c->bgimage);

    VJFrame tmp;
    veejay_memset(&tmp, 0, sizeof(VJFrame));
    tmp.data[0] = c->bgimage[0];
    tmp.width = frame->width;
    tmp.height = frame->height;
    tmp.len = frame->len;

    softblur_apply_internal(&tmp);

    c->has_bg = 1;
    chameleonblend_reset_history(c, frame->len);

    veejay_msg(2, "ChameleonTV: Snapped background frame");

    return 1;
}

void *chameleonblend_malloc(int w, int h)
{
    if(w <= 0 || h <= 0 || w > INT_MAX / 2 ||
       (size_t)w > (size_t)INT_MAX / (size_t)h)
        return NULL;

    chameleonblend_t *c = (chameleonblend_t*) vj_calloc(sizeof(chameleonblend_t));

    if(!c)
        return NULL;

    const int len = w * h;
    const int safe_zone = w * 2;
    const size_t plane_bytes = (size_t)len;
    const size_t safe_zone_bytes = (size_t)safe_zone;
    if(safe_zone_bytes > SIZE_MAX / 3u ||
       plane_bytes > (SIZE_MAX - (safe_zone_bytes * 3u)) / 7u) {
        free(c);
        return NULL;
    }
    const size_t fixed_bytes = plane_bytes * 7u +
                               safe_zone_bytes * 3u;
    const size_t bg_plane_bytes = plane_bytes + safe_zone_bytes;
    const int planes = vje_history_capacity("ChameleonMixTV",
                                             fixed_bytes,
                                             plane_bytes,
                                             2,
                                             CHAMELEON_BLEND_MAX_PLANES,
                                             1);
    if(planes == 0) {
        free(c);
        return NULL;
    }

    c->planes = planes;
    c->plane_mask = planes - 1;
    for(int value = planes; value > 1; value >>= 1)
        c->planes_depth++;

    c->bgimage[0] = (uint8_t*) vj_malloc(bg_plane_bytes * 3u);

    if(!c->bgimage[0]) {
        free(c);
        return NULL;
    }

    c->sum = (int32_t*) vj_calloc(len * sizeof(int32_t));

    if(!c->sum) {
        free(c->bgimage[0]);
        free(c);
        return NULL;
    }

    c->timebuffer = (uint8_t*) vj_calloc((size_t)len * (size_t)planes);

    if(!c->timebuffer) {
        free(c->bgimage[0]);
        free(c->sum);
        free(c);
        return NULL;
    }

    c->bgimage[1] = c->bgimage[0] + bg_plane_bytes;
    c->bgimage[2] = c->bgimage[1] + bg_plane_bytes;

    veejay_memset(c->bgimage[0], pixel_Y_lo_, bg_plane_bytes);

    for(int i = 1; i < 3; i++)
        veejay_memset(c->bgimage[i], 128, bg_plane_bytes);
    c->last_mode_ = -1;

    return c;
}

void chameleonblend_free(void *ptr)
{
    chameleonblend_t *c = (chameleonblend_t*) ptr;

    if(!c)
        return;

    if(c->bgimage[0])
        free(c->bgimage[0]);
    if(c->timebuffer)
        free(c->timebuffer);
    if(c->sum)
        free(c->sum);

    free(c);
}

static void drawChameleonBlend(chameleonblend_t *cb, VJFrame *src, VJFrame *dest, int appearing)
{
    const int video_area = src->len;

    uint8_t *restrict p_buf = cb->timebuffer +
                              ((size_t)cb->plane * (size_t)video_area);
    int32_t *restrict s_buf = cb->sum;

    uint8_t *restrict bgY = cb->bgimage[0];
    uint8_t *restrict bgU = cb->bgimage[1];
    uint8_t *restrict bgV = cb->bgimage[2];

    uint8_t *restrict srcY = src->data[0];
    uint8_t *restrict srcU = src->data[1];
    uint8_t *restrict srcV = src->data[2];

    uint8_t *restrict dstY = dest->data[0];
    uint8_t *restrict dstU = dest->data[1];
    uint8_t *restrict dstV = dest->data[2];

#pragma omp for schedule(static)
    for(int i = 0; i < video_area; i++)
    {
        const int y = srcY[i];
        const int current_sum = s_buf[i] - p_buf[i] + y;

        s_buf[i] = current_sum;
        p_buf[i] = (uint8_t)y;

        int diff = (y << cb->planes_depth) - current_sum;

        if(diff < 0)
            diff = -diff;

        const int alpha_calc = (diff << 3) >> cb->planes_depth;
        const int alpha = alpha_calc > 255 ? 255 : alpha_calc;

        if(appearing) {
            dstY[i] = (uint8_t)(y + ((((int)bgY[i] - y) * alpha) >> 8));
            dstU[i] = (uint8_t)((int)srcU[i] + ((((int)bgU[i] - (int)srcU[i]) * alpha) >> 8));
            dstV[i] = (uint8_t)((int)srcV[i] + ((((int)bgV[i] - (int)srcV[i]) * alpha) >> 8));
        }
        else {
            dstY[i] = (uint8_t)((int)bgY[i] + (((y - (int)bgY[i]) * alpha) >> 8));
            dstU[i] = (uint8_t)((int)bgU[i] + ((((int)srcU[i] - (int)bgU[i]) * alpha) >> 8));
            dstV[i] = (uint8_t)((int)bgV[i] + ((((int)srcV[i] - (int)bgV[i]) * alpha) >> 8));
        }
    }

#pragma omp single
    cb->plane = (cb->plane + 1) & cb->plane_mask;
}


void chameleonblend_apply(void *ptr, VJFrame *frame, VJFrame *source, int *args)
{
    chameleonblend_t *c = (chameleonblend_t*) ptr;

    const int mode = args[0];

#pragma omp single
    {
        if(!c->has_bg)
            chameleonblend_prepare(c, frame);

        if(c->last_mode_ != mode) {
            chameleonblend_reset_history(c, source->len);
            c->last_mode_ = mode;
        }
    }

    uint32_t activity = 0;
    int auto_switch = 0;
    int tmp1 = 0;
    int tmp2 = 0;

    if(c->motionmap && motionmap_active(c->motionmap))
    {
#pragma omp single
        motionmap_scale_to(c->motionmap, 32, 32, 1, 1, &tmp1, &tmp2, &(c->n__), &(c->N__));
        auto_switch = 1;
        activity = motionmap_activity(c->motionmap);
    }
    else
    {
#pragma omp single
        {
            c->N__ = 0;
            c->n__ = 0;
        }
    }

    if(c->n__ == c->N__ || c->n__ == 0)
        auto_switch = 0;

    if(auto_switch)
    {
        if(activity <= 40)
            drawChameleonBlend(c, source, frame, 0);
        else
            drawChameleonBlend(c, source, frame, 1);
    }
    else
    {
        if(mode == 0)
            drawChameleonBlend(c, source, frame, 0);
        else
            drawChameleonBlend(c, source, frame, 1);
    }
}

int chameleonblend_request_fx(void)
{
    return VJ_IMAGE_EFFECT_MOTIONMAP_ID;
}

void chameleonblend_set_motionmap(void *ptr, void *priv)
{
    chameleonblend_t *c = (chameleonblend_t*) ptr;

    if(c)
        c->motionmap = priv;
}
