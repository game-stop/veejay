/*
 * Linux VeeJay
 *
 * Copyright(C)2026 Niels Elburg <nwelburg@gmail.com>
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

/*
 * Shatter
 *
 * The frame is cut into a grid of triangles (two per grid cell, interior
 * grid vertices jittered so the pieces look like broken glass). Every
 * triangle is a rigid fragment textured with its home region of the source.
 *
 * A small particle simulation moves the fragments, one step per rendered
 * frame:
 *  - home force: linear attraction towards the home position plus a 1/r
 *    repulsion, so the equilibrium distance from home is the rest distance
 *    (rest distance 0 settles exactly home)
 *  - short range separation against K other fragments; the K partners are
 *    picked by stochastic sampling (random picks and neighbour-of-neighbour
 *    picks that replace the farthest partner), O(N*K) per step
 *  - friction, maximum acceleration, maximum speed and a minimum speed with
 *    random heading that keeps fragments drifting when the home strength is low
 *  - an explode impulse (outwards from the frame centre) whenever the
 *    explode parameter increases
 *  - optional rolling rotation driven by the fragment speed
 *
 * Rendering forward-rasterizes every fragment with an affine texture map
 * from its home triangle. Fragments are painted in order of their distance
 * from home, so flying fragments are drawn over settled ones. Rasterization
 * is split in horizontal row strips; each strip is owned by one thread that
 * draws all fragments intersecting it in painter's order, so no two threads
 * ever write the same pixel.
 *
 * The mixer variant flies the fragments of the second source over the first.
 */

#include "common.h"
#include "shatter.h"
#include "fxparticle.h"
#include "../omp-compat.h"

#define SH_K 6
#define SH_STRIP 16
#define SH_MAX_ROWS 256
#define SH_DIM 77

enum {
    P_GRID = 0,
    P_HOME,
    P_REST,
    P_FRICTION,
    P_SPEED,
    P_EXPLODE,
    P_ROTATE,
    P_BG,
    P_SEED,
    SH_NPARAMS
};

enum {
    SH_BG_BLACK = 0,
    SH_BG_DIM = 1,
    SH_BG_TRAILS = 2
};

typedef struct {
    double hx[3], hy[3];   /* home vertices */
    double cx, cy;         /* home centroid */
    double x, y;           /* current centroid */
    double vx, vy;
    double ax, ay;         /* acceleration of the current step */
    double ang;            /* rotation around the centroid */
    double spin;           /* signed rolling factor */
    double radius;         /* largest centroid to vertex distance */
    int nb[SH_K];          /* sampled interaction partners */
} sh_frag_t;

typedef struct {
    double x[3], y[3];             /* destination vertices (luma plane) */
    double m00, m01, m10, m11;     /* src = M * dst + t (luma plane) */
    double tx, ty;
    double ymin, ymax;
    int ident;                     /* M is the identity */
    int skip;
} sh_draw_t;

typedef struct {
    double key;
    int idx;
} sh_sort_t;

typedef struct {
    int w, h, uvw, uvh;
    int grid_param;
    int seed;
    int cols, rows;
    int n, kn, cap;
    int prev_explode;
    int ready;
    int ok;
    int prev_valid;
    int wrote_prev;
    uint64_t rng;
    sh_frag_t *frag;
    sh_draw_t *draw;
    sh_sort_t *sorted;
    double *gx, *gy;
    int gcap;
    uint8_t *src;
    size_t src_cap;
    uint8_t *prev;
    size_t prev_cap;
} shatter_t;

static inline int sh_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline uint32_t sh_rand(shatter_t *s)
{
    return vjp_xorshift(&s->rng);
}

static inline double sh_unit(shatter_t *s)
{
    return (double) sh_rand(s) * (1.0 / 4294967296.0);
}

static inline double sh_sym(shatter_t *s)
{
    return sh_unit(s) * 2.0 - 1.0;
}

static void sh_seed(shatter_t *s, int seed)
{
    vjp_xorshift_seed(&s->rng, seed);
}

static void sh_init_params(vj_effect *ve, int w, int h, int is_mixer)
{
    ve->num_params = SH_NPARAMS;
    ve->defaults = (int *) vj_calloc(sizeof(int) * ve->num_params);
    ve->limits[0] = (int *) vj_calloc(sizeof(int) * ve->num_params);
    ve->limits[1] = (int *) vj_calloc(sizeof(int) * ve->num_params);

    ve->limits[0][P_GRID]     = 2;  ve->limits[1][P_GRID]     = 64;   ve->defaults[P_GRID]     = 24;
    ve->limits[0][P_HOME]     = 0;  ve->limits[1][P_HOME]     = 100;  ve->defaults[P_HOME]     = 60;
    ve->limits[0][P_REST]     = 0;  ve->limits[1][P_REST]     = 100;  ve->defaults[P_REST]     = 0;
    ve->limits[0][P_FRICTION] = 0;  ve->limits[1][P_FRICTION] = 100;  ve->defaults[P_FRICTION] = 15;
    ve->limits[0][P_SPEED]    = 1;  ve->limits[1][P_SPEED]    = 100;  ve->defaults[P_SPEED]    = 40;
    ve->limits[0][P_EXPLODE]  = 0;  ve->limits[1][P_EXPLODE]  = 100;  ve->defaults[P_EXPLODE]  = 60;
    ve->limits[0][P_ROTATE]   = 0;  ve->limits[1][P_ROTATE]   = 100;  ve->defaults[P_ROTATE]   = 35;
    ve->limits[0][P_BG]       = 0;  ve->limits[1][P_BG]       = 2;    ve->defaults[P_BG]       = 0;
    ve->limits[0][P_SEED]     = 0;  ve->limits[1][P_SEED]     = 999;  ve->defaults[P_SEED]     = 1;

    ve->param_description = vje_build_param_list(ve->num_params,
            "Grid Size", "Home Strength", "Rest Distance", "Friction", "Max Speed",
            "Explode", "Rotation", "Background", "Seed");

    ve->hints = vje_init_value_hint_list(ve->num_params);
    if(is_mixer)
        vje_build_value_hint_list(ve->hints, ve->limits[1][P_BG], P_BG,
                "Source A", "Dimmed Source A", "Trails");
    else
        vje_build_value_hint_list(ve->hints, ve->limits[1][P_BG], P_BG,
                "Black", "Dimmed Source", "Trails");

    {
        const vj_beat_param_hint_t beat_hints[] = {
            /* grid size: rebuilds the fragments */
            VJ_BEAT_HINT_V2(VJ_BEAT_GRID_SIZE, VJ_BEAT_F_REJECT | VJ_BEAT_F_STRUCTURAL | VJ_BEAT_F_REBUILDS_STATE, VJ_BEAT_SRC_NONE, VJ_BEAT_OP_NONE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_LINEAR, VJ_BEAT_SOFT_UNSET, VJ_BEAT_SOFT_UNSET, 0, 0, 0, 0, 0, 0, 0, VJ_BEAT_COST_STRUCTURAL, -1000, 0, 0, VJ_BEAT_GROUP_NONE, 0),
            /* home strength: kicks loosen the fragments */
            VJ_BEAT_HINT_V2(VJ_BEAT_KICK, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_LOW_ONSET, VJ_BEAT_OP_OFFSET_BASE, VJ_BEAT_POLARITY_NEGATIVE, VJ_BEAT_CURVE_PUNCH, 0, 100, 70, 100, 0, 320, 0, 1, 0, VJ_BEAT_COST_CHEAP, 120, 0, 0, VJ_BEAT_GROUP_NONE, 0),
            /* rest distance */
            VJ_BEAT_HINT_V2(VJ_BEAT_GEOMETRY_AMPLITUDE, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_ENVELOPE, VJ_BEAT_OP_OFFSET_BASE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_SMOOTHSTEP, 0, 60, 40, 80, 80, 900, 0, 1, 0, VJ_BEAT_COST_CHEAP, 60, 0, 0, VJ_BEAT_GROUP_NONE, 0),
            /* friction */
            VJ_BEAT_HINT_V2(VJ_BEAT_INERTIA, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_ENVELOPE, VJ_BEAT_OP_OFFSET_BASE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_SMOOTHSTEP, 0, 70, 40, 80, 100, 1400, 0, 1, 0, VJ_BEAT_COST_CHEAP, 40, 0, 0, VJ_BEAT_GROUP_NONE, 0),
            /* max speed */
            VJ_BEAT_HINT_V2(VJ_BEAT_SPEED, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_ACTIVITY, VJ_BEAT_OP_OFFSET_BASE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_EASE_OUT, 10, 100, 60, 100, 40, 600, 0, 1, 0, VJ_BEAT_COST_CHEAP, 70, 0, 0, VJ_BEAT_GROUP_NONE, 0),
            /* explode: every rise injects an outward impulse */
            VJ_BEAT_HINT_V2(VJ_BEAT_TRIGGER, VJ_BEAT_F_IMPULSE, VJ_BEAT_SRC_BEAT_PULSE, VJ_BEAT_OP_IMPULSE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_PUNCH, 0, 100, 80, 100, 0, 140, 20, 1, 0, VJ_BEAT_COST_CHEAP, 230, 0, 0, VJ_BEAT_GROUP_NONE, 0),
            /* rotation */
            VJ_BEAT_HINT_V2(VJ_BEAT_TURBULENCE, VJ_BEAT_F_CONTINUOUS, VJ_BEAT_SRC_HIGH_ACTIVITY, VJ_BEAT_OP_MAP_RANGE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_SMOOTHSTEP, 0, 80, 60, 95, 80, 900, 0, 1, 0, VJ_BEAT_COST_CHEAP, 56, 0, 0, VJ_BEAT_GROUP_NONE, 0),
            /* background */
            VJ_BEAT_HINT_V2(VJ_BEAT_SELECTOR, VJ_BEAT_F_REJECT | VJ_BEAT_F_STRUCTURAL, VJ_BEAT_SRC_NONE, VJ_BEAT_OP_NONE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_LINEAR, VJ_BEAT_SOFT_UNSET, VJ_BEAT_SOFT_UNSET, 0, 0, 0, 0, 0, 0, 0, VJ_BEAT_COST_STRUCTURAL, -1000, 0, 0, VJ_BEAT_GROUP_NONE, 0),
            /* seed: restarts the simulation */
            VJ_BEAT_HINT_V2(VJ_BEAT_RESET, VJ_BEAT_F_REJECT | VJ_BEAT_F_STRUCTURAL | VJ_BEAT_F_REBUILDS_STATE, VJ_BEAT_SRC_NONE, VJ_BEAT_OP_NONE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_LINEAR, VJ_BEAT_SOFT_UNSET, VJ_BEAT_SOFT_UNSET, 0, 0, 0, 0, 0, 0, 0, VJ_BEAT_COST_STRUCTURAL, -1000, 0, 0, VJ_BEAT_GROUP_NONE, 0)
        };
        ve->beat_hints = vje_build_beat_hint_list_v2(ve->num_params, beat_hints);
    }

    (void) w;
    (void) h;
}

vj_effect *shatter_init(int w, int h)
{
    vj_effect *ve = (vj_effect *) vj_calloc(sizeof(vj_effect));
    if(!ve)
        return NULL;

    sh_init_params(ve, w, h, 0);
    ve->description = "Shatter";
    ve->sub_format = 1;
    ve->extra_frame = 0;
    ve->has_user = 0;

    return ve;
}

vj_effect *shattermix_init(int w, int h)
{
    vj_effect *ve = (vj_effect *) vj_calloc(sizeof(vj_effect));
    if(!ve)
        return NULL;

    sh_init_params(ve, w, h, 1);
    ve->description = "Shatter Mixer";
    ve->sub_format = 1;
    ve->extra_frame = 1;
    ve->has_user = 0;

    return ve;
}

static void sh_release_sim(shatter_t *s)
{
    free(s->frag);   s->frag = NULL;
    free(s->draw);   s->draw = NULL;
    free(s->sorted); s->sorted = NULL;
    free(s->gx);     s->gx = NULL;
    free(s->gy);     s->gy = NULL;
    s->cap = 0;
    s->gcap = 0;
    s->n = 0;
    s->ready = 0;
}

void shatter_free(void *ptr)
{
    shatter_t *s = (shatter_t *) ptr;
    if(!s)
        return;
    sh_release_sim(s);
    free(s->src);
    free(s->prev);
    free(s);
}

void *shatter_malloc(int w, int h)
{
    shatter_t *s = (shatter_t *) vj_calloc(sizeof(shatter_t));
    if(!s)
        return NULL;

    s->src_cap = (size_t) w * (size_t) h * 3;
    s->src = (uint8_t *) vj_malloc(s->src_cap);
    if(!s->src) {
        free(s);
        return NULL;
    }

    s->seed = -1;
    s->grid_param = -1;
    return (void *) s;
}

void shattermix_free(void *ptr)
{
    shatter_t *s = (shatter_t *) ptr;
    if(!s)
        return;
    sh_release_sim(s);
    free(s->src);
    free(s->prev);
    free(s);
}

void *shattermix_malloc(int w, int h)
{
    shatter_t *s = (shatter_t *) vj_calloc(sizeof(shatter_t));
    (void) w;
    (void) h;
    if(!s)
        return NULL;
    s->seed = -1;
    s->grid_param = -1;
    return (void *) s;
}

/* (re)build grid and fragments, all fragments at home and at rest */
static int sh_build(shatter_t *s, int grid, int seed)
{
    const int w = s->w;
    const int h = s->h;
    int cols = sh_clampi(grid, 1, w / 2);
    int rows = (int)((double) cols * (double) h / (double) w + 0.5);

    rows = sh_clampi(rows, 1, SH_MAX_ROWS);
    rows = sh_clampi(rows, 1, h / 2 > 0 ? h / 2 : 1);
    cols = sh_clampi(cols, 1, w / 2 > 0 ? w / 2 : 1);

    const int n = cols * rows * 2;
    const int nv = (cols + 1) * (rows + 1);

    if(n > s->cap) {
        free(s->frag);
        free(s->draw);
        free(s->sorted);
        s->frag = (sh_frag_t *) vj_calloc(sizeof(sh_frag_t) * (size_t) n);
        s->draw = (sh_draw_t *) vj_calloc(sizeof(sh_draw_t) * (size_t) n);
        s->sorted = (sh_sort_t *) vj_calloc(sizeof(sh_sort_t) * (size_t) n);
        s->cap = n;
        if(!s->frag || !s->draw || !s->sorted) {
            sh_release_sim(s);
            return 0;
        }
    }

    if(nv > s->gcap) {
        free(s->gx);
        free(s->gy);
        s->gx = (double *) vj_malloc(sizeof(double) * (size_t) nv);
        s->gy = (double *) vj_malloc(sizeof(double) * (size_t) nv);
        s->gcap = nv;
        if(!s->gx || !s->gy) {
            sh_release_sim(s);
            return 0;
        }
    }

    sh_seed(s, seed);

    s->cols = cols;
    s->rows = rows;
    s->n = n;
    s->kn = n - 1 < SH_K ? n - 1 : SH_K;
    s->grid_param = grid;
    s->seed = seed;
    s->prev_explode = 0;

    const double cw = (double) w / (double) cols;
    const double ch = (double) h / (double) rows;

    for(int j = 0; j <= rows; j++) {
        for(int i = 0; i <= cols; i++) {
            double x = (double) i * (double) w / (double) cols;
            double y = (double) j * (double) h / (double) rows;
            if(i > 0 && i < cols && j > 0 && j < rows) {
                x += sh_sym(s) * 0.22 * cw;
                y += sh_sym(s) * 0.22 * ch;
            }
            s->gx[j * (cols + 1) + i] = x;
            s->gy[j * (cols + 1) + i] = y;
        }
    }

    int t = 0;
    for(int j = 0; j < rows; j++) {
        for(int i = 0; i < cols; i++) {
            const int v00 = j * (cols + 1) + i;
            const int v10 = v00 + 1;
            const int v01 = v00 + (cols + 1);
            const int v11 = v01 + 1;
            int tri[2][3];

            if((i + j) & 1) {
                tri[0][0] = v00; tri[0][1] = v10; tri[0][2] = v11;
                tri[1][0] = v00; tri[1][1] = v11; tri[1][2] = v01;
            }
            else {
                tri[0][0] = v00; tri[0][1] = v10; tri[0][2] = v01;
                tri[1][0] = v10; tri[1][1] = v11; tri[1][2] = v01;
            }

            for(int k = 0; k < 2; k++, t++) {
                sh_frag_t *f = &s->frag[t];
                double cx = 0.0, cy = 0.0, rad = 0.0;

                for(int v = 0; v < 3; v++) {
                    f->hx[v] = s->gx[tri[k][v]];
                    f->hy[v] = s->gy[tri[k][v]];
                    cx += f->hx[v];
                    cy += f->hy[v];
                }
                cx /= 3.0;
                cy /= 3.0;
                for(int v = 0; v < 3; v++) {
                    const double dx = f->hx[v] - cx;
                    const double dy = f->hy[v] - cy;
                    const double r = sqrt(dx * dx + dy * dy);
                    if(r > rad)
                        rad = r;
                }

                f->cx = cx;
                f->cy = cy;
                f->x = cx;
                f->y = cy;
                f->vx = 0.0;
                f->vy = 0.0;
                f->ax = 0.0;
                f->ay = 0.0;
                f->ang = 0.0;
                f->radius = rad > 1.0 ? rad : 1.0;
                f->spin = ((sh_rand(s) & 1) ? 1.0 : -1.0) * (0.5 + sh_unit(s));
            }
        }
    }

    /* initial partners: distinct and never self, then randomized */
    for(int i = 0; i < n; i++) {
        sh_frag_t *f = &s->frag[i];
        for(int k = 0; k < s->kn; k++)
            f->nb[k] = (i + 1 + k) % n;
        for(int k = 0; k < s->kn; k++) {
            const int c = (int)(sh_rand(s) % (uint32_t) n);
            int dup = (c == i);
            for(int m = 0; m < s->kn && !dup; m++)
                dup = (f->nb[m] == c);
            if(!dup)
                f->nb[k] = c;
        }
    }

    s->ready = 1;
    return 1;
}

static void sh_reset_frag(sh_frag_t *f)
{
    f->x = f->cx;
    f->y = f->cy;
    f->vx = 0.0;
    f->vy = 0.0;
    f->ang = 0.0;
}

/* one simulation step, called once per rendered frame */
static void sh_step(shatter_t *s, const int *args)
{
    const int n = s->n;
    const int kn = s->kn;
    const double w = (double) s->w;
    const double h = (double) s->h;
    const double diag = sqrt(w * w + h * h);
    const double cw = w / (double) s->cols;
    const double ch = h / (double) s->rows;

    const double home_n  = sh_clampi(args[P_HOME], 0, 100) / 100.0;
    const double rest_n  = sh_clampi(args[P_REST], 0, 100) / 100.0;
    const double fric_n  = sh_clampi(args[P_FRICTION], 0, 100) / 100.0;
    const double speed_n = sh_clampi(args[P_SPEED], 1, 100) / 100.0;
    const double rot_n   = sh_clampi(args[P_ROTATE], 0, 100) / 100.0;
    const int explode    = sh_clampi(args[P_EXPLODE], 0, 100);

    const double kh = 0.12 * home_n * home_n + 0.03 * home_n;
    const double r0 = rest_n * 0.25 * (w < h ? w : h);
    const double r0sq = r0 * r0;
    const double keep = 1.0 - (fric_n * 0.25 + 0.10 * home_n);
    const double vmax = 0.5 + speed_n * 0.04 * diag;
    const double amax = vmax * 0.35;
    double low = 1.0 - home_n * 4.0;
    if(low < 0.0)
        low = 0.0;
    const double vmin = vmax * 0.06 * low * low;
    const double sep = 0.42 * (cw < ch ? cw : ch);
    const double sep2 = sep * sep;
    const double ks = 0.25;
    const double relax = 0.03 + 0.20 * home_n;
    const double mx = 0.25 * w;
    const double my = 0.25 * h;

    /* forces and partner refinement */
    for(int i = 0; i < n; i++) {
        sh_frag_t *f = &s->frag[i];
        double ax = 0.0, ay = 0.0;
        const double dx = f->x - f->cx;
        const double dy = f->y - f->cy;
        const double r2 = dx * dx + dy * dy;

        if(kh > 0.0) {
            ax -= kh * dx;
            ay -= kh * dy;
            if(r0 > 0.0) {
                if(r2 > 0.25) {
                    const double q = kh * r0sq / r2;
                    ax += q * dx;
                    ay += q * dy;
                }
                else {
                    const double a = sh_unit(s) * 2.0 * M_PI;
                    ax += kh * r0 * cos(a);
                    ay += kh * r0 * sin(a);
                }
            }
        }

        int worst = 0;
        double worst_d2 = -1.0;

        for(int k = 0; k < kn; k++) {
            const sh_frag_t *o = &s->frag[f->nb[k]];
            const double ddx = f->x - o->x;
            const double ddy = f->y - o->y;
            const double d2 = ddx * ddx + ddy * ddy;

            if(d2 > worst_d2) {
                worst_d2 = d2;
                worst = k;
            }

            /* never push closer than the pair sits at home, so the
               assembled frame is an equilibrium */
            const double hdx = f->cx - o->cx;
            const double hdy = f->cy - o->cy;
            const double hd2 = hdx * hdx + hdy * hdy;
            const double tgt2 = hd2 < sep2 ? hd2 : sep2;

            if(d2 < tgt2) {
                if(d2 > 1e-6) {
                    const double d = sqrt(d2);
                    const double p = ks * (sqrt(tgt2) - d) / d;
                    ax += p * ddx;
                    ay += p * ddy;
                }
                else {
                    const double a = sh_unit(s) * 2.0 * M_PI;
                    ax += ks * sqrt(tgt2) * cos(a);
                    ay += ks * sqrt(tgt2) * sin(a);
                }
            }
        }

        if(kn > 0) {
            const uint32_t r = sh_rand(s);
            int cand;

            if(r & 1u) {
                cand = (int)((r >> 1) % (uint32_t) n);
            }
            else {
                const int via = f->nb[(r >> 1) % (uint32_t) kn];
                cand = s->frag[via].nb[(r >> 9) % (uint32_t) kn];
            }

            int dup = (cand == i);
            for(int k = 0; k < kn && !dup; k++)
                dup = (f->nb[k] == cand);

            if(!dup) {
                const double ddx = f->x - s->frag[cand].x;
                const double ddy = f->y - s->frag[cand].y;
                if(ddx * ddx + ddy * ddy < worst_d2)
                    f->nb[worst] = cand;
            }
        }

        const double a2 = ax * ax + ay * ay;
        if(a2 > amax * amax) {
            const double sc = amax / sqrt(a2);
            ax *= sc;
            ay *= sc;
        }

        f->ax = ax;
        f->ay = ay;
    }

    /* explode impulse on every rise of the explode parameter */
    const int delta = explode - s->prev_explode;
    s->prev_explode = explode;
    const double imp = delta > 0 ? ((double) delta / 100.0) * vmax * 1.2 : 0.0;
    const double half_diag = 0.5 * diag;

    /* integrate */
    for(int i = 0; i < n; i++) {
        sh_frag_t *f = &s->frag[i];

        f->vx += f->ax;
        f->vy += f->ay;

        if(imp > 0.0) {
            const double ex = f->x - 0.5 * w;
            const double ey = f->y - 0.5 * h;
            const double er = sqrt(ex * ex + ey * ey);
            double ux, uy;

            if(er > 1e-3) {
                ux = ex / er;
                uy = ey / er;
            }
            else {
                const double a = sh_unit(s) * 2.0 * M_PI;
                ux = cos(a);
                uy = sin(a);
            }

            const double ja = sh_sym(s) * 0.35;
            const double cj = cos(ja);
            const double sj = sin(ja);
            const double rx = ux * cj - uy * sj;
            const double ry = ux * sj + uy * cj;
            double rf = er / half_diag;
            if(rf > 1.0)
                rf = 1.0;
            const double m = imp * (0.35 + 0.65 * rf) * (0.7 + 0.6 * sh_unit(s));

            f->vx += m * rx;
            f->vy += m * ry;
        }

        f->vx *= keep;
        f->vy *= keep;

        double sp = sqrt(f->vx * f->vx + f->vy * f->vy);

        if(sp > vmax) {
            const double sc = vmax / sp;
            f->vx *= sc;
            f->vy *= sc;
            sp = vmax;
        }
        else if(vmin > 0.0 && sp < vmin) {
            if(sp < 1e-6) {
                const double a = sh_unit(s) * 2.0 * M_PI;
                f->vx = vmin * cos(a);
                f->vy = vmin * sin(a);
            }
            else {
                const double a = sh_sym(s) * 0.15;
                const double c = cos(a);
                const double sn = sin(a);
                const double nx = (f->vx * c - f->vy * sn) / sp;
                const double ny = (f->vx * sn + f->vy * c) / sp;
                f->vx = nx * vmin;
                f->vy = ny * vmin;
            }
            sp = vmin;
        }

        f->x += f->vx;
        f->y += f->vy;

        if(f->x < -mx)    { f->x = -mx;    f->vx =  fabs(f->vx); }
        if(f->x > w + mx) { f->x = w + mx; f->vx = -fabs(f->vx); }
        if(f->y < -my)    { f->y = -my;    f->vy =  fabs(f->vy); }
        if(f->y > h + my) { f->y = h + my; f->vy = -fabs(f->vy); }

        if(rot_n > 0.0)
            f->ang += rot_n * f->spin * sp / f->radius * 0.5;

        if(f->ang != 0.0) {
            f->ang = remainder(f->ang, 2.0 * M_PI);
            f->ang -= f->ang * relax;
            if(fabs(f->ang) < 1e-4 && (rot_n == 0.0 || sp < 1e-3))
                f->ang = 0.0;
        }

        if(r0 == 0.0 && kh > 0.0 && vmin == 0.0) {
            const double dx = f->x - f->cx;
            const double dy = f->y - f->cy;
            if(dx * dx + dy * dy < 1e-3 && f->vx * f->vx + f->vy * f->vy < 1e-3) {
                f->x = f->cx;
                f->y = f->cy;
                f->vx = 0.0;
                f->vy = 0.0;
            }
        }

        if(!isfinite(f->x) || !isfinite(f->y) || !isfinite(f->vx) ||
           !isfinite(f->vy) || !isfinite(f->ang))
            sh_reset_frag(f);
    }
}

static int sh_cmp(const void *a, const void *b)
{
    const sh_sort_t *x = (const sh_sort_t *) a;
    const sh_sort_t *y = (const sh_sort_t *) b;
    if(x->key < y->key) return -1;
    if(x->key > y->key) return 1;
    return (x->idx > y->idx) - (x->idx < y->idx);
}

/* place every fragment, compute its inverse texture map and painter's order */
static void sh_build_draw(shatter_t *s)
{
    const int n = s->n;
    const double w = (double) s->w;
    const double h = (double) s->h;

    for(int i = 0; i < n; i++) {
        const sh_frag_t *f = &s->frag[i];
        const double dx = f->x - f->cx;
        const double dy = f->y - f->cy;
        s->sorted[i].key = dx * dx + dy * dy;
        s->sorted[i].idx = i;
    }

    qsort(s->sorted, (size_t) n, sizeof(sh_sort_t), sh_cmp);

    for(int i = 0; i < n; i++) {
        const sh_frag_t *f = &s->frag[i];
        sh_draw_t *d = &s->draw[i];

        if(f->ang == 0.0) {
            const double ox = f->x - f->cx;
            const double oy = f->y - f->cy;
            for(int k = 0; k < 3; k++) {
                d->x[k] = f->hx[k] + ox;
                d->y[k] = f->hy[k] + oy;
            }
            d->m00 = 1.0; d->m01 = 0.0;
            d->m10 = 0.0; d->m11 = 1.0;
            d->tx = -ox;
            d->ty = -oy;
            d->ident = 1;
        }
        else {
            const double c = cos(f->ang);
            const double sn = sin(f->ang);
            for(int k = 0; k < 3; k++) {
                const double ex = f->hx[k] - f->cx;
                const double ey = f->hy[k] - f->cy;
                d->x[k] = f->x + c * ex - sn * ey;
                d->y[k] = f->y + sn * ex + c * ey;
            }
            /* src = C + R(-a) * (dst - P) */
            d->m00 = c;   d->m01 = sn;
            d->m10 = -sn; d->m11 = c;
            d->tx = f->cx - (c * f->x + sn * f->y);
            d->ty = f->cy - (-sn * f->x + c * f->y);
            d->ident = 0;
        }

        double xmin = d->x[0], xmax = d->x[0];
        double ymin = d->y[0], ymax = d->y[0];
        for(int k = 1; k < 3; k++) {
            if(d->x[k] < xmin) xmin = d->x[k];
            if(d->x[k] > xmax) xmax = d->x[k];
            if(d->y[k] < ymin) ymin = d->y[k];
            if(d->y[k] > ymax) ymax = d->y[k];
        }
        d->ymin = ymin;
        d->ymax = ymax;

        const double area2 = (d->x[1] - d->x[0]) * (d->y[2] - d->y[0]) -
                             (d->x[2] - d->x[0]) * (d->y[1] - d->y[0]);

        d->skip = !(fabs(area2) >= 1.0) ||
                  xmax <= 0.0 || xmin >= w || ymax <= 0.0 || ymin >= h ||
                  !isfinite(d->tx) || !isfinite(d->ty);
    }
}

/* rasterize one fragment into rows [row0,row1) of up to three planes of
   equal size. fx,fy scale luma coordinates to plane coordinates. Pixels whose
   centre lies inside the triangle are covered; spans are half-open on the
   right and rows half-open at the bottom, and every edge is evaluated from
   its endpoints in canonical order, so triangles sharing an edge tile
   without gaps or overlap. */
static void sh_raster_tri(const sh_draw_t *d,
                          uint8_t *const *dst,
                          const uint8_t *const *src,
                          const int np,
                          const int pw,
                          const int ph,
                          const double fx,
                          const double fy,
                          const int row0,
                          const int row1)
{
    double X[3], Y[3];
    for(int k = 0; k < 3; k++) {
        X[k] = d->x[k] * fx;
        Y[k] = d->y[k] * fy;
    }

    const double ymin = d->ymin * fy;
    const double ymax = d->ymax * fy;
    int ys = (int) ceil(ymin - 0.5);
    int ye = (int) ceil(ymax - 0.5);
    if(ys < row0) ys = row0;
    if(ye > row1) ye = row1;
    if(ys >= ye)
        return;

    double exa[3], eya[3], eyb[3], esl[3];
    int ne = 0;
    for(int k = 0; k < 3; k++) {
        const int b = (k + 1) % 3;
        double xa = X[k], ya = Y[k], xb = X[b], yb = Y[b];
        if(ya > yb || (ya == yb && xa > xb)) {
            double t;
            t = xa; xa = xb; xb = t;
            t = ya; ya = yb; yb = t;
        }
        if(ya == yb)
            continue;
        exa[ne] = xa;
        eya[ne] = ya;
        eyb[ne] = yb;
        esl[ne] = (xb - xa) / (yb - ya);
        ne++;
    }
    if(ne < 2)
        return;

    const double m00 = d->m00;
    const double m01 = d->m01 * fx / fy;
    const double m10 = d->m10 * fy / fx;
    const double m11 = d->m11;
    const double tx = d->tx * fx;
    const double ty = d->ty * fy;

    int copy = 0, itx = 0, ity = 0;
    if(d->ident && fabs(tx) < 1e7 && fabs(ty) < 1e7) {
        itx = (int) tx;
        ity = (int) ty;
        copy = ((double) itx == tx && (double) ity == ty);
    }

    const int32_t du = (int32_t) lrint(m00 * 65536.0);
    const int32_t dv = (int32_t) lrint(m10 * 65536.0);
    const int pw1 = pw - 1;
    const int ph1 = ph - 1;

    for(int y = ys; y < ye; y++) {
        const double yc = (double) y + 0.5;
        double xl = 0.0, xr = 0.0;
        int found = 0;

        for(int e = 0; e < ne; e++) {
            if(eya[e] <= yc && yc < eyb[e]) {
                const double xe = exa[e] + (yc - eya[e]) * esl[e];
                if(found == 0) {
                    xl = xe;
                    xr = xe;
                }
                else {
                    if(xe < xl) xl = xe;
                    if(xe > xr) xr = xe;
                }
                found++;
            }
        }
        if(found < 2)
            continue;

        int xs = (int) ceil(xl - 0.5);
        int xe = (int) ceil(xr - 0.5);
        if(xs < 0) xs = 0;
        if(xe > pw) xe = pw;
        if(xs >= xe)
            continue;

        const size_t drow = (size_t) y * (size_t) pw;

        if(copy) {
            const int sy = y + ity;
            const int sx = xs + itx;
            if(sy >= 0 && sy < ph && sx >= 0 && sx + (xe - xs) <= pw) {
                const size_t srow = (size_t) sy * (size_t) pw + (size_t) sx;
                for(int p = 0; p < np; p++)
                    memcpy(dst[p] + drow + xs, src[p] + srow, (size_t)(xe - xs));
                continue;
            }
        }

        const double xc = (double) xs + 0.5;
        double su = m00 * xc + m01 * yc + tx - 0.5;
        double sv = m10 * xc + m11 * yc + ty - 0.5;
        if(su < -4.0) su = -4.0;
        if(su > (double) pw + 4.0) su = (double) pw + 4.0;
        if(sv < -4.0) sv = -4.0;
        if(sv > (double) ph + 4.0) sv = (double) ph + 4.0;

        int32_t u = (int32_t) lrint(su * 65536.0);
        int32_t v = (int32_t) lrint(sv * 65536.0);

        for(int x = xs; x < xe; x++, u += du, v += dv) {
            int ix = u >> 16;
            int iy = v >> 16;
            const int fu = (u >> 8) & 0xff;
            const int fv = (v >> 8) & 0xff;
            int ix1 = ix + 1;
            int iy1 = iy + 1;

            if(ix < 0) ix = 0; else if(ix > pw1) ix = pw1;
            if(ix1 < 0) ix1 = 0; else if(ix1 > pw1) ix1 = pw1;
            if(iy < 0) iy = 0; else if(iy > ph1) iy = ph1;
            if(iy1 < 0) iy1 = 0; else if(iy1 > ph1) iy1 = ph1;

            const size_t o0 = (size_t) iy * (size_t) pw;
            const size_t o1 = (size_t) iy1 * (size_t) pw;
            const int w00 = (256 - fu) * (256 - fv);
            const int w01 = fu * (256 - fv);
            const int w10 = (256 - fu) * fv;
            const int w11 = fu * fv;

            for(int p = 0; p < np; p++) {
                const uint8_t *sp = src[p];
                const int val = sp[o0 + ix] * w00 + sp[o0 + ix1] * w01 +
                                sp[o1 + ix] * w10 + sp[o1 + ix1] * w11;
                dst[p][drow + x] = (uint8_t)((val + 32768) >> 16);
            }
        }
    }
}

static void sh_raster_strip(const shatter_t *s,
                            uint8_t *const *dst,
                            const uint8_t *const *src,
                            const int np,
                            const int pw,
                            const int ph,
                            const double fx,
                            const double fy,
                            const int row0,
                            const int row1)
{
    const double lo = (double) row0 - 1.0;
    const double hi = (double) row1 + 1.0;

    for(int i = 0; i < s->n; i++) {
        const sh_draw_t *d = &s->draw[s->sorted[i].idx];
        if(d->skip)
            continue;
        if(d->ymax * fy < lo || d->ymin * fy > hi)
            continue;
        sh_raster_tri(d, dst, src, np, pw, ph, fx, fy, row0, row1);
    }
}

static int sh_uv_dims(const VJFrame *frame, int *uvw, int *uvh)
{
    int cw = frame->uv_width;
    int ch = frame->uv_height;

    if(cw <= 0 || ch <= 0 || cw > frame->width || ch > frame->height) {
        if(frame->ssm) {
            cw = frame->width;
            ch = frame->height;
        }
        else {
            return 0;
        }
    }
    *uvw = cw;
    *uvh = ch;
    return 1;
}

/* runs inside omp single: geometry, buffers, rebuild on grid/seed change */
static int sh_prepare(shatter_t *s, int w, int h, int uvw, int uvh,
                      const int *args, int need_src, int bg)
{
    if(w < 4 || h < 4)
        return 0;

    const size_t need = (size_t) w * (size_t) h + 2 * (size_t) uvw * (size_t) uvh;

    if(w != s->w || h != s->h || uvw != s->uvw || uvh != s->uvh) {
        s->w = w;
        s->h = h;
        s->uvw = uvw;
        s->uvh = uvh;
        s->ready = 0;
        s->wrote_prev = 0;
    }

    if(need_src && need > s->src_cap) {
        free(s->src);
        s->src = (uint8_t *) vj_malloc(need);
        s->src_cap = s->src ? need : 0;
        if(!s->src)
            return 0;
    }

    if(bg == SH_BG_TRAILS && need > s->prev_cap) {
        free(s->prev);
        s->prev = (uint8_t *) vj_malloc(need);
        s->prev_cap = s->prev ? need : 0;
        s->wrote_prev = 0;
    }

    s->prev_valid = (bg == SH_BG_TRAILS && s->wrote_prev);
    s->wrote_prev = (bg == SH_BG_TRAILS && s->prev != NULL);

    const int grid = args[P_GRID];
    const int seed = args[P_SEED];

    if(!s->ready || grid != s->grid_param || seed != s->seed) {
        if(!sh_build(s, grid, seed))
            return 0;
    }

    return 1;
}

static inline void sh_dim_row(uint8_t *row, int len, int base)
{
    for(int x = 0; x < len; x++)
        row[x] = (uint8_t)(base + (((int) row[x] - base) * SH_DIM >> 8));
}

/* shared body; all threads of the team call this. tex == NULL renders the
   fragments from a copy of frame itself, else from tex (mixer). */
static void sh_process(shatter_t *s, VJFrame *frame, VJFrame *tex, int *args)
{
    const int w = frame->width;
    const int h = frame->height;
    int uvw = 0, uvh = 0;

    if(!sh_uv_dims(frame, &uvw, &uvh))
        return;

    if(tex) {
        int tuvw = 0, tuvh = 0;
        if(tex->width != w || tex->height != h ||
           !sh_uv_dims(tex, &tuvw, &tuvh) || tuvw != uvw || tuvh != uvh)
            return;
    }

    const int bg = sh_clampi(args[P_BG], 0, 2);
    const int same = (uvw == w && uvh == h);
    const size_t len = (size_t) w * (size_t) h;
    const size_t uvlen = (size_t) uvw * (size_t) uvh;

#pragma omp single
    {
        s->ok = sh_prepare(s, w, h, uvw, uvh, args, tex == NULL, bg);
        if(s->ok) {
            sh_step(s, args);
            sh_build_draw(s);
        }
    }

    if(!s->ok) {
        /* s->ok was published by the single; keep the team together so no
           thread can reach the next single while another still reads it */
#pragma omp barrier
        return;
    }

    uint8_t *Y = frame->data[0];
    uint8_t *U = frame->data[1];
    uint8_t *V = frame->data[2];
    uint8_t *srcbuf = s->src;
    uint8_t *prev = s->prev;
    const int use_prev = s->prev_valid;
    const int write_prev = s->wrote_prev;
    const int ylo = pixel_Y_lo_;

    /* keep the texture, then lay down the background */
#pragma omp for schedule(static)
    for(int y = 0; y < h; y++) {
        uint8_t *row = Y + (size_t) y * w;
        if(!tex)
            memcpy(srcbuf + (size_t) y * w, row, (size_t) w);

        if(bg == SH_BG_TRAILS && use_prev)
            memcpy(row, prev + (size_t) y * w, (size_t) w);
        else if(bg == SH_BG_BLACK && !tex)
            memset(row, ylo, (size_t) w);
        else if(bg != SH_BG_BLACK)
            sh_dim_row(row, w, ylo);
    }

#pragma omp for schedule(static)
    for(int y = 0; y < uvh; y++) {
        const size_t off = (size_t) y * uvw;
        uint8_t *ru = U + off;
        uint8_t *rv = V + off;
        if(!tex) {
            memcpy(srcbuf + len + off, ru, (size_t) uvw);
            memcpy(srcbuf + len + uvlen + off, rv, (size_t) uvw);
        }

        if(bg == SH_BG_TRAILS && use_prev) {
            memcpy(ru, prev + len + off, (size_t) uvw);
            memcpy(rv, prev + len + uvlen + off, (size_t) uvw);
        }
        else if(bg == SH_BG_BLACK && !tex) {
            memset(ru, 128, (size_t) uvw);
            memset(rv, 128, (size_t) uvw);
        }
        else if(bg != SH_BG_BLACK) {
            sh_dim_row(ru, uvw, 128);
            sh_dim_row(rv, uvw, 128);
        }
    }

    uint8_t *dstp[3] = { Y, U, V };
    const uint8_t *srcp[3];
    if(tex) {
        srcp[0] = tex->data[0];
        srcp[1] = tex->data[1];
        srcp[2] = tex->data[2];
    }
    else {
        srcp[0] = srcbuf;
        srcp[1] = srcbuf + len;
        srcp[2] = srcbuf + len + uvlen;
    }

    const int nstrip = (h + SH_STRIP - 1) / SH_STRIP;

#pragma omp for schedule(dynamic, 1)
    for(int st = 0; st < nstrip; st++) {
        const int r0 = st * SH_STRIP;
        const int r1 = r0 + SH_STRIP < h ? r0 + SH_STRIP : h;
        sh_raster_strip(s, dstp, srcp, same ? 3 : 1, w, h, 1.0, 1.0, r0, r1);
    }

    if(!same) {
        const int nstrip_c = (uvh + SH_STRIP - 1) / SH_STRIP;
        const double fx = (double) uvw / (double) w;
        const double fy = (double) uvh / (double) h;

#pragma omp for schedule(dynamic, 1)
        for(int st = 0; st < nstrip_c; st++) {
            const int r0 = st * SH_STRIP;
            const int r1 = r0 + SH_STRIP < uvh ? r0 + SH_STRIP : uvh;
            sh_raster_strip(s, dstp + 1, srcp + 1, 2, uvw, uvh, fx, fy, r0, r1);
        }
    }

    if(write_prev) {
#pragma omp for schedule(static)
        for(int y = 0; y < h; y++)
            memcpy(prev + (size_t) y * w, Y + (size_t) y * w, (size_t) w);

#pragma omp for schedule(static)
        for(int y = 0; y < uvh; y++) {
            const size_t off = (size_t) y * uvw;
            memcpy(prev + len + off, U + off, (size_t) uvw);
            memcpy(prev + len + uvlen + off, V + off, (size_t) uvw);
        }
    }
}

void shatter_apply(void *ptr, VJFrame *frame, int *args)
{
    sh_process((shatter_t *) ptr, frame, NULL, args);
}

void shattermix_apply(void *ptr, VJFrame *frame, VJFrame *frame2, int *args)
{
    sh_process((shatter_t *) ptr, frame, frame2, args);
}
