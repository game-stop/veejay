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
#include <config.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <veejaycore/atomic.h>
#include <libveejay/vj-audio-dynamics.h>

/*
 * Mode 2, per frame n, x the input after the soft clipper (knee at the
 * ceiling, bending towards VJ_AUDIO_DYN_CLIP_HEADROOM_DB above it):
 *
 *   req[n]  = min(1, ceiling / max_c |x_c[n]|)        gain the frame needs
 *   hold[n] = min(req[n-L] .. req[n])                  sliding minimum
 *   env[n]  = hold[n] when it is lower, else it rises towards hold[n]
 *             with the release time constant
 *   g[n]    = mean(env[n-L+1] .. env[n])               L-point box filter
 *   y_c[n]  = g[n] * x_c[n-L]                          L-frame delay
 *
 * Every env value in the box covers frame n-L in its hold window, so
 * g[n] <= req[n-L]: the delayed frame is never above the ceiling, and the
 * gain ramps down linearly over the look-ahead instead of stepping. A
 * final clamp to the ceiling's sample value catches rounding. The detector
 * and the delay line run in every mode, so switching to the limiter
 * crossfades into a primed state.
 */

#define DYN_MAX_CH 2
#define DYN_MAX_L  512

typedef struct {
    int rate;
    int channels;
    int L;

    float vol;              /* smoothed linear volume */
    float ceil;             /* smoothed linear ceiling */
    int   mode;             /* mode the output follows */
    int   from_mode;        /* mode faded out, while fade_left > 0 */
    int   fade_left;
    int   fade_len;

    int   release_ms;
    double rel_coef;

    /* delay line */
    float delay[DYN_MAX_CH][DYN_MAX_L];
    int   dpos;

    /* sliding minimum of req over L+1 frames: monotonic queue */
    float q_val[DYN_MAX_L + 1];
    long long q_idx[DYN_MAX_L + 1];
    int   q_head;
    int   q_count;
    long long n;

    double env;

    /* box filter */
    float box[DYN_MAX_L];
    int   bpos;
    double bsum;

    int valid;
} dyn_state_t;

static volatile int dyn_mode_ = VJ_AUDIO_DYN_DEFAULT_MODE;
static volatile int dyn_ceiling_ = VJ_AUDIO_DYN_DEFAULT_CEILING;
static volatile int dyn_release_ = VJ_AUDIO_DYN_DEFAULT_RELEASE;
static volatile int dyn_gr_ = 0;            /* 0.1 dB, max since last take */
static volatile int dyn_latency_frames_ = 0;
static volatile int dyn_latency_rate_ = 0;
static volatile int dyn_reset_req_ = 0;

/* output thread only */
static dyn_state_t dyn_state_[2];
static int dyn_cur_ = 0;
static int dyn_pending_ = -1;
static int dyn_reset_seen_ = 0;

static int dyn_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

void vj_audio_dyn_set(int mode, int ceiling, int release)
{
    atomic_store_int(&dyn_mode_, dyn_clampi(mode, VJ_AUDIO_DYN_MODE_HARD_CLIP, VJ_AUDIO_DYN_MODE_LIMITER));
    atomic_store_int(&dyn_ceiling_, dyn_clampi(ceiling, VJ_AUDIO_DYN_CEILING_MIN, VJ_AUDIO_DYN_CEILING_MAX));
    atomic_store_int(&dyn_release_, dyn_clampi(release, VJ_AUDIO_DYN_RELEASE_MIN, VJ_AUDIO_DYN_RELEASE_MAX));
}

void vj_audio_dyn_get(int *mode, int *ceiling, int *release)
{
    if(mode)
        *mode = atomic_load_int(&dyn_mode_);
    if(ceiling)
        *ceiling = atomic_load_int(&dyn_ceiling_);
    if(release)
        *release = atomic_load_int(&dyn_release_);
}

int vj_audio_dyn_take_gain_reduction(void)
{
    return (int)atomic_exchange_int(&dyn_gr_, 0);
}

double vj_audio_dyn_latency_s(void)
{
    int frames = atomic_load_int(&dyn_latency_frames_);
    int rate = atomic_load_int(&dyn_latency_rate_);

    if(frames <= 0 || rate <= 0)
        return 0.0;
    return (double)frames / (double)rate;
}

void vj_audio_dyn_reset(void)
{
    atomic_add_fetch_old_int(&dyn_reset_req_, 1);
}

static void dyn_note_gr(float gain)
{
    int tenths;
    int old;

    if(!(gain < 0.99999f))
        return;
    if(gain < 1e-6f)
        gain = 1e-6f;

    tenths = (int)(-200.0f * log10f(gain) + 0.5f);
    if(tenths <= 0)
        return;

    old = atomic_load_int(&dyn_gr_);
    while(tenths > old &&
          !__atomic_compare_exchange_n(&dyn_gr_, &old, tenths, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        ;
}

static float dyn_ceiling_linear(int tenths)
{
    return powf(10.0f, (float)tenths / 200.0f);
}

static void dyn_state_init(dyn_state_t *st, int rate, int channels, int mode)
{
    memset(st, 0, sizeof(*st));
    st->rate = rate;
    st->channels = channels;
    st->L = (int)(((long long)rate * VJ_AUDIO_DYN_LOOKAHEAD_MS) / 1000LL);
    if(st->L < 1)
        st->L = 1;
    if(st->L > DYN_MAX_L)
        st->L = DYN_MAX_L;

    st->vol = -1.0f;    /* takes the first volume without a ramp */
    st->ceil = dyn_ceiling_linear(atomic_load_int(&dyn_ceiling_));
    st->mode = mode;
    st->from_mode = mode;
    st->release_ms = -1;
    st->env = 1.0;

    for(int i = 0; i < st->L; i++)
        st->box[i] = 1.0f;
    st->bsum = (double)st->L;
    st->valid = 1;
}

static inline float dyn_soft_clip(float x, float ceil, float knee)
{
    float a = fabsf(x);
    float y;

    if(a <= knee)
        return x;
    y = knee + (ceil - knee) * tanhf((a - knee) / (ceil - knee));
    return x < 0.0f ? -y : y;
}

static inline float dyn_hard_clip(float x)
{
    return x > 1.0f ? 1.0f : (x < -1.0f ? -1.0f : x);
}

static inline float dyn_mode_out(int mode, float x, float lim, float ceil, float knee)
{
    switch(mode) {
        case VJ_AUDIO_DYN_MODE_LIMITER:   return lim;
        case VJ_AUDIO_DYN_MODE_SOFT_CLIP: return dyn_soft_clip(x, ceil, knee);
        default:                          return dyn_hard_clip(x);
    }
}

int vj_audio_dyn_process_s16(const int16_t *in,
                             int16_t *out,
                             int frames,
                             int channels,
                             int rate,
                             int volume_pct)
{
    const dyn_state_t *cur = &dyn_state_[dyn_cur_];
    dyn_state_t *st = &dyn_state_[dyn_cur_ ^ 1];
    const int want_mode = atomic_load_int(&dyn_mode_);
    const float ceil_target = dyn_ceiling_linear(atomic_load_int(&dyn_ceiling_));
    const int release_ms = atomic_load_int(&dyn_release_);
    const int reset_req = atomic_load_int(&dyn_reset_req_);
    float vol_target;
    float k_ramp;
    float min_gain = 1.0f;
    float clip_gain = 1.0f;
    int L;

    dyn_pending_ = -1;

    if(!in || !out || frames <= 0 || channels <= 0 || channels > DYN_MAX_CH || rate <= 0) {
        if(in && out && in != out && frames > 0 && channels > 0)
            memmove(out, in, (size_t)frames * (size_t)channels * sizeof(int16_t));
        return 0;
    }

    if(!cur->valid || cur->rate != rate || cur->channels != channels || reset_req != dyn_reset_seen_)
        dyn_state_init(st, rate, channels, want_mode);
    else
        memcpy(st, cur, sizeof(*st));

    L = st->L;

    if(volume_pct < 0)
        volume_pct = 0;
    else if(volume_pct > 100)
        volume_pct = 100;
    vol_target = (float)volume_pct * 0.01f;
    if(st->vol < 0.0f)
        st->vol = vol_target;

    if(release_ms != st->release_ms) {
        st->release_ms = release_ms;
        st->rel_coef = exp(-1.0 / ((double)release_ms * 0.001 * (double)rate));
    }

    if(want_mode != st->mode) {
        st->from_mode = st->mode;
        st->mode = want_mode;
        st->fade_len = (int)(((long long)rate * VJ_AUDIO_DYN_MODE_FADE_MS) / 1000LL);
        if(st->fade_len < 1)
            st->fade_len = 1;
        st->fade_left = st->fade_len;
    }

    /* ~5 ms ramp for volume and ceiling changes */
    k_ramp = 1.0f - expf(-1.0f / (0.005f * (float)rate));

    for(int f = 0; f < frames; f++) {
        const int16_t *src = in + (size_t)f * (size_t)channels;
        int16_t *dst = out + (size_t)f * (size_t)channels;
        float x[DYN_MAX_CH];
        float xc[DYN_MAX_CH];
        float peak = 0.0f;
        float req;
        float g;
        float knee;
        float clip_top;
        int limit;
        int lim_sample;

        /* the ramps land on their target: an exponential approach to 0
           would otherwise run on into denormals */
        if(fabsf(vol_target - st->vol) < 1e-7f)
            st->vol = vol_target;
        else
            st->vol += (vol_target - st->vol) * k_ramp;
        if(fabsf(ceil_target - st->ceil) < 1e-7f)
            st->ceil = ceil_target;
        else
            st->ceil += (ceil_target - st->ceil) * k_ramp;
        knee = st->ceil * 0.79432823f;      /* VJ_AUDIO_DYN_SOFT_KNEE_DB below */
        clip_top = st->ceil * 1.25892541f;  /* VJ_AUDIO_DYN_CLIP_HEADROOM_DB above */

        for(int c = 0; c < channels; c++) {
            float a;
            x[c] = ((float)src[c] * (1.0f / 32768.0f)) * st->vol;
            xc[c] = dyn_soft_clip(x[c], clip_top, st->ceil);
            a = fabsf(xc[c]);
            if(a > peak)
                peak = a;
            if(st->mode == VJ_AUDIO_DYN_MODE_LIMITER && fabsf(x[c]) > st->ceil) {
                const float r = a / fabsf(x[c]);
                if(r < clip_gain)
                    clip_gain = r;
            }
        }

        /* detector */
        req = (peak > st->ceil) ? st->ceil / peak : 1.0f;

        /* drop what left the window first: frames n-L .. n-1 remain, at
           most L, so with frame n the queue holds at most L+1 */
        while(st->q_count > 0 && st->q_idx[st->q_head] < st->n - L) {
            st->q_head = (st->q_head + 1) % (DYN_MAX_L + 1);
            st->q_count--;
        }
        while(st->q_count > 0) {
            int back = (st->q_head + st->q_count - 1) % (DYN_MAX_L + 1);
            if(st->q_val[back] < req)
                break;
            st->q_count--;
        }
        {
            int slot = (st->q_head + st->q_count) % (DYN_MAX_L + 1);
            st->q_val[slot] = req;
            st->q_idx[slot] = st->n;
            st->q_count++;
        }

        {
            const double hold = (double)st->q_val[st->q_head];
            if(hold < st->env || st->env - hold > -1e-9)
                st->env = hold;
            else
                st->env = hold + (st->env - hold) * st->rel_coef;
        }

        st->bsum += st->env - (double)st->box[st->bpos];
        st->box[st->bpos] = (float)st->env;
        st->bpos++;
        if(st->bpos >= L) {
            double sum = 0.0;
            st->bpos = 0;
            for(int i = 0; i < L; i++)
                sum += (double)st->box[i];
            st->bsum = sum;
        }
        g = (float)(st->bsum / (double)L);
        if(g > 1.0f)
            g = 1.0f;

        limit = (st->mode != VJ_AUDIO_DYN_MODE_HARD_CLIP ||
                 (st->fade_left > 0 && st->from_mode != VJ_AUDIO_DYN_MODE_HARD_CLIP));
        lim_sample = (int)floorf(st->ceil * 32768.0f);
        if(lim_sample > 32767)
            lim_sample = 32767;

        if(st->mode == VJ_AUDIO_DYN_MODE_LIMITER && g < min_gain)
            min_gain = g;

        for(int c = 0; c < channels; c++) {
            const float delayed = st->delay[c][st->dpos];
            const float lim = delayed * g;
            float y = dyn_mode_out(st->mode, x[c], lim, st->ceil, knee);
            long v;

            st->delay[c][st->dpos] = xc[c];

            if(st->fade_left > 0) {
                const float w = (float)st->fade_left / (float)st->fade_len;
                const float y_old = dyn_mode_out(st->from_mode, x[c], lim, st->ceil, knee);
                y = y_old * w + y * (1.0f - w);
            }

            if(st->mode == VJ_AUDIO_DYN_MODE_SOFT_CLIP && fabsf(x[c]) > knee && fabsf(y) > 0.0f) {
                const float r = fabsf(y) / fabsf(x[c]);
                if(r < min_gain)
                    min_gain = r;
            }

            v = lrintf(y * 32768.0f);
            if(limit) {
                if(v > lim_sample)
                    v = lim_sample;
                else if(v < -lim_sample)
                    v = -lim_sample;
            }
            if(v > 32767)
                v = 32767;
            else if(v < -32768)
                v = -32768;
            dst[c] = (int16_t)v;
        }

        st->dpos++;
        if(st->dpos >= L)
            st->dpos = 0;
        st->n++;

        if(st->fade_left > 0)
            st->fade_left--;
    }

    dyn_pending_ = dyn_cur_ ^ 1;
    /* mode 2: clipper and limiter reduction together */
    dyn_note_gr(min_gain * clip_gain);
    return 1;
}

void vj_audio_dyn_bypass(void)
{
    dyn_pending_ = -1;
    dyn_state_[dyn_cur_].valid = 0;
    if(atomic_load_int(&dyn_latency_frames_) != 0)
        atomic_store_int(&dyn_latency_frames_, 0);
}

void vj_audio_dyn_commit(void)
{
    const dyn_state_t *st;

    if(dyn_pending_ < 0)
        return;

    dyn_cur_ = dyn_pending_;
    dyn_pending_ = -1;
    dyn_reset_seen_ = atomic_load_int(&dyn_reset_req_);

    st = &dyn_state_[dyn_cur_];
    atomic_store_int(&dyn_latency_rate_, st->rate);
    atomic_store_int(&dyn_latency_frames_, st->mode == VJ_AUDIO_DYN_MODE_LIMITER ? st->L : 0);
}
