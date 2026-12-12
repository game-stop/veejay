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
#include <config.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <libxml/xmlmemory.h>
#include <libxml/parser.h>
#include <libvjxml/vj-xml.h>
#include <libsample/vj-fx-transport.h>

/* the tick counter may jump after a pause or when a sample becomes current
 * again; such a gap counts as one tick instead of a leap */
#define FXT_MAX_TICK_GAP 64
/* advance per tick can exceed the loop span; bounce folds at most this often */
#define FXT_MAX_FOLDS 8
/* elastic mode limits, frames per tick */
#define FXT_ELASTIC_VELOC_MAX 64.0
#define FXT_ELASTIC_ACCEL_MAX 16.0

#define XMLTAG_FXT_MODE      "mode"
#define XMLTAG_FXT_LOOPTYPE  "looptype"
#define XMLTAG_FXT_SPEED     "speed"
#define XMLTAG_FXT_DIRECTION "direction"
#define XMLTAG_FXT_REPEAT    "repeat"
#define XMLTAG_FXT_LOOP_IN   "loop_in"
#define XMLTAG_FXT_LOOP_OUT  "loop_out"
#define XMLTAG_FXT_STEP      "step"
#define XMLTAG_FXT_NUDGE     "nudge"
#define XMLTAG_FXT_STIFFNESS "stiffness"
#define XMLTAG_FXT_DAMPING   "damping"
#define XMLTAG_FXT_LAG       "lag"

static const char *fxt_mode_names[VJ_FX_TRANSPORT_MODES] = {
    "Locked", "Free Run", "Ping Pong", "Random Step", "Drift", "Beat Nudged", "Elastic"
};

const char *vj_fx_transport_mode_name(int mode)
{
    if(mode < 0 || mode >= VJ_FX_TRANSPORT_MODES)
        return "?";
    return fxt_mode_names[mode];
}

static int fxt_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static uint32_t fxt_rand(vj_fx_transport_t *t)
{
    uint32_t x = t->rng ? t->rng : 0x9e3779b9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    t->rng = x;
    return x;
}

static double fxt_random_frame(vj_fx_transport_t *t, long long lo, long long hi)
{
    const uint32_t span = (uint32_t) (hi - lo + 1);
    return (double) (lo + (long long) (fxt_rand(t) % (span ? span : 1)));
}

void vj_fx_transport_init(vj_fx_transport_t *t)
{
    memset(t, 0, sizeof(*t));
    t->mode = VJ_FX_TRANSPORT_LOCKED;
    t->looptype = VJ_FX_TRANSPORT_LOOP_NORMAL;
    t->speed = VJ_FX_TRANSPORT_SPEED_DEFAULT;
    t->direction = 1;
    t->loop_in = -1;
    t->loop_out = -1;
    t->nudge = VJ_FX_TRANSPORT_NUDGE_DEFAULT;
    t->stiffness = VJ_FX_TRANSPORT_STIFFNESS_DEFAULT;
    t->damping = VJ_FX_TRANSPORT_DAMPING_DEFAULT;
    t->rng = 0x9e3779b9u ^ (uint32_t) (uintptr_t) t;
}

void vj_fx_transport_bounds(const vj_fx_transport_t *t, long long range_start, long long range_end,
                            long long *lo, long long *hi)
{
    long long a, b;

    if(range_end < range_start)
        range_end = range_start;

    a = (t->loop_in >= 0 ? t->loop_in : range_start);
    b = (t->loop_out >= 0 ? t->loop_out : range_end);

    if(a < range_start) a = range_start;
    if(a > range_end) a = range_end;
    if(b < range_start) b = range_start;
    if(b > range_end) b = range_end;
    if(b < a) b = a;

    *lo = a;
    *hi = b;
}

static double fxt_start(const vj_fx_transport_t *t, long long lo, long long hi)
{
    return (double) (t->direction < 0 ? hi : lo);
}

/* bring the cursor back into [lo, hi] according to the loop type */
static void fxt_fold(vj_fx_transport_t *t, long long lo, long long hi)
{
    const double flo = (double) lo;
    const double fhi = (double) hi;

    switch(t->looptype) {
        case VJ_FX_TRANSPORT_LOOP_NORMAL: {
            const double span = fhi - flo + 1.0;
            if(t->cursor < flo || t->cursor >= fhi + 1.0) {
                double c = fmod(t->cursor - flo, span);
                if(c < 0.0)
                    c += span;
                t->cursor = flo + c;
            }
            break;
        }
        case VJ_FX_TRANSPORT_LOOP_BOUNCE: {
            int i;
            for(i = 0; i < FXT_MAX_FOLDS; i++) {
                if(t->cursor > fhi) {
                    t->cursor = fhi - (t->cursor - fhi);
                    t->direction = -t->direction;
                }
                else if(t->cursor < flo) {
                    t->cursor = flo + (flo - t->cursor);
                    t->direction = -t->direction;
                }
                else
                    break;
            }
            break;
        }
        default:
            break;
    }

    if(t->cursor < flo)
        t->cursor = flo;
    else if(t->cursor > fhi + (t->looptype == VJ_FX_TRANSPORT_LOOP_NORMAL ? 0.999 : 0.0))
        t->cursor = fhi;
}

void vj_fx_transport_reset(vj_fx_transport_t *t, long long range_start, long long range_end)
{
    long long lo, hi;

    vj_fx_transport_bounds(t, range_start, range_end, &lo, &hi);
    t->cursor = fxt_start(t, lo, hi);
    t->primed = 1;
    t->repeat_left = t->repeat;
    t->step_left = t->step;
    t->edges_valid = 0;
    t->tick_valid = 0;
    t->kick_prev = 0.0f;
    t->snare_prev = 0.0f;
    t->velocity = 0.0;
    t->prev_sample_valid = 0;
}

int vj_fx_transport_set(vj_fx_transport_t *t, int prop, int value,
                        long long range_start, long long range_end)
{
    long long lo, hi;

    switch(prop) {
        case VJ_FX_TRANSPORT_PROP_MODE:
            if(value < 0 || value >= VJ_FX_TRANSPORT_MODES)
                return 0;
            t->mode = value;
            t->step_left = t->step;
            break;
        case VJ_FX_TRANSPORT_PROP_LOOPTYPE:
            if(value < 0 || value >= VJ_FX_TRANSPORT_LOOP_TYPES)
                return 0;
            t->looptype = value;
            break;
        case VJ_FX_TRANSPORT_PROP_SPEED:
            if(value < 0 || value > VJ_FX_TRANSPORT_SPEED_MAX)
                return 0;
            t->speed = value;
            break;
        case VJ_FX_TRANSPORT_PROP_DIRECTION:
            t->direction = (value < 0 ? -1 : 1);
            break;
        case VJ_FX_TRANSPORT_PROP_REPEAT:
            if(value < 0 || value > VJ_FX_TRANSPORT_REPEAT_MAX)
                return 0;
            t->repeat = value;
            if(t->repeat_left > value)
                t->repeat_left = value;
            break;
        case VJ_FX_TRANSPORT_PROP_LOOP_IN:
            if(value < -1 || (value >= 0 && (value < range_start || value > range_end)))
                return 0;
            t->loop_in = value;
            break;
        case VJ_FX_TRANSPORT_PROP_LOOP_OUT:
            if(value < -1 || (value >= 0 && (value < range_start || value > range_end)))
                return 0;
            t->loop_out = value;
            break;
        case VJ_FX_TRANSPORT_PROP_STEP:
            if(value < 0 || value > VJ_FX_TRANSPORT_STEP_MAX)
                return 0;
            t->step = value;
            t->step_left = value;
            break;
        case VJ_FX_TRANSPORT_PROP_NUDGE:
            if(value < 0 || value > VJ_FX_TRANSPORT_NUDGE_MAX)
                return 0;
            t->nudge = value;
            break;
        case VJ_FX_TRANSPORT_PROP_STIFFNESS:
            if(value < 1 || value > VJ_FX_TRANSPORT_STIFFNESS_MAX)
                return 0;
            t->stiffness = value;
            break;
        case VJ_FX_TRANSPORT_PROP_DAMPING:
            if(value < 0 || value > VJ_FX_TRANSPORT_DAMPING_MAX)
                return 0;
            t->damping = value;
            break;
        case VJ_FX_TRANSPORT_PROP_LAG:
            if(value < -VJ_FX_TRANSPORT_LAG_MAX || value > VJ_FX_TRANSPORT_LAG_MAX)
                return 0;
            t->lag = value;
            break;
        case VJ_FX_TRANSPORT_PROP_CURSOR:
            vj_fx_transport_bounds(t, range_start, range_end, &lo, &hi);
            t->cursor = (double) (value < lo ? lo : (value > hi ? hi : value));
            t->primed = 1;
            t->repeat_left = t->repeat;
            t->velocity = 0.0;
            return 1;
        case VJ_FX_TRANSPORT_PROP_RESET:
            vj_fx_transport_reset(t, range_start, range_end);
            return 1;
        default:
            return 0;
    }

    if(t->primed && t->mode != VJ_FX_TRANSPORT_LOCKED) {
        vj_fx_transport_bounds(t, range_start, range_end, &lo, &hi);
        fxt_fold(t, lo, hi);
    }

    return 1;
}

int vj_fx_transport_get(const vj_fx_transport_t *t, int prop)
{
    switch(prop) {
        case VJ_FX_TRANSPORT_PROP_MODE:      return t->mode;
        case VJ_FX_TRANSPORT_PROP_LOOPTYPE:  return t->looptype;
        case VJ_FX_TRANSPORT_PROP_SPEED:     return t->speed;
        case VJ_FX_TRANSPORT_PROP_DIRECTION: return t->direction;
        case VJ_FX_TRANSPORT_PROP_REPEAT:    return t->repeat;
        case VJ_FX_TRANSPORT_PROP_LOOP_IN:   return t->loop_in;
        case VJ_FX_TRANSPORT_PROP_LOOP_OUT:  return t->loop_out;
        case VJ_FX_TRANSPORT_PROP_STEP:      return t->step;
        case VJ_FX_TRANSPORT_PROP_NUDGE:     return t->nudge;
        case VJ_FX_TRANSPORT_PROP_STIFFNESS: return t->stiffness;
        case VJ_FX_TRANSPORT_PROP_DAMPING:   return t->damping;
        case VJ_FX_TRANSPORT_PROP_LAG:       return t->lag;
        case VJ_FX_TRANSPORT_PROP_CURSOR:    return (int) floor(t->cursor);
        default:
            return 0;
    }
}

long long vj_fx_transport_frame(const vj_fx_transport_t *t, long long sample_frame)
{
    if(t->mode == VJ_FX_TRANSPORT_LOCKED || !t->primed)
        return sample_frame;
    return (long long) floor(t->cursor);
}

static double fxt_clampd(double v, double lo, double hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/*
 * Elastic: the cursor is a damped particle pulled toward the sample position
 * plus 'lag' frames.  Beat hits add velocity, so the cursor overshoots and
 * settles back.  When the sample transport jumps (loop wrap, seek) the cursor
 * is carried along by the same jump, so the spring keeps its offset.
 */
static void fxt_elastic_step(vj_fx_transport_t *t, const vj_fx_transport_input_t *in,
                             long long ticks, int kick_hit, int snare_hit,
                             long long lo, long long hi)
{
    const double span = (double) (hi - lo + 1);
    const double k = (double) t->stiffness / 1000.0;
    const double c = (double) t->damping / 1000.0;
    double target;
    long long i;

    if(t->prev_sample_valid) {
        const double d = (double) (in->sample_frame - t->prev_sample_frame);
        const double expected = (double) in->sample_speed * (double) ticks;
        if(fabs(d - expected) > span * 0.5 || fabs(d - expected) > FXT_ELASTIC_VELOC_MAX)
            t->cursor += d;
    }
    t->prev_sample_frame = in->sample_frame;
    t->prev_sample_valid = 1;

    target = (double) in->sample_frame + (double) t->lag;

    if(t->nudge > 0) {
        const double sign = (in->sample_speed < 0 ? -1.0 : 1.0);
        float bass = in->bass;
        if(bass < 0.0f) bass = 0.0f;
        if(bass > 1.0f) bass = 1.0f;
        if(kick_hit)
            t->velocity += sign * (double) t->nudge;
        if(snare_hit)
            t->velocity += sign * (double) t->nudge * 0.5;
        t->velocity += sign * (double) bass * (double) t->nudge * (double) ticks / 16.0;
    }

    for(i = 0; i < ticks; i++) {
        double accel = k * (target - t->cursor) - c * t->velocity;
        accel = fxt_clampd(accel, -FXT_ELASTIC_ACCEL_MAX, FXT_ELASTIC_ACCEL_MAX);
        t->velocity = fxt_clampd(t->velocity + accel, -FXT_ELASTIC_VELOC_MAX, FXT_ELASTIC_VELOC_MAX);
        t->cursor += t->velocity;
    }
}

long long vj_fx_transport_tick(vj_fx_transport_t *t, const vj_fx_transport_input_t *in)
{
    long long lo, hi;
    long long ticks = 0;
    long long steps = 0;
    long long i;
    int edge = 0;
    int kick_hit, snare_hit;
    double rate, per, move;

    vj_fx_transport_bounds(t, in->range_start, in->range_end, &lo, &hi);

    /* the first tick after a reset renders the reset position */
    if(t->tick_valid) {
        ticks = in->master_tick - t->last_tick;
        if(ticks < 0 || ticks > FXT_MAX_TICK_GAP)
            ticks = 1;
    }
    t->last_tick = in->master_tick;
    t->tick_valid = 1;

    if(!t->edges_valid) {
        t->edges_seen = in->loop_edges;
        t->edges_valid = 1;
    }
    else if(in->loop_edges != t->edges_seen) {
        edge = 1;
        t->edges_seen = in->loop_edges;
    }

    kick_hit = (in->kick >= 0.5f && t->kick_prev < 0.5f);
    snare_hit = (in->snare >= 0.5f && t->snare_prev < 0.5f);
    t->kick_prev = in->kick;
    t->snare_prev = in->snare;

    if(t->mode == VJ_FX_TRANSPORT_LOCKED) {
        /* keep the cursor on the sample so that leaving LOCKED continues
         * from where the FX animation was */
        t->cursor = (double) in->sample_frame;
        t->primed = 1;
        t->velocity = 0.0;
        t->prev_sample_frame = in->sample_frame;
        t->prev_sample_valid = 1;
        return in->sample_frame;
    }

    if(t->mode != VJ_FX_TRANSPORT_ELASTIC)
        t->prev_sample_valid = 0;

    if(!t->primed) {
        t->cursor = fxt_start(t, lo, hi);
        t->primed = 1;
        t->repeat_left = t->repeat;
        t->step_left = t->step;
    }

    fxt_fold(t, lo, hi);

    if(ticks == 0)
        return (long long) floor(t->cursor);

    if(t->mode == VJ_FX_TRANSPORT_ELASTIC) {
        fxt_elastic_step(t, in, ticks, kick_hit, snare_hit, lo, hi);
        fxt_fold(t, lo, hi);
        return (long long) floor(t->cursor);
    }

    if(edge) {
        if(t->mode == VJ_FX_TRANSPORT_PING_PONG) {
            t->direction = -t->direction;
        }
        else if(t->mode == VJ_FX_TRANSPORT_RANDOM_STEP) {
            t->cursor = fxt_random_frame(t, lo, hi);
            t->step_left = t->step;
            return (long long) floor(t->cursor);
        }
    }

    if(t->mode == VJ_FX_TRANSPORT_RANDOM_STEP && t->step > 0) {
        t->step_left -= (int) ticks;
        if(t->step_left <= 0) {
            t->cursor = fxt_random_frame(t, lo, hi);
            t->step_left = t->step;
            return (long long) floor(t->cursor);
        }
    }

    for(i = 0; i < ticks; i++) {
        if(t->repeat_left > 0)
            t->repeat_left--;
        else {
            steps++;
            t->repeat_left = t->repeat;
        }
    }

    rate = (double) t->speed / 100.0;
    if(t->mode == VJ_FX_TRANSPORT_DRIFT || t->mode == VJ_FX_TRANSPORT_BEAT_NUDGED)
        per = (double) in->sample_speed * rate * (double) t->direction;
    else
        per = rate * (double) t->direction;

    move = per * (double) steps;

    if(t->mode == VJ_FX_TRANSPORT_BEAT_NUDGED && t->nudge > 0) {
        const double sign = (per < 0.0 ? -1.0 : 1.0);
        float bass = in->bass;
        double push = 0.0;

        if(bass < 0.0f) bass = 0.0f;
        if(bass > 1.0f) bass = 1.0f;

        if(kick_hit)
            push += (double) t->nudge;
        if(snare_hit)
            push += (double) t->nudge * 0.5;
        push += (double) bass * (double) t->nudge * (double) ticks / 8.0;

        move += sign * push;
    }

    t->cursor += move;
    fxt_fold(t, lo, hi);

    return (long long) floor(t->cursor);
}

void vj_fx_transport_xml_save(xmlNodePtr parent, const vj_fx_transport_t *t)
{
    xmlNodePtr node = xmlNewChild(parent, NULL, (const xmlChar *) XMLTAG_FX_TRANSPORT, NULL);
    if(!node)
        return;

    put_xml_int(node, XMLTAG_FXT_MODE, t->mode);
    put_xml_int(node, XMLTAG_FXT_LOOPTYPE, t->looptype);
    put_xml_int(node, XMLTAG_FXT_SPEED, t->speed);
    put_xml_int(node, XMLTAG_FXT_DIRECTION, t->direction);
    put_xml_int(node, XMLTAG_FXT_REPEAT, t->repeat);
    put_xml_int(node, XMLTAG_FXT_LOOP_IN, t->loop_in);
    put_xml_int(node, XMLTAG_FXT_LOOP_OUT, t->loop_out);
    put_xml_int(node, XMLTAG_FXT_STEP, t->step);
    put_xml_int(node, XMLTAG_FXT_NUDGE, t->nudge);
    put_xml_int(node, XMLTAG_FXT_STIFFNESS, t->stiffness);
    put_xml_int(node, XMLTAG_FXT_DAMPING, t->damping);
    put_xml_int(node, XMLTAG_FXT_LAG, t->lag);
}

void vj_fx_transport_xml_load(xmlDocPtr doc, xmlNodePtr node, vj_fx_transport_t *t)
{
    xmlNodePtr cur;

    for(cur = node ? node->xmlChildrenNode : NULL; cur != NULL; cur = cur->next) {
        if(!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_FXT_MODE))
            t->mode = fxt_clampi(get_xml_int(doc, cur), 0, VJ_FX_TRANSPORT_MODES - 1);
        else if(!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_FXT_LOOPTYPE))
            t->looptype = fxt_clampi(get_xml_int(doc, cur), 0, VJ_FX_TRANSPORT_LOOP_TYPES - 1);
        else if(!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_FXT_SPEED))
            t->speed = fxt_clampi(get_xml_int(doc, cur), 0, VJ_FX_TRANSPORT_SPEED_MAX);
        else if(!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_FXT_DIRECTION))
            t->direction = (get_xml_int(doc, cur) < 0 ? -1 : 1);
        else if(!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_FXT_REPEAT))
            t->repeat = fxt_clampi(get_xml_int(doc, cur), 0, VJ_FX_TRANSPORT_REPEAT_MAX);
        else if(!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_FXT_LOOP_IN))
            t->loop_in = (get_xml_int(doc, cur) < 0 ? -1 : get_xml_int(doc, cur));
        else if(!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_FXT_LOOP_OUT))
            t->loop_out = (get_xml_int(doc, cur) < 0 ? -1 : get_xml_int(doc, cur));
        else if(!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_FXT_STEP))
            t->step = fxt_clampi(get_xml_int(doc, cur), 0, VJ_FX_TRANSPORT_STEP_MAX);
        else if(!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_FXT_NUDGE))
            t->nudge = fxt_clampi(get_xml_int(doc, cur), 0, VJ_FX_TRANSPORT_NUDGE_MAX);
        else if(!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_FXT_STIFFNESS))
            t->stiffness = fxt_clampi(get_xml_int(doc, cur), 1, VJ_FX_TRANSPORT_STIFFNESS_MAX);
        else if(!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_FXT_DAMPING))
            t->damping = fxt_clampi(get_xml_int(doc, cur), 0, VJ_FX_TRANSPORT_DAMPING_MAX);
        else if(!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_FXT_LAG))
            t->lag = fxt_clampi(get_xml_int(doc, cur), -VJ_FX_TRANSPORT_LAG_MAX, VJ_FX_TRANSPORT_LAG_MAX);
    }

    t->primed = 0;
    t->tick_valid = 0;
    t->edges_valid = 0;
    t->step_left = t->step;
}
