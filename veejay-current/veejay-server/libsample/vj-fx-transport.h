/* veejay - Linux VeeJay
 *           (C) 2002-2026 Niels Elburg <nwelburg@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307 USA.
 */
#ifndef VJ_FX_TRANSPORT_H
#define VJ_FX_TRANSPORT_H

#include <stdint.h>
#include <libxml/parser.h>

/*
 * FX timeline transport.
 *
 * Every sample and stream owns one.  Its cursor is the frame position at
 * which the FX chain (parameter keyframes, chain fade curve) is evaluated.
 * In LOCKED mode the cursor is the sample transport position; every other
 * mode moves the cursor on its own, once per rendered video frame.
 */

#define VJ_FX_TRANSPORT_LOCKED          0 /* cursor = sample position */
#define VJ_FX_TRANSPORT_FREE_RUN        1 /* own speed and direction */
#define VJ_FX_TRANSPORT_PING_PONG       2 /* direction flips at each sample loop edge */
#define VJ_FX_TRANSPORT_RANDOM_STEP     3 /* jumps on sample loop edge or every N frames */
#define VJ_FX_TRANSPORT_DRIFT           4 /* sample speed x FX speed */
#define VJ_FX_TRANSPORT_BEAT_NUDGED     5 /* follows sample, kick/snare/bass push forward */
#define VJ_FX_TRANSPORT_ELASTIC         6 /* damped spring toward sample position + lag */
#define VJ_FX_TRANSPORT_MODES           7

#define VJ_FX_TRANSPORT_LOOP_ONCE       0 /* stop at the loop edge */
#define VJ_FX_TRANSPORT_LOOP_NORMAL     1 /* wrap around */
#define VJ_FX_TRANSPORT_LOOP_BOUNCE     2 /* reverse at the loop edge */
#define VJ_FX_TRANSPORT_LOOP_TYPES      3

/* properties for VIMS_FX_TRANSPORT */
#define VJ_FX_TRANSPORT_PROP_MODE       0
#define VJ_FX_TRANSPORT_PROP_LOOPTYPE   1
#define VJ_FX_TRANSPORT_PROP_SPEED      2 /* percent, 0..1000 */
#define VJ_FX_TRANSPORT_PROP_DIRECTION  3 /* 1 or -1 */
#define VJ_FX_TRANSPORT_PROP_REPEAT     4 /* frame repeat, 0..100 */
#define VJ_FX_TRANSPORT_PROP_LOOP_IN    5 /* frame, -1 = sample start */
#define VJ_FX_TRANSPORT_PROP_LOOP_OUT   6 /* frame, -1 = sample end */
#define VJ_FX_TRANSPORT_PROP_STEP       7 /* random step every N frames, 0 = loop edge only */
#define VJ_FX_TRANSPORT_PROP_NUDGE      8 /* beat nudge in frames, 0..250 */
#define VJ_FX_TRANSPORT_PROP_CURSOR     9 /* seek the cursor */
#define VJ_FX_TRANSPORT_PROP_RESET     10 /* cursor back to the loop start */
#define VJ_FX_TRANSPORT_PROP_STIFFNESS 11 /* elastic spring stiffness, 1..1000 (1/1000 per frame) */
#define VJ_FX_TRANSPORT_PROP_DAMPING   12 /* elastic damping, 0..1000 (1/1000 per frame) */
#define VJ_FX_TRANSPORT_PROP_LAG       13 /* elastic rest offset in frames, -1000..1000 */
#define VJ_FX_TRANSPORT_PROPS          14

#define VJ_FX_TRANSPORT_SPEED_DEFAULT  100
#define VJ_FX_TRANSPORT_SPEED_MAX     1000
#define VJ_FX_TRANSPORT_REPEAT_MAX     100
#define VJ_FX_TRANSPORT_STEP_MAX     10000
#define VJ_FX_TRANSPORT_NUDGE_DEFAULT    4
#define VJ_FX_TRANSPORT_NUDGE_MAX      250
#define VJ_FX_TRANSPORT_STIFFNESS_DEFAULT 80
#define VJ_FX_TRANSPORT_STIFFNESS_MAX   1000
#define VJ_FX_TRANSPORT_DAMPING_DEFAULT 300
#define VJ_FX_TRANSPORT_DAMPING_MAX     1000
#define VJ_FX_TRANSPORT_LAG_MAX         1000

typedef struct {
    int mode;
    int looptype;
    int speed;
    int direction;
    int repeat;
    int loop_in;
    int loop_out;
    int step;
    int nudge;
    int stiffness;
    int damping;
    int lag;

    /* runtime */
    double cursor;
    int primed;
    int repeat_left;
    int step_left;
    int edges_seen;
    int edges_valid;
    long long last_tick;
    int tick_valid;
    float kick_prev;
    float snare_prev;
    double velocity;
    long long prev_sample_frame;
    int prev_sample_valid;
    uint32_t rng;
} vj_fx_transport_t;

typedef struct {
    long long sample_frame;  /* sample transport position */
    long long range_start;   /* first frame of the sample / stream */
    long long range_end;     /* last frame of the sample / stream */
    long long master_tick;   /* video tick counter */
    int sample_speed;        /* signed sample speed */
    int loop_edges;          /* sample loop edge counter */
    float kick;              /* 0..1 */
    float snare;             /* 0..1 */
    float bass;              /* 0..1 */
} vj_fx_transport_input_t;

void vj_fx_transport_init(vj_fx_transport_t *t);
int vj_fx_transport_set(vj_fx_transport_t *t, int prop, int value,
                        long long range_start, long long range_end);
int vj_fx_transport_get(const vj_fx_transport_t *t, int prop);
void vj_fx_transport_reset(vj_fx_transport_t *t, long long range_start, long long range_end);
void vj_fx_transport_bounds(const vj_fx_transport_t *t, long long range_start, long long range_end,
                            long long *lo, long long *hi);
long long vj_fx_transport_tick(vj_fx_transport_t *t, const vj_fx_transport_input_t *in);
long long vj_fx_transport_frame(const vj_fx_transport_t *t, long long sample_frame);
const char *vj_fx_transport_mode_name(int mode);

void vj_fx_transport_xml_save(xmlNodePtr parent, const vj_fx_transport_t *t);
void vj_fx_transport_xml_load(xmlDocPtr doc, xmlNodePtr node, vj_fx_transport_t *t);

#define XMLTAG_FX_TRANSPORT "fx_transport"

#endif
