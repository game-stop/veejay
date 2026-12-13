/*
 * Copyright (C) 2026 Niels Elburg <nwelburg@gmail.com>
 *
 * This program is free software you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
 *
 */
#ifdef HAVE_CONFIG_H
#include <config.h>
#endif
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <libvje/omp-compat.h>
#include <libveejay/vj-slowmotion.h>

#if defined(HAVE_ASM_SSE2) && defined(__SSE2__)
#include <emmintrin.h>
#define SMO_SSE2 1
#endif

/* motion search, in pixels of the downscaled luma plane */
#define SMO_B            8      /* block size */
#define SMO_RANGE        48     /* largest vector component */
#define SMO_PAD          32     /* plane border, > SMO_RANGE / 2 + 1 */
#define SMO_TARGET_AREA  130000 /* downscaled plane area (480x270) */
#define SMO_MAX_SCALE    16
#define SMO_MAX_BX       256    /* blocks per row */
#define SMO_SPAN         16     /* luma pixels sharing one vector */

/* search cost: SAD + lambda * distance to a reference vector */
#define SMO_LAMBDA1      8
#define SMO_LAMBDA2      16

/* confidence ramps: mean abs difference per pixel of the best match, and
   the distance to the closest neighbour vector, an outlier test (downscaled
   pixels) */
#define SMO_MAD_GOOD     5.0f
#define SMO_MAD_BAD      18.0f
#define SMO_DV_GOOD      1.5f
#define SMO_DV_BAD       5.0f
/* vectors of failed blocks still count a little where all fail */
#define SMO_WEIGHT_FLOOR 0.02f

/* a pair is a cut when most blocks fail or the brightness jumps */
#define SMO_CUT_BAD_FRACTION 0.6f
#define SMO_CUT_LUMA_JUMP    20.0f

struct vj_slowmo {
    int w, h, shift_h, shift_v, uw, uh;
    int d;
    int sw, sh;
    int nbx, nby, nb;
    int ps, pr;

    uint8_t *plane_mem;
    uint8_t *s0, *s1;           /* origin of the downscaled planes */

    int16_t *c1x, *c1y;         /* first pass */
    float *vx, *vy;             /* final field */
    int32_t *sad;
    float *conf;
    float *hx, *hy;             /* previous pair */
    float *tx, *ty, *tc;        /* field moved to the phase */
    int64_t *rowsum0, *rowsum1;

    /* per output span: block column and fraction of its centre and of
       its right edge, for luma [0] and chroma [1] */
    int nspan[2];
    int span[2];                /* span length in plane pixels */
    int16_t *span_b[2], *edge_b[2];
    float *span_f[2], *edge_f[2];
    int16_t edge0_b[2];
    float edge0_f[2];

    int configured;
    int estimated;
    int has_history;
    int cut;
    float mean_conf;
    float mean_motion;
};

static void *smo_alloc(size_t n)
{
    return calloc(1, n ? n : 1);
}

static void smo_release(vj_slowmo_t *s)
{
    free(s->plane_mem);
    free(s->c1x); free(s->c1y);
    free(s->vx); free(s->vy);
    free(s->sad); free(s->conf);
    free(s->hx); free(s->hy);
    free(s->tx); free(s->ty); free(s->tc);
    free(s->rowsum0); free(s->rowsum1);
    for(int i = 0; i < 2; i++) {
        free(s->span_b[i]); free(s->edge_b[i]);
        free(s->span_f[i]); free(s->edge_f[i]);
    }
    int w = s->w, h = s->h, sh = s->shift_h, sv = s->shift_v;
    memset(s, 0, sizeof(*s));
    s->w = w; s->h = h; s->shift_h = sh; s->shift_v = sv;
}

vj_slowmo_t *vj_slowmo_new(void)
{
    return (vj_slowmo_t*) calloc(1, sizeof(vj_slowmo_t));
}

void vj_slowmo_free(vj_slowmo_t *s)
{
    if(!s)
        return;
    smo_release(s);
    free(s);
}

static inline float smo_clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* block coordinate of a continuous luma position */
static void smo_block_coord(float luma_pos, int d, int nb, int16_t *b, float *f)
{
    float g = luma_pos / (float)(d * SMO_B) - 0.5f;
    g = smo_clampf(g, 0.0f, (float)(nb - 1));
    int i = (int) g;
    if(i > nb - 2)
        i = nb > 1 ? nb - 2 : 0;
    *b = (int16_t) i;
    *f = nb > 1 ? g - (float) i : 0.0f;
}

static int smo_spans(vj_slowmo_t *s, int k, int pw, int shift)
{
    const int span = SMO_SPAN >> shift;
    const int n = (pw + span - 1) / span;
    const float unit = (float)(1 << shift);

    s->span[k] = span;
    s->nspan[k] = n;
    s->span_b[k] = (int16_t*) smo_alloc(sizeof(int16_t) * n);
    s->edge_b[k] = (int16_t*) smo_alloc(sizeof(int16_t) * n);
    s->span_f[k] = (float*) smo_alloc(sizeof(float) * n);
    s->edge_f[k] = (float*) smo_alloc(sizeof(float) * n);
    if(!s->span_b[k] || !s->edge_b[k] || !s->span_f[k] || !s->edge_f[k])
        return 0;

    for(int i = 0; i < n; i++) {
        const int x0 = i * span;
        const int len = (x0 + span <= pw) ? span : pw - x0;
        smo_block_coord(((float)x0 + 0.5f * (float)len) * unit, s->d, s->nbx,
                        &s->span_b[k][i], &s->span_f[k][i]);
        smo_block_coord((float)(x0 + len) * unit, s->d, s->nbx,
                        &s->edge_b[k][i], &s->edge_f[k][i]);
    }
    smo_block_coord(0.0f, s->d, s->nbx, &s->edge0_b[k], &s->edge0_f[k]);
    return 1;
}

int vj_slowmo_configure(vj_slowmo_t *s, int width, int height,
                        int shift_h, int shift_v)
{
    if(!s || width < 16 || height < 16 || shift_h < 0 || shift_h > 1 ||
       shift_v < 0 || shift_v > 1)
        return 0;

    if(s->configured && s->w == width && s->h == height &&
       s->shift_h == shift_h && s->shift_v == shift_v)
        return 1;

    smo_release(s);

    s->w = width;
    s->h = height;
    s->shift_h = shift_h;
    s->shift_v = shift_v;
    s->uw = width >> shift_h;
    s->uh = height >> shift_v;

    int d = (int) ceil(sqrt((double) width * (double) height / (double) SMO_TARGET_AREA));
    if(d < 1)
        d = 1;
    while(d < SMO_MAX_SCALE && (width / d + SMO_B - 1) / SMO_B > SMO_MAX_BX)
        d++;
    if(d > SMO_MAX_SCALE)
        d = SMO_MAX_SCALE;

    s->d = d;
    s->sw = width / d;
    s->sh = height / d;
    if(s->sw < SMO_B || s->sh < SMO_B)
        return 0;

    s->nbx = (s->sw + SMO_B - 1) / SMO_B;
    s->nby = (s->sh + SMO_B - 1) / SMO_B;
    if(s->nbx > SMO_MAX_BX)
        return 0;
    s->nb = s->nbx * s->nby;

    s->ps = ((s->nbx * SMO_B + 2 * SMO_PAD) + 15) & ~15;
    s->pr = s->nby * SMO_B + 2 * SMO_PAD;

    const size_t plane = (size_t) s->ps * (size_t) s->pr;
    s->plane_mem = (uint8_t*) smo_alloc(plane * 2);
    const size_t nb = (size_t) s->nb;
    s->c1x = (int16_t*) smo_alloc(sizeof(int16_t) * nb);
    s->c1y = (int16_t*) smo_alloc(sizeof(int16_t) * nb);
    s->vx = (float*) smo_alloc(sizeof(float) * nb);
    s->vy = (float*) smo_alloc(sizeof(float) * nb);
    s->sad = (int32_t*) smo_alloc(sizeof(int32_t) * nb);
    s->conf = (float*) smo_alloc(sizeof(float) * nb);
    s->hx = (float*) smo_alloc(sizeof(float) * nb);
    s->hy = (float*) smo_alloc(sizeof(float) * nb);
    s->tx = (float*) smo_alloc(sizeof(float) * nb);
    s->ty = (float*) smo_alloc(sizeof(float) * nb);
    s->tc = (float*) smo_alloc(sizeof(float) * nb);
    s->rowsum0 = (int64_t*) smo_alloc(sizeof(int64_t) * (size_t) s->sh);
    s->rowsum1 = (int64_t*) smo_alloc(sizeof(int64_t) * (size_t) s->sh);

    if(!s->plane_mem || !s->c1x || !s->c1y || !s->vx || !s->vy || !s->sad ||
       !s->conf || !s->hx || !s->hy || !s->tx || !s->ty || !s->tc ||
       !s->rowsum0 || !s->rowsum1 ||
       !smo_spans(s, 0, s->w, 0) || !smo_spans(s, 1, s->uw, shift_h)) {
        smo_release(s);
        return 0;
    }

    s->s0 = s->plane_mem + (size_t) SMO_PAD * s->ps + SMO_PAD;
    s->s1 = s->plane_mem + plane + (size_t) SMO_PAD * s->ps + SMO_PAD;
    s->configured = 1;
    return 1;
}

void vj_slowmo_new_pair(vj_slowmo_t *s)
{
    if(s)
        s->estimated = 0;
}

void vj_slowmo_reset(vj_slowmo_t *s)
{
    if(s) {
        s->estimated = 0;
        s->has_history = 0;
    }
}

int vj_slowmo_estimated(const vj_slowmo_t *s)
{
    return s && s->configured && s->estimated;
}

void vj_slowmo_get_info(const vj_slowmo_t *s, vj_slowmo_info_t *info)
{
    if(!info)
        return;
    memset(info, 0, sizeof(*info));
    if(!s || !s->configured)
        return;
    info->estimated = s->estimated;
    info->cut = s->cut;
    info->scale = s->d;
    info->blocks_x = s->nbx;
    info->blocks_y = s->nby;
    info->confidence = s->mean_conf;
    info->motion = s->mean_motion;
}

/* ------------------------------------------------------------------ */
/* downscale                                                           */

#define SMO_CHUNK 64

static void smo_downscale_row(const uint8_t *src, int w, int d, uint8_t *dst,
                              int sw, int j, int64_t *rowsum)
{
    const uint8_t *r0 = src + (size_t) j * (size_t) d * (size_t) w;
    const uint32_t inv = (uint32_t) ((65536 + (d * d) / 2) / (d * d));
    uint16_t acc[SMO_CHUNK * SMO_MAX_SCALE];
    int64_t sum_row = 0;

    for(int i0 = 0; i0 < sw; i0 += SMO_CHUNK) {
        const int n = (sw - i0 < SMO_CHUNK) ? sw - i0 : SMO_CHUNK;
        const int cols = n * d;
        const uint8_t *r = r0 + (size_t) i0 * (size_t) d;

        for(int c = 0; c < cols; c++)
            acc[c] = r[c];
        for(int k = 1; k < d; k++) {
            const uint8_t *rr = r + (size_t) k * (size_t) w;
            for(int c = 0; c < cols; c++)
                acc[c] = (uint16_t) (acc[c] + rr[c]);
        }
        for(int i = 0; i < n; i++) {
            uint32_t sum = 0;
            const uint16_t *a = acc + i * d;
            for(int k = 0; k < d; k++)
                sum += a[k];
            const uint8_t v = (uint8_t) ((sum * inv + 32768u) >> 16);
            dst[i0 + i] = v;
            sum_row += v;
        }
    }
    *rowsum = sum_row;
}

static inline void smo_pad_row(uint8_t *row, int sw, int right)
{
    memset(row - SMO_PAD, row[0], SMO_PAD);
    memset(row + sw, row[sw - 1], (size_t) right);
}

/* ------------------------------------------------------------------ */
/* block matching                                                      */

static inline int smo_sad8(const uint8_t *a, const uint8_t *b, int st)
{
#ifdef SMO_SSE2
    __m128i acc = _mm_setzero_si128();
    for(int r = 0; r < SMO_B; r += 2) {
        __m128i x = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*) (a + r * st)),
                                       _mm_loadl_epi64((const __m128i*) (a + (r + 1) * st)));
        __m128i y = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*) (b + r * st)),
                                       _mm_loadl_epi64((const __m128i*) (b + (r + 1) * st)));
        acc = _mm_add_epi64(acc, _mm_sad_epu8(x, y));
    }
    return _mm_cvtsi128_si32(acc) + _mm_cvtsi128_si32(_mm_srli_si128(acc, 8));
#else
    int sum = 0;
    for(int r = 0; r < SMO_B; r++) {
        const uint8_t *pa = a + r * st;
        const uint8_t *pb = b + r * st;
        for(int c = 0; c < SMO_B; c++) {
            int dd = pa[c] - pb[c];
            sum += dd < 0 ? -dd : dd;
        }
    }
    return sum;
#endif
}

static inline int smo_floor_half(int v)
{
    return v >= 0 ? v / 2 : -((-v + 1) / 2);
}

/* bilateral match: the block at (bx,by) halfway between the frames, seen
   in p0 at -ceil(v/2) and in p1 at +floor(v/2) */
static inline int smo_cost_sad(const vj_slowmo_t *s, int bx, int by, int vx, int vy)
{
    const int hx = smo_floor_half(vx), hy = smo_floor_half(vy);
    const int ax = vx - hx, ay = vy - hy;
    const int X = bx * SMO_B, Y = by * SMO_B;
    const uint8_t *a = s->s0 + (ptrdiff_t) (Y - ay) * s->ps + (X - ax);
    const uint8_t *b = s->s1 + (ptrdiff_t) (Y + hy) * s->ps + (X + hx);
    return smo_sad8(a, b, s->ps);
}

typedef struct {
    int vx, vy;
    int sad;
    int cost;
    int rx, ry;
    int lambda;
} smo_best_t;

static inline int smo_iabs(int v) { return v < 0 ? -v : v; }

static inline int smo_try(const vj_slowmo_t *s, int bx, int by, smo_best_t *b, int vx, int vy)
{
    if(vx < -SMO_RANGE || vx > SMO_RANGE || vy < -SMO_RANGE || vy > SMO_RANGE)
        return 0;
    if(vx == b->vx && vy == b->vy && b->cost >= 0)
        return 0;
    const int sad = smo_cost_sad(s, bx, by, vx, vy);
    const int cost = sad + b->lambda * (smo_iabs(vx - b->rx) + smo_iabs(vy - b->ry));
    if(b->cost < 0 || cost < b->cost) {
        b->vx = vx; b->vy = vy; b->sad = sad; b->cost = cost;
        return 1;
    }
    return 0;
}

static void smo_step_search(const vj_slowmo_t *s, int bx, int by, smo_best_t *b,
                            int step, int square, int max_iter)
{
    for(int it = 0; it < max_iter; it++) {
        const int cx = b->vx, cy = b->vy;
        int moved = 0;
        moved |= smo_try(s, bx, by, b, cx + step, cy);
        moved |= smo_try(s, bx, by, b, cx - step, cy);
        moved |= smo_try(s, bx, by, b, cx, cy + step);
        moved |= smo_try(s, bx, by, b, cx, cy - step);
        if(square) {
            moved |= smo_try(s, bx, by, b, cx + step, cy + step);
            moved |= smo_try(s, bx, by, b, cx - step, cy + step);
            moved |= smo_try(s, bx, by, b, cx + step, cy - step);
            moved |= smo_try(s, bx, by, b, cx - step, cy - step);
        }
        if(!moved)
            break;
    }
}

static inline int smo_roundf(float v)
{
    return (int) (v + (v >= 0.0f ? 0.5f : -0.5f));
}

static void smo_pass1_row(vj_slowmo_t *s, int by)
{
    for(int bx = 0; bx < s->nbx; bx++) {
        const int i = by * s->nbx + bx;
        smo_best_t b;
        b.cost = -1;
        b.vx = 0; b.vy = 0; b.sad = 0;
        b.lambda = SMO_LAMBDA1;
        b.rx = 0; b.ry = 0;

        if(s->has_history) {
            b.rx = smo_roundf(s->hx[i]);
            b.ry = smo_roundf(s->hy[i]);
        }

        smo_try(s, bx, by, &b, 0, 0);
        if(bx > 0)
            smo_try(s, bx, by, &b, s->c1x[i - 1], s->c1y[i - 1]);
        if(s->has_history) {
            smo_try(s, bx, by, &b, b.rx, b.ry);
            if(bx + 1 < s->nbx)
                smo_try(s, bx, by, &b, smo_roundf(s->hx[i + 1]), smo_roundf(s->hy[i + 1]));
            if(by + 1 < s->nby)
                smo_try(s, bx, by, &b, smo_roundf(s->hx[i + s->nbx]), smo_roundf(s->hy[i + s->nbx]));
            if(bx > 0)
                smo_try(s, bx, by, &b, smo_roundf(s->hx[i - 1]), smo_roundf(s->hy[i - 1]));
            if(by > 0)
                smo_try(s, bx, by, &b, smo_roundf(s->hx[i - s->nbx]), smo_roundf(s->hy[i - s->nbx]));
            smo_step_search(s, bx, by, &b, 4, 1, 1);
            smo_step_search(s, bx, by, &b, 2, 1, 1);
        }
        else {
            smo_step_search(s, bx, by, &b, 16, 1, 1);
            smo_step_search(s, bx, by, &b, 8, 1, 1);
            smo_step_search(s, bx, by, &b, 4, 1, 1);
            smo_step_search(s, bx, by, &b, 2, 1, 1);
        }
        smo_step_search(s, bx, by, &b, 1, 0, 4);

        s->c1x[i] = (int16_t) b.vx;
        s->c1y[i] = (int16_t) b.vy;
    }
}

static inline int smo_median5(int a, int b, int c, int d, int e)
{
    int v[5] = { a, b, c, d, e };
    for(int i = 1; i < 5; i++) {
        int x = v[i], j = i - 1;
        while(j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; }
        v[j + 1] = x;
    }
    return v[2];
}

/* sub-pixel offset of a parabola through three costs */
static inline float smo_parabola(int cm, int c0, int cp)
{
    const int den = cm - 2 * c0 + cp;
    if(den <= 0)
        return 0.0f;
    return smo_clampf(0.5f * (float)(cm - cp) / (float) den, -0.5f, 0.5f);
}

static void smo_pass2_row(vj_slowmo_t *s, int by)
{
    const int nbx = s->nbx;

    for(int bx = 0; bx < nbx; bx++) {
        const int i = by * nbx + bx;
        const int l = bx > 0 ? i - 1 : i;
        const int r = bx + 1 < nbx ? i + 1 : i;
        const int u = by > 0 ? i - nbx : i;
        const int dn = by + 1 < s->nby ? i + nbx : i;

        smo_best_t b;
        b.cost = -1;
        b.vx = 0; b.vy = 0; b.sad = 0;
        b.lambda = SMO_LAMBDA2;
        b.rx = smo_median5(s->c1x[i], s->c1x[l], s->c1x[r], s->c1x[u], s->c1x[dn]);
        b.ry = smo_median5(s->c1y[i], s->c1y[l], s->c1y[r], s->c1y[u], s->c1y[dn]);

        smo_try(s, bx, by, &b, s->c1x[i], s->c1y[i]);
        smo_try(s, bx, by, &b, b.rx, b.ry);
        smo_try(s, bx, by, &b, s->c1x[l], s->c1y[l]);
        smo_try(s, bx, by, &b, s->c1x[r], s->c1y[r]);
        smo_try(s, bx, by, &b, s->c1x[u], s->c1y[u]);
        smo_try(s, bx, by, &b, s->c1x[dn], s->c1y[dn]);
        smo_step_search(s, bx, by, &b, 1, 0, 2);

        float fx = (float) b.vx, fy = (float) b.vy;
        if(b.vx - 1 >= -SMO_RANGE && b.vx + 1 <= SMO_RANGE)
            fx += smo_parabola(smo_cost_sad(s, bx, by, b.vx - 1, b.vy), b.sad,
                               smo_cost_sad(s, bx, by, b.vx + 1, b.vy));
        if(b.vy - 1 >= -SMO_RANGE && b.vy + 1 <= SMO_RANGE)
            fy += smo_parabola(smo_cost_sad(s, bx, by, b.vx, b.vy - 1), b.sad,
                               smo_cost_sad(s, bx, by, b.vx, b.vy + 1));

        s->vx[i] = fx;
        s->vy[i] = fy;
        s->sad[i] = b.sad;
    }
}

static inline float smo_ramp_down(float v, float good, float bad)
{
    return smo_clampf((bad - v) / (bad - good), 0.0f, 1.0f);
}

static void smo_conf_row(vj_slowmo_t *s, int by)
{
    const int nbx = s->nbx;

    for(int bx = 0; bx < nbx; bx++) {
        const int i = by * nbx + bx;
        const float mad = (float) s->sad[i] / (float) (SMO_B * SMO_B);
        float dv = -1.0f;
        int nn[4] = { bx > 0 ? i - 1 : -1, bx + 1 < nbx ? i + 1 : -1,
                      by > 0 ? i - nbx : -1, by + 1 < s->nby ? i + nbx : -1 };
        for(int k = 0; k < 4; k++) {
            if(nn[k] < 0)
                continue;
            const float ex = fabsf(s->vx[i] - s->vx[nn[k]]);
            const float ey = fabsf(s->vy[i] - s->vy[nn[k]]);
            const float e = ex > ey ? ex : ey;
            if(dv < 0.0f || e < dv)
                dv = e;
        }
        if(dv < 0.0f)
            dv = 0.0f;
        s->conf[i] = smo_ramp_down(mad, SMO_MAD_GOOD, SMO_MAD_BAD) *
                     smo_ramp_down(dv, SMO_DV_GOOD, SMO_DV_BAD);
    }
}

void vj_slowmo_estimate(vj_slowmo_t *s, uint8_t *const p0[3], uint8_t *const p1[3])
{
    const int ok = s && s->configured && p0 && p1;
    const int sh = ok ? s->sh : 0;
    const int nby = ok ? s->nby : 0;
    const int right = ok ? s->ps - SMO_PAD - s->sw : 0;
    const int bottom = ok ? s->nby * SMO_B + SMO_PAD - s->sh : 0;

#pragma omp for schedule(static)
    for(int j = 0; j < sh; j++) {
        uint8_t *r0 = s->s0 + (ptrdiff_t) j * s->ps;
        uint8_t *r1 = s->s1 + (ptrdiff_t) j * s->ps;
        smo_downscale_row(p0[0], s->w, s->d, r0, s->sw, j, &s->rowsum0[j]);
        smo_downscale_row(p1[0], s->w, s->d, r1, s->sw, j, &s->rowsum1[j]);
        smo_pad_row(r0, s->sw, right);
        smo_pad_row(r1, s->sw, right);
    }

    /* border rows above and below */
#pragma omp for schedule(static)
    for(int k = 0; k < (ok ? SMO_PAD + bottom : 0); k++) {
        const int y = k < SMO_PAD ? -SMO_PAD + k : s->sh + (k - SMO_PAD);
        const int from = k < SMO_PAD ? 0 : s->sh - 1;
        memcpy(s->s0 + (ptrdiff_t) y * s->ps - SMO_PAD,
               s->s0 + (ptrdiff_t) from * s->ps - SMO_PAD, (size_t) s->ps);
        memcpy(s->s1 + (ptrdiff_t) y * s->ps - SMO_PAD,
               s->s1 + (ptrdiff_t) from * s->ps - SMO_PAD, (size_t) s->ps);
    }

#pragma omp for schedule(dynamic, 1)
    for(int by = 0; by < nby; by++)
        smo_pass1_row(s, by);

#pragma omp for schedule(dynamic, 1)
    for(int by = 0; by < nby; by++)
        smo_pass2_row(s, by);

#pragma omp for schedule(static)
    for(int by = 0; by < nby; by++)
        smo_conf_row(s, by);

#pragma omp single
    {
        if(ok) {
            double csum = 0.0, msum = 0.0;
            int bad = 0;
            for(int i = 0; i < s->nb; i++) {
                csum += s->conf[i];
                msum += sqrt((double) s->vx[i] * s->vx[i] + (double) s->vy[i] * s->vy[i]);
                if(s->conf[i] < 0.3f)
                    bad++;
            }
            int64_t l0 = 0, l1 = 0;
            for(int j = 0; j < s->sh; j++) {
                l0 += s->rowsum0[j];
                l1 += s->rowsum1[j];
            }
            const double area = (double) s->sw * (double) s->sh;
            const double jump = fabs((double)(l0 - l1)) / area;

            s->mean_conf = (float) (csum / s->nb);
            s->mean_motion = (float) (msum / s->nb * s->d);
            s->cut = ((float) bad > SMO_CUT_BAD_FRACTION * (float) s->nb) ||
                     jump > SMO_CUT_LUMA_JUMP;

            if(s->cut) {
                s->has_history = 0;
            }
            else {
                memcpy(s->hx, s->vx, sizeof(float) * (size_t) s->nb);
                memcpy(s->hy, s->vy, sizeof(float) * (size_t) s->nb);
                s->has_history = 1;
            }
            s->estimated = 1;
        }
    }
}

/* ------------------------------------------------------------------ */
/* rendering                                                           */

static inline void smo_field_sample(const vj_slowmo_t *s, float gx, float gy,
                                    float *ox, float *oy, float *oc)
{
    gx = smo_clampf(gx, 0.0f, (float)(s->nbx - 1));
    gy = smo_clampf(gy, 0.0f, (float)(s->nby - 1));
    int x0 = (int) gx, y0 = (int) gy;
    int x1 = x0 + 1 < s->nbx ? x0 + 1 : x0;
    int y1 = y0 + 1 < s->nby ? y0 + 1 : y0;
    const float fx = gx - (float) x0, fy = gy - (float) y0;
    const int i00 = y0 * s->nbx + x0, i01 = y0 * s->nbx + x1;
    const int i10 = y1 * s->nbx + x0, i11 = y1 * s->nbx + x1;
    const float w00 = (1.0f - fx) * (1.0f - fy), w01 = fx * (1.0f - fy);
    const float w10 = (1.0f - fx) * fy, w11 = fx * fy;
    const float c00 = w00 * (s->conf[i00] + SMO_WEIGHT_FLOOR);
    const float c01 = w01 * (s->conf[i01] + SMO_WEIGHT_FLOOR);
    const float c10 = w10 * (s->conf[i10] + SMO_WEIGHT_FLOOR);
    const float c11 = w11 * (s->conf[i11] + SMO_WEIGHT_FLOOR);
    const float inv = 1.0f / (c00 + c01 + c10 + c11);
    *ox = (s->vx[i00] * c00 + s->vx[i01] * c01 + s->vx[i10] * c10 + s->vx[i11] * c11) * inv;
    *oy = (s->vy[i00] * c00 + s->vy[i01] * c01 + s->vy[i10] * c10 + s->vy[i11] * c11) * inv;
    if(oc)
        *oc = s->conf[i00] * w00 + s->conf[i01] * w01 + s->conf[i10] * w10 + s->conf[i11] * w11;
}

/* the field is anchored halfway; at phase t the content at x moves with
   the vector found at x + (0.5 - t) v */
static void smo_project_row(vj_slowmo_t *s, int by, float t)
{
    const float k = (0.5f - t) / (float) SMO_B;

    for(int bx = 0; bx < s->nbx; bx++) {
        const int i = by * s->nbx + bx;
        float vx = s->vx[i], vy = s->vy[i], c = s->conf[i];
        for(int it = 0; it < 2; it++)
            smo_field_sample(s, (float) bx + k * vx, (float) by + k * vy, &vx, &vy, &c);
        s->tx[i] = vx;
        s->ty[i] = vy;
        s->tc[i] = c;
    }
}


static inline uint8_t smo_px(const uint8_t *p, int pw, int ph, int x, int y)
{
    x = x < 0 ? 0 : (x >= pw ? pw - 1 : x);
    y = y < 0 ? 0 : (y >= ph ? ph - 1 : y);
    return p[(size_t) y * pw + x];
}

static inline int smo_bilinear_clamped(const uint8_t *p, int pw, int ph,
                                       int x, int y, int fx, int fy)
{
    const int w00 = (16 - fx) * (16 - fy), w01 = fx * (16 - fy);
    const int w10 = (16 - fx) * fy, w11 = fx * fy;
    return (w00 * smo_px(p, pw, ph, x, y) + w01 * smo_px(p, pw, ph, x + 1, y) +
            w10 * smo_px(p, pw, ph, x, y + 1) + w11 * smo_px(p, pw, ph, x + 1, y + 1) + 128) >> 8;
}

typedef struct {
    int ix0, iy0, fx0, fy0;     /* p0 sample offset, integer and 1/16 */
    int ix1, iy1, fx1, fy1;     /* p1 */
} smo_offsets_t;


static void smo_span_scalar(const uint8_t *a, const uint8_t *b, uint8_t *out,
                            int pw, int ph, int x0, int y, int n,
                            const smo_offsets_t *o, const uint16_t *W, int T)
{
    const size_t row = (size_t) y * pw;
    for(int i = 0; i < n; i++) {
        const int x = x0 + i;
        const int fd = (a[row + x] * (256 - T) + b[row + x] * T + 128) >> 8;
        if(W[i] == 0) {
            out[row + x] = (uint8_t) fd;
            continue;
        }
        const int sa = smo_bilinear_clamped(a, pw, ph, x + o->ix0, y + o->iy0, o->fx0, o->fy0);
        const int sb = smo_bilinear_clamped(b, pw, ph, x + o->ix1, y + o->iy1, o->fx1, o->fy1);
        const int mc = (sa * (256 - T) + sb * T + 128) >> 8;
        out[row + x] = (uint8_t) ((mc * W[i] + fd * (256 - W[i]) + 128) >> 8);
    }
}


/* a span of n pixels (8 or 16) whose samples all lie inside the plane */
static inline void smo_span_fast(const uint8_t *a, const uint8_t *b, uint8_t *out,
                                 int pw, int x0, int y, int n,
                                 const smo_offsets_t *o, const uint16_t *W, int T,
                                 int full)
{
    const size_t row = (size_t) y * pw;
    const uint8_t *qa = a + (size_t) (y + o->iy0) * pw + x0 + o->ix0;
    const uint8_t *qb = b + (size_t) (y + o->iy1) * pw + x0 + o->ix1;
    const int a00 = (16 - o->fx0) * (16 - o->fy0), a01 = o->fx0 * (16 - o->fy0);
    const int a10 = (16 - o->fx0) * o->fy0, a11 = o->fx0 * o->fy0;
    const int b00 = (16 - o->fx1) * (16 - o->fy1), b01 = o->fx1 * (16 - o->fy1);
    const int b10 = (16 - o->fx1) * o->fy1, b11 = o->fx1 * o->fy1;
#ifdef SMO_SSE2
    const __m128i z = _mm_setzero_si128();
    const __m128i r128 = _mm_set1_epi16(128);
    const __m128i tA = _mm_set1_epi16((short) (256 - T));
    const __m128i tB = _mm_set1_epi16((short) T);
    const __m128i w256 = _mm_set1_epi16(256);
    const __m128i va00 = _mm_set1_epi16((short) a00), va01 = _mm_set1_epi16((short) a01);
    const __m128i va10 = _mm_set1_epi16((short) a10), va11 = _mm_set1_epi16((short) a11);
    const __m128i vb00 = _mm_set1_epi16((short) b00), vb01 = _mm_set1_epi16((short) b01);
    const __m128i vb10 = _mm_set1_epi16((short) b10), vb11 = _mm_set1_epi16((short) b11);

#define SMO_LD(p) _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*) (p)), z)
#define SMO_MIX(x, wx, y2, wy) _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(x, wx), _mm_mullo_epi16(y2, wy)), r128), 8)
    for(int i = 0; i < n; i += 8) {
        __m128i sa = _mm_add_epi16(_mm_mullo_epi16(SMO_LD(qa + i), va00), _mm_mullo_epi16(SMO_LD(qa + i + 1), va01));
        sa = _mm_add_epi16(sa, _mm_mullo_epi16(SMO_LD(qa + i + pw), va10));
        sa = _mm_add_epi16(sa, _mm_mullo_epi16(SMO_LD(qa + i + pw + 1), va11));
        sa = _mm_srli_epi16(_mm_add_epi16(sa, r128), 8);
        __m128i sb = _mm_add_epi16(_mm_mullo_epi16(SMO_LD(qb + i), vb00), _mm_mullo_epi16(SMO_LD(qb + i + 1), vb01));
        sb = _mm_add_epi16(sb, _mm_mullo_epi16(SMO_LD(qb + i + pw), vb10));
        sb = _mm_add_epi16(sb, _mm_mullo_epi16(SMO_LD(qb + i + pw + 1), vb11));
        sb = _mm_srli_epi16(_mm_add_epi16(sb, r128), 8);
        __m128i r = SMO_MIX(sa, tA, sb, tB);
        if(!full) {
            const __m128i fd = SMO_MIX(SMO_LD(a + row + x0 + i), tA, SMO_LD(b + row + x0 + i), tB);
            const __m128i w = _mm_loadu_si128((const __m128i*) (W + i));
            r = SMO_MIX(r, w, fd, _mm_sub_epi16(w256, w));
        }
        _mm_storel_epi64((__m128i*) (out + row + x0 + i), _mm_packus_epi16(r, r));
    }
#undef SMO_LD
#undef SMO_MIX
#else
    (void) full;
    for(int i = 0; i < n; i++) {
        const int fd = (a[row + x0 + i] * (256 - T) + b[row + x0 + i] * T + 128) >> 8;
        const int sa = (a00 * qa[i] + a01 * qa[i + 1] + a10 * qa[i + pw] + a11 * qa[i + pw + 1] + 128) >> 8;
        const int sb = (b00 * qb[i] + b01 * qb[i + 1] + b10 * qb[i + pw] + b11 * qb[i + pw + 1] + 128) >> 8;
        const int mc = (sa * (256 - T) + sb * T + 128) >> 8;
        out[row + x0 + i] = (uint8_t) ((mc * W[i] + fd * (256 - W[i]) + 128) >> 8);
    }
#endif
}

static inline int smo_round(float v)
{
    return (int) (v + (v >= 0.0f ? 0.5f : -0.5f));
}

/* one output row of plane class k (0 luma, 1 chroma) for np planes that
   share the geometry (the two chroma planes) */
static void smo_render_row(const vj_slowmo_t *s, int k, int np,
                           const uint8_t *const *a, const uint8_t *const *b,
                           uint8_t *const *out, int pw, int ph, int y, int T)
{
    const int sx = k ? s->shift_h : 0;
    const int sy = k ? s->shift_v : 0;
    /* vector (downscaled px) to 1/16 plane px, for p0 (-t) and p1 (1-t) */
    const float kx = (float) s->d / (float) (1 << sx) / 16.0f;
    const float ky = (float) s->d / (float) (1 << sy) / 16.0f;
    const float k0x = -kx * (float) T, k0y = -ky * (float) T;
    const float k1x = kx * (float) (256 - T), k1y = ky * (float) (256 - T);
    float rvx[SMO_MAX_BX], rvy[SMO_MAX_BX], rc[SMO_MAX_BX], rw[SMO_MAX_BX];
    int16_t by0;
    float fy;

    smo_block_coord(((float) y + 0.5f) * (float) (1 << sy), s->d, s->nby, &by0, &fy);
    const int by1 = by0 + 1 < s->nby ? by0 + 1 : by0;
    const float *tx0 = s->tx + by0 * s->nbx, *tx1 = s->tx + by1 * s->nbx;
    const float *ty0 = s->ty + by0 * s->nbx, *ty1 = s->ty + by1 * s->nbx;
    const float *tc0 = s->tc + by0 * s->nbx, *tc1 = s->tc + by1 * s->nbx;
    /* vectors are averaged weighted by confidence, so a failed block does
       not pull its neighbours' vectors; rvx/rvy hold weight * vector */
    for(int bx = 0; bx < s->nbx; bx++) {
        const float w0 = (1.0f - fy) * (tc0[bx] + SMO_WEIGHT_FLOOR);
        const float w1 = fy * (tc1[bx] + SMO_WEIGHT_FLOOR);
        rvx[bx] = tx0[bx] * w0 + tx1[bx] * w1;
        rvy[bx] = ty0[bx] * w0 + ty1[bx] * w1;
        rw[bx] = w0 + w1;
        rc[bx] = tc0[bx] + (tc1[bx] - tc0[bx]) * fy;
    }
    const int last = s->nbx - 1;

#define SMO_H(arr, bi, f) ((bi) < last ? (arr)[bi] + ((arr)[(bi) + 1] - (arr)[bi]) * (f) : (arr)[bi])

    /* weights in 1/65536: the confidence at the span edges, ramped */
    int wl = smo_round(smo_clampf(SMO_H(rc, s->edge0_b[k], s->edge0_f[k]), 0.0f, 1.0f) * 65536.0f);
    const size_t row = (size_t) y * pw;
    const int span = s->span[k];
    const int span_shift = span == 16 ? 5 : (span == 8 ? 4 : 0);

    for(int sp = 0; sp < s->nspan[k]; sp++) {
        const int x0 = sp * span;
        const int n = (x0 + span <= pw) ? span : pw - x0;
        const int bi = s->span_b[k][sp];
        const float f = s->span_f[k][sp];
        const int wr = smo_round(smo_clampf(SMO_H(rc, s->edge_b[k][sp], s->edge_f[k][sp]), 0.0f, 1.0f) * 65536.0f);
        const int step = (n == span && span_shift) ? (wr - wl) / (1 << span_shift)
                                                   : (wr - wl) / (2 * n);
        uint16_t W[SMO_SPAN];
        int any = 0, full = 1;

        for(int i = 0; i < n; i++) {
            const int wv = (wl + step * (2 * i + 1) + 128) >> 8;
            W[i] = (uint16_t) wv;
            any |= wv;
            full &= (wv == 256);
        }
        wl = wr;

        if(!any) {
            for(int p = 0; p < np; p++) {
                const uint8_t *pa = a[p] + row + x0, *pb = b[p] + row + x0;
                uint8_t *po = out[p] + row + x0;
                for(int i = 0; i < n; i++)
                    po[i] = (uint8_t) ((pa[i] * (256 - T) + pb[i] * T + 128) >> 8);
            }
            continue;
        }

        const float inv = 1.0f / SMO_H(rw, bi, f);
        const float vx = SMO_H(rvx, bi, f) * inv;
        const float vy = SMO_H(rvy, bi, f) * inv;
        const int o0x = smo_round(vx * k0x), o0y = smo_round(vy * k0y);
        const int o1x = smo_round(vx * k1x), o1y = smo_round(vy * k1y);
        smo_offsets_t o;
        o.ix0 = o0x >> 4; o.fx0 = o0x & 15;
        o.iy0 = o0y >> 4; o.fy0 = o0y & 15;
        o.ix1 = o1x >> 4; o.fx1 = o1x & 15;
        o.iy1 = o1y >> 4; o.fy1 = o1y & 15;

        const int inside =
            (n & 7) == 0 &&
            x0 + o.ix0 >= 0 && x0 + o.ix0 + n + 1 <= pw &&
            x0 + o.ix1 >= 0 && x0 + o.ix1 + n + 1 <= pw &&
            y + o.iy0 >= 0 && y + o.iy0 + 1 < ph &&
            y + o.iy1 >= 0 && y + o.iy1 + 1 < ph;

        for(int p = 0; p < np; p++) {
            if(inside)
                smo_span_fast(a[p], b[p], out[p], pw, x0, y, n, &o, W, T, full);
            else
                smo_span_scalar(a[p], b[p], out[p], pw, ph, x0, y, n, &o, W, T);
        }
    }
#undef SMO_H
}

static void smo_crossfade_range(const uint8_t *a, const uint8_t *b, uint8_t *out,
                                size_t from, size_t to, int T)
{
    const int ta = 256 - T;
    for(size_t i = from; i < to; i++)
        out[i] = (uint8_t) ((a[i] * ta + b[i] * T + 128) >> 8);
}

#define SMO_XF_CHUNK 16384

void vj_slowmo_crossfade(uint8_t *const p0[3], uint8_t *const p1[3],
                         uint8_t *const dst[3], int len, int uv_len,
                         int phase_q8)
{
    const int T = phase_q8 < 0 ? 0 : (phase_q8 > 256 ? 256 : phase_q8);
    const int ny = (len + SMO_XF_CHUNK - 1) / SMO_XF_CHUNK;
    const int nuv = (uv_len + SMO_XF_CHUNK - 1) / SMO_XF_CHUNK;

#pragma omp for schedule(static)
    for(int c = 0; c < ny + 2 * nuv; c++) {
        int plane = 0, k = c;
        size_t total = (size_t) len;
        if(c >= ny) {
            plane = 1 + (c - ny) / nuv;
            k = (c - ny) % nuv;
            total = (size_t) uv_len;
        }
        const size_t from = (size_t) k * SMO_XF_CHUNK;
        const size_t to = from + SMO_XF_CHUNK < total ? from + SMO_XF_CHUNK : total;
        smo_crossfade_range(p0[plane], p1[plane], dst[plane], from, to, T);
    }
}

void vj_slowmo_render(vj_slowmo_t *s, uint8_t *const p0[3], uint8_t *const p1[3],
                      uint8_t *const dst[3], int phase_q8)
{
    const int T = phase_q8 < 0 ? 0 : (phase_q8 > 256 ? 256 : phase_q8);
    const int ok = s && s->configured && s->estimated;

    if(!ok || s->cut || T == 0 || T == 256) {
        /* every thread takes the same branch: the state does not change
           between the call and here */
        if(s && s->configured)
            vj_slowmo_crossfade(p0, p1, dst, s->w * s->h, s->uw * s->uh, T);
        return;
    }

    const float t = (float) T / 256.0f;

#pragma omp for schedule(static)
    for(int by = 0; by < s->nby; by++)
        smo_project_row(s, by, t);

#pragma omp for schedule(static)
    for(int y = 0; y < s->h; y++)
        smo_render_row(s, 0, 1, (const uint8_t *const *) p0, (const uint8_t *const *) p1,
                       dst, s->w, s->h, y, T);

#pragma omp for schedule(static)
    for(int y = 0; y < s->uh; y++)
        smo_render_row(s, 1, 2, (const uint8_t *const *) p0 + 1, (const uint8_t *const *) p1 + 1,
                       dst + 1, s->uw, s->uh, y, T);
}
