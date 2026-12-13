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
#ifndef VJ_SLOWMOTION_H
#define VJ_SLOWMOTION_H

#include <stdint.h>

/*
 * In-between frames for slow motion (frame repeat).
 *
 * A sample slowed by frame repeat N shows every source pair (p0, p1) as N
 * output frames at the phases n/N, n = 0 .. N-1; phase 0 is p0 itself and
 * the next pair opens with p1. The phase is passed in 1/256 steps
 * (phase_q8 = 256 * n / N).
 *
 * vj_slowmo_crossfade   opacity crossfade, the Blend mode.
 * vj_slowmo_estimate    motion estimation, once per pair: block matching on
 *                       a downscaled luma plane (about 480x270 for 1080p),
 *                       8x8 blocks, bilateral (vectors anchored halfway
 *                       between p0 and p1), predictive search from the left
 *                       neighbour, the previous pair's vectors and zero,
 *                       a second pass over the four neighbours, sub-pixel
 *                       refinement. Each block gets a confidence from its
 *                       match cost and from how far its vector departs
 *                       from its neighbours; a pair whose blocks mostly fail,
 *                       or whose brightness jumps, is a cut.
 * vj_slowmo_render      one in-between frame: the vectors are moved to the
 *                       phase, interpolated between block centres and p0 is
 *                       sampled at x - t*v, p1 at x + (1-t)*v (bilinear,
 *                       1/16 pixel), blended by t. Where the confidence is
 *                       low the output fades smoothly to the crossfade; a
 *                       cut is a crossfade.
 *
 * Planes are packed (stride = width), 8 bit: Y, then two chroma planes of
 * (width >> shift_h) x (height >> shift_v).
 *
 * OpenMP: estimate, render and crossfade use only orphaned worksharing
 * (omp for / omp single). Call them from every thread of a team, or from a
 * single thread outside any parallel region (they then run serially).
 * vj_slowmo_new, _configure, _new_pair, _reset and _free are called outside
 * a team. The state holds no global data; one state per pair of buffers.
 */

typedef struct vj_slowmo vj_slowmo_t;

typedef struct {
    int estimated;      /* vectors match the current pair */
    int cut;            /* the pair renders as a crossfade */
    int scale;          /* luma downscale factor used for the search */
    int blocks_x;
    int blocks_y;
    float confidence;   /* mean block confidence, 0..1 */
    float motion;       /* mean vector length in luma pixels */
} vj_slowmo_info_t;

vj_slowmo_t *vj_slowmo_new(void);
void vj_slowmo_free(vj_slowmo_t *s);

/* frame geometry; allocates only when it changes. 0 on failure (the state
   is then unusable until a configure succeeds) */
int vj_slowmo_configure(vj_slowmo_t *s, int width, int height,
                        int shift_h, int shift_v);

/* p0 / p1 now hold another pair: estimate again before rendering */
void vj_slowmo_new_pair(vj_slowmo_t *s);
/* also forget the previous pair's vectors (seek, other sample) */
void vj_slowmo_reset(vj_slowmo_t *s);
int vj_slowmo_estimated(const vj_slowmo_t *s);

void vj_slowmo_estimate(vj_slowmo_t *s, uint8_t *const p0[3],
                        uint8_t *const p1[3]);
void vj_slowmo_render(vj_slowmo_t *s, uint8_t *const p0[3],
                      uint8_t *const p1[3], uint8_t *const dst[3],
                      int phase_q8);

void vj_slowmo_crossfade(uint8_t *const p0[3], uint8_t *const p1[3],
                         uint8_t *const dst[3], int len, int uv_len,
                         int phase_q8);

void vj_slowmo_get_info(const vj_slowmo_t *s, vj_slowmo_info_t *info);

#endif
