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
#ifndef VJ_AUDIO_DYNAMICS_H
#define VJ_AUDIO_DYNAMICS_H

#include <stdint.h>

/*
 * Master dynamics: the last stage of the output, after the master volume.
 *
 *  0  hard clip: samples past full scale are clipped (the 16-bit output
 *     cannot hold them);
 *  1  soft clip: below the knee, 2 dB under the ceiling, the signal passes
 *     unchanged; above it the level bends smoothly (tanh) towards the
 *     ceiling, which it never reaches. No latency;
 *  2  soft clip and limiter: a soft clipper rounds peaks off above the
 *     ceiling (towards VJ_AUDIO_DYN_CLIP_HEADROOM_DB over it), then a
 *     look-ahead peak limiter, linked stereo, brings what remains above
 *     the ceiling down to it. A sample is never output above the ceiling;
 *     the gain drops ahead of a peak over the look-ahead time and recovers
 *     with the release time. The clipper takes short transients, so the
 *     limiter ducks less around them. Delays the output by the look-ahead
 *     (VJ_AUDIO_DYN_LOOKAHEAD_MS).
 *
 * The ceiling is in 0.1 dBFS (-120..0), the release in ms (10..2000). The
 * parameters are set lock free from any thread; the output thread follows
 * a ceiling or volume change with a short ramp and crossfades a mode
 * change over VJ_AUDIO_DYN_MODE_FADE_MS.
 */

#define VJ_AUDIO_DYN_MODE_HARD_CLIP 0
#define VJ_AUDIO_DYN_MODE_SOFT_CLIP 1
#define VJ_AUDIO_DYN_MODE_LIMITER   2

#define VJ_AUDIO_DYN_DEFAULT_MODE    VJ_AUDIO_DYN_MODE_SOFT_CLIP
#define VJ_AUDIO_DYN_DEFAULT_CEILING (-10)
#define VJ_AUDIO_DYN_DEFAULT_RELEASE 120

#define VJ_AUDIO_DYN_CEILING_MIN (-120)
#define VJ_AUDIO_DYN_CEILING_MAX 0
#define VJ_AUDIO_DYN_RELEASE_MIN 10
#define VJ_AUDIO_DYN_RELEASE_MAX 2000

#define VJ_AUDIO_DYN_LOOKAHEAD_MS 3
#define VJ_AUDIO_DYN_MODE_FADE_MS 20
/* mode 1: soft clip knee below the ceiling, dB */
#define VJ_AUDIO_DYN_SOFT_KNEE_DB 2.0
/* mode 2: the clipper ahead of the limiter bends from the ceiling towards
   this much above it, dB */
#define VJ_AUDIO_DYN_CLIP_HEADROOM_DB 2.0

/* parameters, clamped; any thread */
void vj_audio_dyn_set(int mode, int ceiling, int release);
void vj_audio_dyn_get(int *mode, int *ceiling, int *release);

/* largest gain reduction applied since the previous call, 0.1 dB */
int  vj_audio_dyn_take_gain_reduction(void);

/* output delay of the stage: the look-ahead while the limiter runs, else 0 */
double vj_audio_dyn_latency_s(void);

/*
 * Output thread. Processes `frames` interleaved 16-bit frames from `in`
 * into `out` (may be the same buffer), applying volume_pct (0..100) first.
 * The state advances only on vj_audio_dyn_commit(): a block that could
 * not be written is processed again from the same state on the retry.
 * Returns 0 when the format is not handled (out is then a copy of in).
 */
int  vj_audio_dyn_process_s16(const int16_t *in,
                              int16_t *out,
                              int frames,
                              int channels,
                              int rate,
                              int volume_pct);
void vj_audio_dyn_commit(void);
void vj_audio_dyn_reset(void);
/* output thread: the output does not pass the stage (no latency); the
   next processed block starts from a fresh state */
void vj_audio_dyn_bypass(void);

#endif
