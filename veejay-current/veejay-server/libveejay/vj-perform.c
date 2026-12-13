/*
 * veejay
 *
 * Copyright (C) 2000-2008 Niels Elburg <nwelburg@gmail.com>
 *
 * This program is free software you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or at your option) any later version.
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
#include <sys/ioctl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <time.h>
#include <stdbool.h>
#include <pthread.h>
#include <unistd.h>
#ifdef _OPENMP
#include <omp.h>
#endif
#include <veejaycore/defs.h>
#include <libsample/sampleadm.h>
#include <libstream/vj-tag.h>
#include <veejaycore/vj-server.h>
#include <libvje/vje.h>
#include <libsubsample/subsample.h>
#include <libveejay/vj-lib.h>
#include <libel/vj-el.h>
#include <math.h>
#include <libel/vj-avcodec.h>
#include <libveejay/vj-event.h>
#include <veejaycore/mpegconsts.h>
#include <veejaycore/mpegtimecode.h>
#include <veejaycore/yuvconv.h>
#include <veejaycore/atomic.h>
#include <sched.h>
#include <libveejay/vj-geometry.h>
#include <veejaycore/vj-msg.h>
#include <libveejay/vj-perform.h>
#include <libveejay/libveejay.h>
#include <libveejay/vj-sdl.h>
#include <libsamplerec/samplerecord.h>
#include <libel/pixbuf.h>
#include <veejaycore/avcommon.h>
#include <libveejay/vj-misc.h>
#include <veejaycore/lzo.h>
#include <libveejay/vj-viewport.h>
#include <libveejay/vj-composite.h>
#include <libveejay/vj-audio-mux.h>
#include <libveejay/vj-perf.h>
#ifdef HAVE_FREETYPE
#include <libveejay/vj-font.h>
#endif
#define RECORDERS 1
#include <libvje/internal.h>
#include <veejaycore/vjmem.h>
#include <libvje/effects/opacity.h>
#include <libvje/effects/masktransition.h>
#include <libvje/effects/shapewipe.h>
#include <libveejay/vj-split.h>
#include <libveejay/vjkf.h>
#include <veejaycore/libvevo.h>
#include <libvje/libvje.h>
#include <veejaycore/vims.h>
#include <libveejay/audioscratcher.h>
#include <libveejay/vj-slowmotion.h>
#ifdef STRICT_CHECKING
#include <assert.h>
#endif
#include <build.h>
#ifndef SAMPLE_FMT_S16
#define SAMPLE_FMT_S16 AV_SAMPLE_FMT_S16
#endif

#define PRIMARY_FRAMES 7
#define FADE_LUT_SIZE 256
#define VJ_PREVIEW_DEMAND_TTL_MS 1000LL

#include <libvje/effects/shapewipe.h>
#ifdef HAVE_JACK
#include <libveejay/vj-jack.h>
#include <libveejay/vj-audio-sync.h>
#include <libveejay/vj-audio-beat.h>
#include <libveejay/vj-audio-dynamics.h>
#ifndef VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX
#define VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX 3
#endif
#endif
#define PERFORM_AUDIO_SIZE 16384
#define AUDIO_TURN_HISTORY_BYTES 4096

#ifdef HAVE_JACK
static inline int vj_perform_sample_audio_sync_mode_to_vj_mode(int mode)
{
    switch(mode) {
        case SAMPLE_AUDIO_SYNC_LIVE_EXTERNAL:      return VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL;
        case SAMPLE_AUDIO_SYNC_MONITOR:            return VJ_AUDIO_SYNC_MODE_MONITOR;
        case SAMPLE_AUDIO_SYNC_MONITOR_TRICKPLAY:  return VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY;
        case SAMPLE_AUDIO_SYNC_TEMPO_FOLLOW:       return VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW;
        case SAMPLE_AUDIO_SYNC_TEMPO_BRIDGE:       return VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE;
        case SAMPLE_AUDIO_SYNC_TRACK_ALIGN:        return VJ_AUDIO_SYNC_MODE_TRACK_ALIGN;
        case SAMPLE_AUDIO_SYNC_QUEUE:
        default:                                   return VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY;
    }
}
#endif

#ifndef VJ_EXTERNAL_AUDIO_HISTORY_SECONDS
#define VJ_EXTERNAL_AUDIO_HISTORY_SECONDS 240.0
#endif

#ifndef VJ_EXTERNAL_AUDIO_HISTORY_MAX_SECONDS
#define VJ_EXTERNAL_AUDIO_HISTORY_MAX_SECONDS 240.0
#endif

#ifndef VJ_EXTERNAL_AUDIO_REVERSE_LATENCY_MS
#define VJ_EXTERNAL_AUDIO_REVERSE_LATENCY_MS 500
#endif

#ifndef VJ_EXTERNAL_AUDIO_LIVE_REVERSE_LATENCY_MS
#define VJ_EXTERNAL_AUDIO_LIVE_REVERSE_LATENCY_MS 200
#endif

#ifndef VJ_EXTERNAL_AUDIO_LIVE_REVERSE_PREROLL_MS
#define VJ_EXTERNAL_AUDIO_LIVE_REVERSE_PREROLL_MS 1200
#endif

#ifndef VJ_EXTERNAL_AUDIO_LIVE_REVERSE_WINDOW_MS
#define VJ_EXTERNAL_AUDIO_LIVE_REVERSE_WINDOW_MS 45000
#endif

#ifndef VJ_EXTERNAL_AUDIO_LIVE_REVERSE_MIN_WINDOW_MS
#define VJ_EXTERNAL_AUDIO_LIVE_REVERSE_MIN_WINDOW_MS 2500
#endif

#ifndef VJ_EXTERNAL_AUDIO_LIVE_REVERSE_EDGE_FADE_MS
#define VJ_EXTERNAL_AUDIO_LIVE_REVERSE_EDGE_FADE_MS 60
#endif

#ifndef TRACK_ALIGN_AUDIO_RENDER_FRAMES
#define TRACK_ALIGN_AUDIO_RENDER_FRAMES 128
#endif

#ifndef VJ_SAMPLE_AUDIO_SYNC_START_HARDCUT_PREROLL_FRAMES
#define VJ_SAMPLE_AUDIO_SYNC_START_HARDCUT_PREROLL_FRAMES 2
#endif

#ifndef VJ_AUDIO_JACK_START_RETRY_INITIAL_MS
#define VJ_AUDIO_JACK_START_RETRY_INITIAL_MS 250L
#endif
#ifndef VJ_AUDIO_JACK_START_RETRY_MAX_MS
#define VJ_AUDIO_JACK_START_RETRY_MAX_MS 8000L
#endif
#ifndef VJ_AUDIO_JACK_START_RETRY_GIVEUP_ATTEMPTS
#define VJ_AUDIO_JACK_START_RETRY_GIVEUP_ATTEMPTS 8
#endif
#ifndef VJ_AUDIO_JACK_START_RETRY_GIVEUP_MS
#define VJ_AUDIO_JACK_START_RETRY_GIVEUP_MS 32000L
#endif
#ifndef VJ_AUDIO_JACK_START_RETRY_LOG_MIN_MS
#define VJ_AUDIO_JACK_START_RETRY_LOG_MIN_MS 2000L
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_FAST_CONF
#define VJ_TRACK_ALIGN_WIDE_FAST_CONF 75
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_FAST_MARGIN
#define VJ_TRACK_ALIGN_WIDE_FAST_MARGIN 28
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS
#define VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS 8
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_BUCKET_TOLERANCE_MS
#define VJ_TRACK_ALIGN_WIDE_BUCKET_TOLERANCE_MS 450
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_BUCKET_TTL_MS
#define VJ_TRACK_ALIGN_WIDE_BUCKET_TTL_MS 5500L
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_BUCKET_DOMINANCE_SCORE
#define VJ_TRACK_ALIGN_WIDE_BUCKET_DOMINANCE_SCORE 18
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_BUCKET_LARGE_MS
#define VJ_TRACK_ALIGN_WIDE_BUCKET_LARGE_MS 1500
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_BUCKET_SMALL_ALIAS_MS
#define VJ_TRACK_ALIGN_WIDE_BUCKET_SMALL_ALIAS_MS 900
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_BUCKET_STRONG_ONE_SHOT_CONF
#define VJ_TRACK_ALIGN_WIDE_BUCKET_STRONG_ONE_SHOT_CONF 72
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_BUCKET_STRONG_ONE_SHOT_MARGIN
#define VJ_TRACK_ALIGN_WIDE_BUCKET_STRONG_ONE_SHOT_MARGIN 26
#endif

#ifndef VJ_TRACK_ALIGN_SETTLED_BACKWARD_SNAP_BLOCK_MS
#define VJ_TRACK_ALIGN_SETTLED_BACKWARD_SNAP_BLOCK_MS 1000
#endif
#ifndef VJ_TRACK_ALIGN_SETTLED_BACKWARD_SNAP_FORCE_MS
#define VJ_TRACK_ALIGN_SETTLED_BACKWARD_SNAP_FORCE_MS 1800
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_SEARCH_INTERVAL_MS
#define VJ_TRACK_ALIGN_WIDE_SEARCH_INTERVAL_MS 2500L
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SEARCH_RADIUS_MS
#define VJ_TRACK_ALIGN_WIDE_SEARCH_RADIUS_MS 12000
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SEARCH_STEP_MS
#define VJ_TRACK_ALIGN_WIDE_SEARCH_STEP_MS 500
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_PROBE_MS
#define VJ_TRACK_ALIGN_WIDE_PROBE_MS 6500
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_MIN_CONF 58
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_MIN_MARGIN
#define VJ_TRACK_ALIGN_WIDE_MIN_MARGIN 14
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_STABLE_COUNT
#define VJ_TRACK_ALIGN_WIDE_STABLE_COUNT 3
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_STABLE_TOLERANCE_MS
#define VJ_TRACK_ALIGN_WIDE_STABLE_TOLERANCE_MS 650
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_CANDIDATE_TTL_MS
#define VJ_TRACK_ALIGN_WIDE_CANDIDATE_TTL_MS 9000L
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_POST_SNAP_COOLDOWN_MS
#define VJ_TRACK_ALIGN_WIDE_POST_SNAP_COOLDOWN_MS 10000L
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_REVERSAL_GUARD_MS
#define VJ_TRACK_ALIGN_WIDE_REVERSAL_GUARD_MS 30000L
#endif
#ifndef VJ_TRACK_ALIGN_LIVE_SNAP_MIN_OFFSET_MS
#define VJ_TRACK_ALIGN_LIVE_SNAP_MIN_OFFSET_MS 900
#endif
#ifndef VJ_TRACK_ALIGN_LIVE_SNAP_MIN_CONF
#define VJ_TRACK_ALIGN_LIVE_SNAP_MIN_CONF 88
#endif
#ifndef VJ_TRACK_ALIGN_LIVE_SNAP_LARGE_CONF
#define VJ_TRACK_ALIGN_LIVE_SNAP_LARGE_CONF 70
#endif
#ifndef VJ_TRACK_ALIGN_LIVE_SNAP_LARGE_OFFSET_MS
#define VJ_TRACK_ALIGN_LIVE_SNAP_LARGE_OFFSET_MS 4000
#endif
#ifndef VJ_TRACK_ALIGN_LIVE_SNAP_STABLE_COUNT
#define VJ_TRACK_ALIGN_LIVE_SNAP_STABLE_COUNT 3
#endif
#ifndef VJ_TRACK_ALIGN_LIVE_SNAP_LARGE_STABLE_COUNT
#define VJ_TRACK_ALIGN_LIVE_SNAP_LARGE_STABLE_COUNT 2
#endif
#ifndef VJ_TRACK_ALIGN_LIVE_SNAP_TOLERANCE_MS
#define VJ_TRACK_ALIGN_LIVE_SNAP_TOLERANCE_MS 450
#endif
#ifndef VJ_TRACK_ALIGN_LIVE_DYNAMIC_FULL_SCALE_MS
#define VJ_TRACK_ALIGN_LIVE_DYNAMIC_FULL_SCALE_MS 8000
#endif

#ifndef VJ_TRACK_ALIGN_CANDIDATE_NONE
#define VJ_TRACK_ALIGN_CANDIDATE_NONE 0
#endif
#ifndef VJ_TRACK_ALIGN_CANDIDATE_WIDE
#define VJ_TRACK_ALIGN_CANDIDATE_WIDE 1
#endif
#ifndef VJ_TRACK_ALIGN_CANDIDATE_LIVE
#define VJ_TRACK_ALIGN_CANDIDATE_LIVE 2
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_CONFLICT_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_CONFLICT_MIN_CONF 60
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_CONFLICT_MIN_MARGIN
#define VJ_TRACK_ALIGN_WIDE_CONFLICT_MIN_MARGIN 10
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_DELTA_MS
#define VJ_TRACK_ALIGN_WIDE_SMALL_DELTA_MS 900
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_STABLE_COUNT
#define VJ_TRACK_ALIGN_WIDE_SMALL_STABLE_COUNT 4
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_STABLE_COUNT
#define VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_STABLE_COUNT 3
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_MIN_OFFSET_MS
#define VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_MIN_OFFSET_MS 120
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_MIN_CONF 74
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_MIN_MARGIN
#define VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_MIN_MARGIN 28
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_AVG_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_AVG_MIN_CONF 65
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_REVERSE_TRIM_FRAMES
#define VJ_TRACK_ALIGN_WIDE_SMALL_REVERSE_TRIM_FRAMES 12
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_REVERSE_TRIM_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_SMALL_REVERSE_TRIM_MIN_CONF 88
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_REVERSE_TRIM_MIN_MARGIN
#define VJ_TRACK_ALIGN_WIDE_SMALL_REVERSE_TRIM_MIN_MARGIN 25
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_REVERSE_TRIM_MIN_AGE_MS
#define VJ_TRACK_ALIGN_WIDE_SMALL_REVERSE_TRIM_MIN_AGE_MS 6000L
#endif

#ifndef VJ_TRACK_ALIGN_LIVE_SNAP_TICK_INTERVAL_MS
#define VJ_TRACK_ALIGN_LIVE_SNAP_TICK_INTERVAL_MS 500L
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_STRICT_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_SMALL_STRICT_MIN_CONF 88
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_STRICT_MIN_MARGIN
#define VJ_TRACK_ALIGN_WIDE_SMALL_STRICT_MIN_MARGIN 28
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SMALL_STRICT_AVG_CONF
#define VJ_TRACK_ALIGN_WIDE_SMALL_STRICT_AVG_CONF 88
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_LIVE_AUTHORITY_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_LIVE_AUTHORITY_MIN_CONF 55
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_LIVE_AUTHORITY_MIN_OFFSET_MS
#define VJ_TRACK_ALIGN_WIDE_LIVE_AUTHORITY_MIN_OFFSET_MS 60
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_LIVE_HINT_AUTHORITY_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_LIVE_HINT_AUTHORITY_MIN_CONF 55
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_LIVE_HINT_AUTHORITY_MIN_OFFSET_MS
#define VJ_TRACK_ALIGN_WIDE_LIVE_HINT_AUTHORITY_MIN_OFFSET_MS 120
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MIN_CONF 25
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MIN_WIDE_CONF
#define VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MIN_WIDE_CONF 80
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MIN_MARGIN
#define VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MIN_MARGIN 30
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MIN_OFFSET_MS
#define VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MIN_OFFSET_MS 350
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MAX_DIFF_FR
#define VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MAX_DIFF_FR 12
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_LIVE_AUTHORITY_TOLERANCE_MS
#define VJ_TRACK_ALIGN_WIDE_LIVE_AUTHORITY_TOLERANCE_MS 80
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_LIVE_CONFLICT_SUPPRESS_CONF
#define VJ_TRACK_ALIGN_WIDE_LIVE_CONFLICT_SUPPRESS_CONF 70
#endif


#ifndef VJ_TRACK_ALIGN_WIDE_SOURCE_READY_HOP_MS
#define VJ_TRACK_ALIGN_WIDE_SOURCE_READY_HOP_MS 10
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SOURCE_READY_LATENCY_STEPS
#define VJ_TRACK_ALIGN_WIDE_SOURCE_READY_LATENCY_STEPS 48
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SOURCE_RETRY_MS
#define VJ_TRACK_ALIGN_WIDE_SOURCE_RETRY_MS 400L
#endif


#ifndef VJ_TRACK_ALIGN_WIDE_SHORT_PROBE_MS
#define VJ_TRACK_ALIGN_WIDE_SHORT_PROBE_MS 2200
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SHORT_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_SHORT_MIN_CONF 42
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SHORT_MIN_MARGIN
#define VJ_TRACK_ALIGN_WIDE_SHORT_MIN_MARGIN 8
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_SHORT_AGREE_MS
#define VJ_TRACK_ALIGN_WIDE_SHORT_AGREE_MS 850
#endif


#ifndef VJ_TRACK_ALIGN_WIDE_HINT_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_HINT_MIN_CONF 18
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_HINT_MIN_OFFSET_MS
#define VJ_TRACK_ALIGN_WIDE_HINT_MIN_OFFSET_MS 500
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_HINT_RADIUS_MS
#define VJ_TRACK_ALIGN_WIDE_HINT_RADIUS_MS 2400
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_HINT_STEP_MS
#define VJ_TRACK_ALIGN_WIDE_HINT_STEP_MS 250
#endif

#ifndef VJ_TRACK_ALIGN_WIDE_HINT_ACCEPT_MS
#define VJ_TRACK_ALIGN_WIDE_HINT_ACCEPT_MS 1800
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_HINT_SCORE_BONUS
#define VJ_TRACK_ALIGN_WIDE_HINT_SCORE_BONUS 28
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_HINT_FAR_PENALTY
#define VJ_TRACK_ALIGN_WIDE_HINT_FAR_PENALTY 20
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_QUIET_SUMMARY_CONF
#define VJ_TRACK_ALIGN_WIDE_QUIET_SUMMARY_CONF 35
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_QUIET_SUMMARY_MARGIN
#define VJ_TRACK_ALIGN_WIDE_QUIET_SUMMARY_MARGIN 8
#endif


#ifndef VJ_TRACK_ALIGN_WIDE_ACQUIRE_SEARCH_INTERVAL_MS
#define VJ_TRACK_ALIGN_WIDE_ACQUIRE_SEARCH_INTERVAL_MS 650L
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_ACQUIRE_STEP_MS
#define VJ_TRACK_ALIGN_WIDE_ACQUIRE_STEP_MS 250
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_ACQUIRE_PROBE_MS
#define VJ_TRACK_ALIGN_WIDE_ACQUIRE_PROBE_MS 2200
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_ACQUIRE_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_ACQUIRE_MIN_CONF 26
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_ACQUIRE_MIN_MARGIN
#define VJ_TRACK_ALIGN_WIDE_ACQUIRE_MIN_MARGIN 4
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_ACQUIRE_AVG_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_ACQUIRE_AVG_MIN_CONF 28
#endif
#ifndef VJ_TRACK_ALIGN_WIDE_ACQUIRE_STABLE_COUNT
#define VJ_TRACK_ALIGN_WIDE_ACQUIRE_STABLE_COUNT 2
#endif


#ifndef VJ_TRACK_ALIGN_WIDE_OFFER_MIN_CONF
#define VJ_TRACK_ALIGN_WIDE_OFFER_MIN_CONF 60
#endif

#define PSLOW_A 3
#define PSLOW_B 4


void vj_audio_declick_observe(const void *owner, const uint8_t *buf, int samples,
                              int frame_bytes, int path, int speed, int dir);
int vj_scratch_process(void *ptr,
                       short *output,
                       int max_out_frames,
                       const short *input,
                       int src_frames,
                       double speed);
int vj_audio_render_slow_stream_bend_s16(uint8_t *dst,
                                           int dst_samples,
                                           const uint8_t *src,
                                           int source_base_sample,
                                           int context_samples,
                                           int slice_count,
                                           int start_stretched_sample,
                                           int phase_offset_start,
                                           int phase_offset_end,
                                           int frame_bytes);
int vj_audio_render_slow_stream_turn_s16(uint8_t *dst,
                                           int dst_samples,
                                           const uint8_t *src,
                                           int source_base_sample,
                                           int context_samples,
                                           int slice_count,
                                           int start_stretched_sample,
                                           int phase_offset_start,
                                           int phase_offset_end,
                                           int frame_bytes);
int vj_audio_render_slow_stream_velocity_turn_s16(uint8_t *dst,
                                                  int dst_samples,
                                                  const uint8_t *src,
                                                  int source_base_sample,
                                                  int context_samples,
                                                  int slice_count,
                                                  int start_stretched_sample,
                                                  int phase_offset_start,
                                                  int phase_offset_end,
                                                  int frame_bytes);


typedef struct {
    uint8_t *Y;
    uint8_t *Cb;
    uint8_t *Cr;
    uint8_t *alpha;
    uint8_t *P0;
    uint8_t *P1;
    int      ssm;
    int      alpha_valid;
    int      fx_id;
} ycbcr_frame;

typedef struct {
    int fader_active;
    int fade_method;
    int fade_value;
    int fade_entry;
    int fade_alpha;
    int follow_fade;
    int follow_now[2];
    int follow_run;
    int fx_status;
    int enc_active;
    int type;
    int active;
} varcache_t;

extern uint8_t pixel_Y_lo_;


static long vj_frame_rand(long long frame_num, long start, long end, unsigned long long seed) {
    if (start >= end)
        return start;

    unsigned long long x = ((unsigned long long)frame_num ^ seed);

    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    x = x ^ (x >> 31);

    const unsigned long long range = (unsigned long long)((end - start) + 1);
    return start + (long)(x % range);
}

static inline int vj_perform_clampi(int v, int lo, int hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

#ifndef VJ_SILENCE_AUDIO_RATE
#define VJ_SILENCE_AUDIO_RATE 48000
#endif
#ifndef VJ_SILENCE_AUDIO_CHANS
#define VJ_SILENCE_AUDIO_CHANS 2
#endif
#ifndef VJ_SILENCE_AUDIO_BITS
#define VJ_SILENCE_AUDIO_BITS 16
#endif

static inline editlist *vj_perform_audio_editlist(veejay_t *info)
{
    return info->current_edit_list ? info->current_edit_list : info->edit_list;
}

static inline int vj_perform_audio_params_valid(const editlist *el)
{
    return el &&
           el->video_fps > 0.0 &&
           el->audio_rate > 0 &&
           el->audio_chans > 0 &&
           el->audio_bits > 0 &&
           el->audio_bps > 0;
}

static inline int vj_perform_audio_media_valid(const editlist *el)
{
    return el && el->has_audio && vj_perform_audio_params_valid(el);
}

/* whole audio samples per video frame, 0 when the editlist has no usable rate or fps */
static inline int vj_perform_audio_samples_per_frame(const editlist *el)
{
    if(!el || el->audio_rate <= 0 || el->video_fps <= 0.0)
        return 0;
    return (int)((double)el->audio_rate / el->video_fps);
}

#ifdef HAVE_JACK
static volatile int  vj_audio_jack_start_failures_ = 0;
static volatile int  vj_audio_jack_start_giveup_ = 0;
static volatile long vj_audio_jack_start_first_fail_ms_ = 0;
static volatile long vj_audio_jack_start_next_retry_ms_ = 0;
static volatile long vj_audio_jack_start_last_log_ms_ = 0;

static long vj_audio_jack_start_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ((long)ts.tv_sec * 1000L) + ((long)ts.tv_nsec / 1000000L);
}

static long vj_audio_jack_start_delay_ms(int failures)
{
    long delay = VJ_AUDIO_JACK_START_RETRY_INITIAL_MS;

    if(failures < 1)
        failures = 1;

    while(failures > 1 && delay < VJ_AUDIO_JACK_START_RETRY_MAX_MS) {
        delay *= 2L;
        if(delay > VJ_AUDIO_JACK_START_RETRY_MAX_MS)
            delay = VJ_AUDIO_JACK_START_RETRY_MAX_MS;
        failures--;
    }

    return delay;
}

static void vj_audio_jack_start_backoff_reset(void)
{
    atomic_store_int(&vj_audio_jack_start_failures_, 0);
    atomic_store_int(&vj_audio_jack_start_giveup_, 0);
    atomic_store_long(&vj_audio_jack_start_first_fail_ms_, 0);
    atomic_store_long(&vj_audio_jack_start_next_retry_ms_, 0);
    atomic_store_long(&vj_audio_jack_start_last_log_ms_, 0);
}

static int vj_audio_jack_start_may_attempt(long now_ms)
{
    long next_ms;

    if(atomic_load_int(&vj_audio_jack_start_giveup_))
        return 0;

    next_ms = atomic_load_long(&vj_audio_jack_start_next_retry_ms_);
    if(next_ms > 0 && now_ms < next_ms)
        return 0;

    return 1;
}

static void vj_audio_jack_start_note_failure(long now_ms, const char *reason)
{
    int failures;
    long first_ms;
    long elapsed_ms;
    long delay_ms;
    long last_log_ms;
    int giveup;

    failures = atomic_load_int(&vj_audio_jack_start_failures_) + 1;
    atomic_store_int(&vj_audio_jack_start_failures_, failures);

    first_ms = atomic_load_long(&vj_audio_jack_start_first_fail_ms_);
    if(first_ms <= 0) {
        first_ms = now_ms;
        atomic_store_long(&vj_audio_jack_start_first_fail_ms_, first_ms);
    }

    elapsed_ms = now_ms - first_ms;
    if(elapsed_ms < 0)
        elapsed_ms = 0;

    giveup = (failures >= VJ_AUDIO_JACK_START_RETRY_GIVEUP_ATTEMPTS ||
              elapsed_ms >= VJ_AUDIO_JACK_START_RETRY_GIVEUP_MS);

    if(giveup) {
        atomic_store_int(&vj_audio_jack_start_giveup_, 1);
        atomic_store_long(&vj_audio_jack_start_next_retry_ms_, 0);
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO] JACK playback disabled after %d failed attempt%s (%ld ms): %s. "
                   "On PipeWire JACK systems, start veejay through 'pw-jack' or fix the JACK environment.",
                   failures, failures == 1 ? "" : "s", elapsed_ms,
                   reason ? reason : "connection failed");
        return;
    }

    delay_ms = vj_audio_jack_start_delay_ms(failures);
    atomic_store_long(&vj_audio_jack_start_next_retry_ms_, now_ms + delay_ms);

    last_log_ms = atomic_load_long(&vj_audio_jack_start_last_log_ms_);
    if(last_log_ms <= 0 ||
       (now_ms - last_log_ms) >= VJ_AUDIO_JACK_START_RETRY_LOG_MIN_MS ||
       failures <= 2)
    {
        atomic_store_long(&vj_audio_jack_start_last_log_ms_, now_ms);
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO] JACK playback unavailable (%s, attempt %d/%d); retry in %.1f s",
                   reason ? reason : "connection failed",
                   failures, VJ_AUDIO_JACK_START_RETRY_GIVEUP_ATTEMPTS,
                   ((double)delay_ms) / 1000.0);
    }
}

static int vj_perform_prepare_silence_audio_params(editlist *el)
{
    if(!el || el->video_fps <= 0.0)
        return 0;

    if(el->audio_rate <= 0)
        el->audio_rate = VJ_SILENCE_AUDIO_RATE;

    if(el->audio_chans <= 0)
        el->audio_chans = VJ_SILENCE_AUDIO_CHANS;
    else if(el->audio_chans > 2)
        el->audio_chans = 2;

    if(el->audio_bits <= 0 || (el->audio_bits % 8) != 0)
        el->audio_bits = VJ_SILENCE_AUDIO_BITS;

    if(el->audio_bps <= 0)
        el->audio_bps = el->audio_chans * (el->audio_bits / 8);

    return vj_perform_audio_params_valid(el);
}
#endif


#define CACHE_TOP 0
#define CACHE 1
#define CACHE_SIZE (SAMPLE_MAX_EFFECTS+CACHE) * 2


#define AC_STATE_IDLE      0
#define AC_STATE_PRODUCING 1
#define AC_STATE_READY     2
#define AC_STATE_CONSUMING 3

typedef struct {
    volatile long long offset;
    long long start;
    long long end;
    long long last_resampled_frame;
    int consumed_samples;
    int  sample_id;
    int  sample_type;
    int  direction;
    int  max_sfd;
    int  cur_sfd;
    int  direction_changed;
    int  audio_last_stretched_samples;
    int  audio_src_offset;
    int  speed;
    int loopmode;
    int audio_total_samples;
    int last_resampled_dir;
    float last_rms_slope;
   	int		prev_n_samples;
    int audio_diag_valid;
    int audio_diag_frame_bytes;
    uint8_t audio_diag_prev_frame[64];
    uint8_t audio_diag_last_frame[64];
    uint8_t audio_turn_history[AUDIO_TURN_HISTORY_BYTES];
    int audio_turn_history_samples;
    int audio_turn_history_frame_bytes;
    int frame_in_history[8];
    int flip_lock;
    int pending_flip_dir;
    int audio_phase_offset_valid;
    int audio_phase_offset_samples;
    int audio_phase_offset_dir;
    int audio_phase_offset_sfd;
    int audio_phase_offset_start_slice;
    unsigned long long random_state;

    int scratch_initialized;
    double scratch_pos;
    double scratch_vel;
    double scratch_target_vel;
    double scratch_last_sync_pos;
    double scratch_last_sync_error;
    double scratch_sync_bias;
    int scratch_sync_hold_blocks;
    int scratch_stable_blocks;
    int scratch_last_dir;
    int scratch_last_sfd;
    int scratch_ramp_left;
    int scratch_last_reset;
} sample_b_t;

#define SLOW_SCRATCH_MAX_CTX_FRAMES 16

typedef struct
{
    int valid;
    int frames;
    long long first_frame;
    long long last_frame;
    int frame_len[SLOW_SCRATCH_MAX_CTX_FRAMES];
    int frame_off[SLOW_SCRATCH_MAX_CTX_FRAMES];
    double exact_start[SLOW_SCRATCH_MAX_CTX_FRAMES];
    double exact_len[SLOW_SCRATCH_MAX_CTX_FRAMES];
} slow_scratch_ctx_map_t;

typedef struct
{
    int sample_id;
    int mode;
    int entry;
    ycbcr_frame *frame;
} performer_cache_t;

/* slow motion (frame repeat) of one pair of source buffers (p0, p1): the
   pair they hold, the in-between shown last and the motion state */
typedef struct {
    int valid;
    int sample_id;
    editlist *el;
    int frames;                 /* frame repeat N of the pair */
    long long p0_frame;
    long long p1_frame;
    int p1_loaded;              /* p1 decoded (Hold does not need it) */
    int phase;                  /* 0 .. N-1, in-between shown last */
    vj_slowmo_t *motion;        /* allocated when Motion mode is first used */
} vj_perform_slow_t;

/* slow[] of performer_t: the primary source, then chain entry n at 1 + n */
#define VJ_PERFORM_SLOW_PRIMARY 0
#define VJ_PERFORM_SLOW_SLOTS (SAMPLE_MAX_EFFECTS + 1)

typedef struct
{
    varcache_t pvar_;
    VJFrame *rgba_frame[2];
    uint8_t *rgba_buffer[2];

    VJFrame *yuva_frame[2];
    VJFrame *yuv420_frame[2];
    ycbcr_frame **frame_buffer;
    ycbcr_frame **primary_buffer;

    uint8_t *audio_buffer[SAMPLE_MAX_EFFECTS];
    uint8_t *audio_silence_;
    uint8_t *lin_audio_buffer_;
    uint8_t *top_audio_buffer;
    size_t top_audio_buffer_capacity;
    uint8_t *external_audio_history;
    size_t external_audio_history_capacity;
    size_t external_audio_history_write;
    size_t external_audio_history_filled;
    int external_audio_history_frame_bytes;
    long long external_audio_history_abs_write;
    int external_audio_history_gen;     /* counts the resets */
    double external_audio_read_pos;
    double external_audio_read_vel;
    long long external_audio_tape_feed_abs;
    int external_audio_tape_feed_valid;
    int external_audio_live_reverse_valid;
    long long external_audio_live_reverse_start;
    long long external_audio_live_reverse_end;
    uint8_t *external_audio_context;
    size_t external_audio_context_capacity;
    int external_audio_transport_active;
    void *external_audio_declick_state; /* offline renderer: its own declick state */
    int audio_mix_last_effective_mode;
    int audio_mix_external_entry_ramp_left;
    int audio_mix_external_last_frame_bytes;
    int external_audio_last_speed;
    int external_audio_last_rate_key;
    int external_audio_last_sync_key;
    uint8_t external_audio_prev_frame[64];
    int external_audio_prev_valid;
    int external_audio_prev_frame_bytes;
    long long clip_target_last_frame;
    int clip_target_last_mode;
    int clip_target_last_id;
    long track_align_last_wide_search_ms;
    int track_align_last_wide_search_mode;
    int track_align_last_wide_search_id;
    long track_align_last_wide_snap_ms;
    int track_align_last_wide_snap_delta;
    long track_align_candidate_ms;
    int track_align_candidate_delta;
    int track_align_candidate_conf;
    int track_align_candidate_margin;
    int track_align_candidate_last_conf;
    int track_align_candidate_last_margin;
    int track_align_candidate_sum_conf;
    int track_align_candidate_sum_margin;
    int track_align_candidate_count;
    int track_align_candidate_kind;
    long track_align_wide_bucket_ms[VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS];
    int track_align_wide_bucket_delta[VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS];
    int track_align_wide_bucket_score[VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS];
    int track_align_wide_bucket_obs[VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS];
    int track_align_wide_bucket_min_conf[VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS];
    int track_align_wide_bucket_min_margin[VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS];
    int track_align_wide_bucket_last_conf[VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS];
    int track_align_wide_bucket_last_margin[VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS];
    int track_align_wide_bucket_large_seen;
    int track_align_seen_reacquire_seq;
    long track_align_last_reacquire_ms;
    long track_align_last_servo_offer_ms;
    long track_align_servo_candidate_ms;
    int track_align_servo_sign;
    int track_align_servo_count;
    int track_align_servo_min_conf;
    int track_align_last_sync_mode;
    int track_align_last_sync_target_mode;
    int track_align_last_sync_reset_seq;
    int play_audio_sample_;
    uint8_t *audio_rec_buffer;
    long long audio_rec_frame_index;
    int audio_rec_rate_key;
    double audio_rec_fps_key;
    uint8_t *audio_render_buffer;
    size_t audio_render_buffer_capacity;
    uint8_t *audio_downmix_buffer;
    uint8_t *audio_chain_final_buffer;
    uint8_t *down_sample_buffer;
    uint8_t *down_sample_rec_buffer;
    uint8_t *temp_buffer[4];
    VJFrame temp_frame;
    int temp_alpha_valid;
    uint8_t *subrender_buffer[4];
    void *rgba2yuv_scaler;
    void *yuv2rgba_scaler;
    void *yuv420_scaler;
    int fx_rgb_format;
    int fx_yuv_format;
    uint8_t *pribuf_area;
    size_t pribuf_len;
    uint8_t *fx_chain_buffer;
    size_t fx_chain_buflen;
    uint8_t *output_hold_buffer;
    size_t output_hold_buflen;

    VJFrame *tmp1;
    VJFrame *tmp2;

    int chain_id;

    audio_edge_t *audio_edge;

    sample_b_t sample_b;
    sample_b_t sample_a;

    void *audio_scratcher;

    ycbcr_frame *stream_source_cache;
    unsigned long long stream_source_cache_tick;
    int stream_source_cache_id;
    int stream_source_cache_valid;
    ycbcr_frame *sample_source_cache;
    unsigned long long sample_source_cache_tick;
    int sample_source_cache_id;
    int sample_source_cache_valid;
    performer_cache_t source_cached_frames[CACHE_SIZE];
    int source_n_cached_frames;
    vj_perform_slow_t slow[VJ_PERFORM_SLOW_SLOTS];

    /* reverse on a WAV route reads the WAV itself */
    void *wav_rev_reader;
    char wav_rev_path[4096];
    int wav_rev_loop;
    int wav_rev_failed;
    long wav_rev_target_ms;     /* WAV time of the block's frame, -1 none */
    double wav_rev_pos;         /* WAV frame the next block starts at */
    int wav_rev_active;
} performer_t;

static void vj_perform_track_align_clear_candidate(performer_t *p);
static void vj_perform_track_align_clear_wide_buckets(performer_t *p);

typedef struct audio_chain_t {
    int sample_id;
    int sample_type;
    long long start;
    long long end;
    int speed;
    int loopmode;
    uint8_t *buffer;
    editlist *el;
    float opacity;
    long long offset;
    int cur_sfd;
    int max_sfd;
    volatile int ready;
    int buffer_size;
    volatile int state;
} audio_chain_entry_t;

typedef struct {
    audio_chain_entry_t entries[SAMPLE_MAX_EFFECTS];
    int count;
    volatile int state;
} audio_chain_buffer_t;

typedef struct
{
    audio_chain_buffer_t audio_chain_buffers[VIDEO_QUEUE_LEN];
    int played_sample_ids[SAMPLE_MAX_EFFECTS];
    long long played_sample_positions[SAMPLE_MAX_EFFECTS];
    float *accum[VIDEO_QUEUE_LEN];
    volatile int audio_chain_index;
    void *encoder_;
    ycbcr_frame *preview_buffer;
    int preview_max_w;
    int preview_max_h;
    VJFrame pre_projection_preview_frame;
    uint8_t *pre_projection_preview_buffer;
    volatile int pre_projection_preview_valid;
    volatile long long pre_projection_preview_deadline_ms;
    pthread_mutex_t pre_projection_preview_mutex;
    int pre_projection_preview_mutex_initialized;
    performer_t *A;
    performer_t *B;
    VJFrame feedback_frame;
    uint8_t *feedback_buffer[4];
    VJFrame *offline_frame;
    float *fade_lut;
    float *gain_lut[2];
    int gain_lut_len;

} performer_global_t;

static const char *intro =
    "A visual instrument for GNU/Linux\n";

#define MLIMIT(var, low, high) \
    do { (var) = ((var) < (low)) ? (low) : (((var) > (high)) ? (high) : (var)); } while(0)


static const char *vj_playback_mode_label(int pm)
{
    switch (pm) {
        case VJ_PLAYBACK_MODE_PLAIN:  return "plain";
        case VJ_PLAYBACK_MODE_SAMPLE: return "sample";
        case VJ_PLAYBACK_MODE_TAG:    return "stream";
        default:                      return "unknown";
    }
}

static inline int vj_audio_mix_clampi(int v, int lo, int hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline int vj_audio_mix_clamp_mode(int mode)
{
    switch(mode) {
        case VJ_AUDIO_MIX_ORIGINAL_ONLY:
        case VJ_AUDIO_MIX_EXTERNAL_ONLY:
        case VJ_AUDIO_MIX_ORIGINAL_EXTERNAL:
            return mode;
        case VJ_AUDIO_MIX_FOLLOW_ROUTE:
        default:
            return VJ_AUDIO_MIX_FOLLOW_ROUTE;
    }
}

#ifndef VJ_AUDIO_MIX_ROUTE_SWITCH_GUARD_BLOCKS
#define VJ_AUDIO_MIX_ROUTE_SWITCH_GUARD_BLOCKS 1
#endif

/* -3 dB on the original + external blend between the end points of the
   crossfade: the equal-power gains sum to at most sqrt(2), so the trimmed
   sum never exceeds full scale and vj_audio_mix_sat never clips. Without
   it the blend would be 3 dB louder and two hot sources would peak up to
   3 dB over full scale, clipped here before the master dynamics
   (vj-audio-dynamics.h) could shape them. */
#ifndef VJ_AUDIO_MIX_HEADROOM_Q15
#define VJ_AUDIO_MIX_HEADROOM_Q15 23170
#endif

#ifndef VJ_AUDIO_MIX_EXTERNAL_ENTRY_RAMP_FRAMES
#define VJ_AUDIO_MIX_EXTERNAL_ENTRY_RAMP_FRAMES 128
#endif

#ifndef VJ_AUDIO_MIX_MONITOR_LATENCY_MS
#define VJ_AUDIO_MIX_MONITOR_LATENCY_MS 24
#endif

static inline int vj_audio_mix_effective_mode_from_values(int mode, int crossfade)
{
    mode = vj_audio_mix_clamp_mode(mode);
    crossfade = vj_audio_mix_clampi(crossfade, 0, 100);

    if(mode == VJ_AUDIO_MIX_ORIGINAL_EXTERNAL) {
        if(crossfade <= 0)
            return VJ_AUDIO_MIX_ORIGINAL_ONLY;
        if(crossfade >= 100)
            return VJ_AUDIO_MIX_EXTERNAL_ONLY;
    }

    return mode;
}

static inline int vj_audio_playback_is_stream(const veejay_t *info)
{
    return info && info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG;
}

static inline int vj_audio_playback_has_tag_audio(const veejay_t *info)
{
    return vj_audio_playback_is_stream(info) &&
           info->uc->sample_id > 0 &&
           vj_tag_has_audio(info->uc->sample_id);
}

static inline int vj_audio_playback_is_silent_stream(const veejay_t *info)
{
    return vj_audio_playback_is_stream(info) &&
           !vj_audio_playback_has_tag_audio(info);
}

static inline int vj_audio_mix_stream_safe_mode(const veejay_t *info, int mode)
{
    if(!vj_audio_playback_is_silent_stream(info))
        return mode;

    switch(mode) {
        case VJ_AUDIO_MIX_ORIGINAL_EXTERNAL:
        case VJ_AUDIO_MIX_EXTERNAL_ONLY:
            return VJ_AUDIO_MIX_EXTERNAL_ONLY;
        case VJ_AUDIO_MIX_ORIGINAL_ONLY:
        case VJ_AUDIO_MIX_FOLLOW_ROUTE:
        default:
            return mode;
    }
}

static inline int vj_audio_mix_route_family(int mode)
{
    switch(vj_audio_mix_clamp_mode(mode)) {
        case VJ_AUDIO_MIX_ORIGINAL_ONLY:     return VJ_RECORD_AUDIO_SOURCE_ORIGINAL;
        case VJ_AUDIO_MIX_EXTERNAL_ONLY:     return VJ_RECORD_AUDIO_SOURCE_EXTERNAL;
        case VJ_AUDIO_MIX_ORIGINAL_EXTERNAL: return VJ_RECORD_AUDIO_SOURCE_EXTERNAL;
        case VJ_AUDIO_MIX_FOLLOW_ROUTE:
        default:                             return VJ_RECORD_AUDIO_SOURCE_AUTO;
    }
}

#ifdef HAVE_JACK
static int vj_audio_mix_follow_route_family(veejay_t *info)
{
    video_playback_setup *settings = info ? info->settings : NULL;

    if(!settings)
        return VJ_RECORD_AUDIO_SOURCE_AUTO;

    if(vj_audio_sync_is_enabled(&settings->audio_sync)) {
        int source = atomic_load_int(&settings->audio_sync.source);
        int mode = atomic_load_int(&settings->audio_sync.mode);

        if(source == VJ_AUDIO_SYNC_SOURCE_NONE)
            return VJ_RECORD_AUDIO_SOURCE_SILENCE;

        if(source != VJ_AUDIO_SYNC_SOURCE_NONE &&
           mode != VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW &&
           vj_audio_sync_mode_uses_external_playback(mode))
            return VJ_RECORD_AUDIO_SOURCE_EXTERNAL;
    }

    if(vj_audio_playback_is_silent_stream(info))
        return VJ_RECORD_AUDIO_SOURCE_SILENCE;

    return VJ_RECORD_AUDIO_SOURCE_ORIGINAL;
}

static void vj_audio_mix_maybe_guard_route_change(veejay_t *info,
                                                  int old_mode,
                                                  int old_crossfade,
                                                  int new_mode,
                                                  int new_crossfade)
{
    int old_effective;
    int new_effective;
    int old_family;
    int new_family;
    int sync_mode;
    int mute;

    if(info->audio == NO_AUDIO)
        return;

    old_effective = vj_audio_mix_effective_mode_from_values(old_mode, old_crossfade);
    new_effective = vj_audio_mix_effective_mode_from_values(new_mode, new_crossfade);

    if(old_effective == new_effective)
        return;

    old_family = vj_audio_mix_route_family(old_effective);
    new_family = vj_audio_mix_route_family(new_effective);

    if(old_family == VJ_RECORD_AUDIO_SOURCE_AUTO)
        old_family = vj_audio_mix_follow_route_family(info);
    if(new_family == VJ_RECORD_AUDIO_SOURCE_AUTO)
        new_family = vj_audio_mix_follow_route_family(info);

    if(old_family == new_family &&
       old_effective != VJ_AUDIO_MIX_ORIGINAL_EXTERNAL &&
       new_effective != VJ_AUDIO_MIX_ORIGINAL_EXTERNAL)
        return;

    sync_mode = atomic_load_int(&info->settings->audio_sync.mode);
    mute = atomic_load_int(&info->settings->audio_mute);

    vj_perform_audio_source_transition_guard_ex(VJ_AUDIO_MIX_ROUTE_SWITCH_GUARD_BLOCKS,
                                                "audio-mix-route-switch",
                                                old_family,
                                                new_family,
                                                sync_mode,
                                                mute);
}
#endif

int vj_perform_set_audio_mix_mode(veejay_t *info, int mode)
{
    mode = vj_audio_mix_clamp_mode(mode);

#ifdef HAVE_JACK
    vj_audio_mix_maybe_guard_route_change(
        info,
        atomic_load_int(&info->settings->audio_mix_mode),
        atomic_load_int(&info->settings->audio_mix_crossfade),
        mode,
        atomic_load_int(&info->settings->audio_mix_crossfade));
#endif

    atomic_store_int(&info->settings->audio_mix_mode, mode);
    return mode;
}

int vj_perform_get_audio_mix_mode(veejay_t *info)
{
    return vj_audio_mix_clamp_mode(atomic_load_int(&info->settings->audio_mix_mode));
}

int vj_perform_set_audio_mix_crossfade(veejay_t *info, int crossfade)
{


    crossfade = vj_audio_mix_clampi(crossfade, 0, 100);

#ifdef HAVE_JACK
    vj_audio_mix_maybe_guard_route_change(
        info,
        atomic_load_int(&info->settings->audio_mix_mode),
        atomic_load_int(&info->settings->audio_mix_crossfade),
        atomic_load_int(&info->settings->audio_mix_mode),
        crossfade);
#endif

    atomic_store_int(&info->settings->audio_mix_crossfade, crossfade);
    return crossfade;
}

int vj_perform_get_audio_mix_crossfade(veejay_t *info)
{


    return vj_audio_mix_clampi(atomic_load_int(&info->settings->audio_mix_crossfade), 0, 100);
}

int vj_perform_get_audio_mix_effective_mode(veejay_t *info)
{
    return vj_audio_mix_effective_mode_from_values(
        atomic_load_int(&info->settings->audio_mix_mode),
        atomic_load_int(&info->settings->audio_mix_crossfade));
}


static  int vj_perform_preprocess_secundary( veejay_t *info, performer_t *p, int id, int mode,int parent_sub_format,int chain_entry, VJFrame **frames, VJFrameInfo *frameinfo );
static int vj_perform_get_frame_fx(veejay_t *info, int s1, long long nframe, VJFrame *src, VJFrame *dst, uint8_t *p0plane, uint8_t *p1plane, vj_perform_slow_t *slow);
static int vj_perform_sample_get_frame_cached(veejay_t *info, performer_t *p, int sample_id, int chain_entry, VJFrame *src, VJFrame *dst, uint8_t *p0_ref, uint8_t *p1_ref, int *dst_alpha_valid);

static void vj_perform_pre_chain(veejay_t *info, performer_t *p, VJFrame *frame, int *alpha_valid);
static int vj_perform_post_chain_sample(veejay_t *info,performer_t *p, VJFrame *frame,int sample_id);
static int vj_perform_post_chain_tag(veejay_t *info,performer_t*p, VJFrame *frame, int sample_id);
static void vj_perform_plain_fill_buffer(veejay_t * info,performer_t *p,VJFrame *dst,int sample_id, int mode, long frame_num);
static void vj_perform_tag_fill_buffer(veejay_t * info, performer_t *p, VJFrame *dst, int sample_id);
static int vj_perform_apply_secundary_tag(veejay_t * info, performer_t *p, int sample_id,int type, int chain_entry, VJFrame *src, VJFrame *dst,uint8_t *p0, uint8_t *p1, int subrender, int *dst_alpha_valid);
static int vj_perform_apply_secundary(veejay_t * info, performer_t *p, int this_sample_id,int sample_id,int type, int chain_entry, VJFrame *src, VJFrame *dst,uint8_t *p0, uint8_t *p1, int subrender, int *dst_alpha_valid);
static void vj_perform_tag_complete_buffers(veejay_t * info, performer_t *p, vjp_kf *effect_info, int *h, VJFrame *f0, VJFrame *f1, int sample_id, int pm, vjp_kf *setup, sample_eff_chain **chain, vj_tag *tag);
static void vj_perform_sample_complete_buffers(veejay_t * info, performer_t *p, vjp_kf *effect_info, int *h, VJFrame *f0, VJFrame *f2, int sample_id, int pm, vjp_kf *setup, sample_eff_chain **chain, sample_info *si);
static void vj_perform_apply_first(veejay_t *info, performer_t *p, vjp_kf *todo_info, VJFrame **frames, sample_eff_chain *entry, int e, int c, long long n_frames, void *ptr, int playmode, int *alpha_a_valid, int *alpha_b_valid);
static int vj_perform_render_sample_frame(veejay_t *info, performer_t *p, uint8_t *frame[4], int sample, int type);
static int vj_perform_render_tag_frame(veejay_t *info, uint8_t *frame[4]);
static int vj_perform_record_commit_single(veejay_t *info);
static void vj_perform_end_transition(veejay_t *info, int mode, int sample);
static int vj_perform_format_changed_rgb(performer_t *p, VJFrame *frame);
static int vj_perform_format_changed_yuv(performer_t *p, VJFrame *frame);

#ifdef HAVE_JACK
extern void vj_jack_set_input_passthrough(int enabled);
static int vj_perform_queue_audio_frame_impl(veejay_t *info,
                                             void *ptr,
                                             uint8_t *a_buf,
                                             int speed,
                                             long long target_frame,
                                             int sample_id,
                                             int *audio_sample_ptr);


int vj_audio_sync_track_align_source_ready(vj_audio_sync_shared_t *s,
                                           int min_source_features);
int vj_audio_sync_track_align_last_snap(vj_audio_sync_shared_t *s,
                                        long *snap_ms,
                                        int *delta_frames);
int vj_audio_beat_transport_is_internal(vj_audio_beat_shared_t *s);
void vj_audio_beat_user_transport_override(veejay_t *v,
                                           vj_audio_beat_shared_t *s,
                                           int requested_speed);
#endif

static int vj_perform_set_speed_beat_aware(veejay_t *info, int speed, int force_seek)
{
#ifdef HAVE_JACK
    if(info && info->settings)
    {
        video_playback_setup *settings = info->settings;

        if(!vj_audio_beat_transport_is_internal(&settings->audio_beat))
            vj_audio_beat_user_transport_override(info, &settings->audio_beat, speed);
    }
#endif

    return veejay_set_speed(info, speed, force_seek);
}

static void vj_perform_set_444__(VJFrame *frame)
{
    frame->ssm = 1;
    frame->shift_h = 0;
    frame->shift_v = 0;
    frame->uv_width = frame->width;
    frame->uv_height = frame->height;
    frame->uv_len = frame->len;
    frame->stride[1] = frame->stride[0];
    frame->stride[2] = frame->stride[0];
    frame->format = (frame->range ? PIX_FMT_YUVJ444P : PIX_FMT_YUV444P);
}

static void vj_perform_set_422__( VJFrame *frame)
{
    frame->shift_h = 1;
    frame->shift_v = 0;
    frame->uv_width = frame->width/2;
    frame->uv_height = frame->height;
    frame->uv_len = frame->uv_width * frame->uv_height;
    frame->stride[1] = frame->uv_width;
    frame->stride[2] = frame->stride[1];
    frame->format = (frame->range ? PIX_FMT_YUVJ422P : PIX_FMT_YUV422P);
    frame->ssm = 0;
}

#define vj_perform_set_444(f)  vj_perform_set_444__( f)
#define vj_perform_set_422(f)  vj_perform_set_422__( f)

static inline void vj_perform_sync_primary_ssm(performer_t *p, const VJFrame *frame)
{
    if(p && frame && frame->data[0] == p->primary_buffer[0]->Y)
        p->primary_buffer[0]->ssm = frame->ssm;
}

static inline void vj_perform_sync_frame_ssm(performer_t *p, int chain_entry, const VJFrame *frame)
{
    if(p && frame && chain_entry >= 0 && chain_entry < SAMPLE_MAX_EFFECTS &&
       frame->data[0] == p->frame_buffer[chain_entry]->Y)
        p->frame_buffer[chain_entry]->ssm = frame->ssm;
}

static inline void vj_perform_frame_from_ssm(VJFrame *frame, int ssm)
{
    if(ssm)
        vj_perform_set_444(frame);
    else
        vj_perform_set_422(frame);
}


static int vj_perform_ssm_debug_enabled(void)
{
    static int enabled = -1;

    if(enabled < 0)
    {
        const char *env = getenv("VEEJAY_PERFORM_SSM_DEBUG");
        enabled = (env && atoi(env) > 0) ? 1 : 0;
    }

    return enabled;
}

static int vj_perform_ssm_debug_every(void)
{
    static int every = -1;

    if(every < 0)
    {
        const char *env = getenv("VEEJAY_PERFORM_SSM_DEBUG_EVERY");
        every = env ? atoi(env) : 25;
        if(every < 0)
            every = 0;
    }

    return every;
}

static inline int vj_perform_ssm_debug_periodic(long long frame_num)
{
    int every = vj_perform_ssm_debug_every();

    if(every <= 0)
        return 0;

    return ((frame_num % every) == 0);
}

typedef struct
{
    int enabled;
    int interval_ms;
} vj_perform_sample_diag_config_t;

static pthread_once_t vj_perform_sample_diag_once_ = PTHREAD_ONCE_INIT;
static vj_perform_sample_diag_config_t vj_perform_sample_diag_config_ = { 0, 1000 };

static void vj_perform_sample_diag_config_init(void)
{
    const char *enabled = getenv("VEEJAY_PLAYBACK_DIAG");
    const char *interval = getenv("VEEJAY_PLAYBACK_DIAG_MS");

    if(!enabled || !*enabled)
        enabled = getenv("VEEJAY_SAMPLE_LOOP_DIAG");
    if(!interval || !*interval)
        interval = getenv("VEEJAY_SAMPLE_LOOP_DIAG_MS");

    if(enabled && *enabled && strcmp(enabled, "0") != 0 &&
       strcmp(enabled, "false") != 0 && strcmp(enabled, "off") != 0)
        vj_perform_sample_diag_config_.enabled = 1;

    if(interval && *interval) {
        char *end = NULL;
        long value = strtol(interval, &end, 10);
        if(end != interval && *end == '\0') {
            if(value < 250)
                value = 250;
            else if(value > 10000)
                value = 10000;
            vj_perform_sample_diag_config_.interval_ms = (int)value;
        }
    }
}

static int vj_perform_sample_diag_enabled(void)
{
    pthread_once(&vj_perform_sample_diag_once_,
                 vj_perform_sample_diag_config_init);
    return vj_perform_sample_diag_config_.enabled;
}

static uint64_t vj_perform_sample_diag_interval_ns(void)
{
    pthread_once(&vj_perform_sample_diag_once_,
                 vj_perform_sample_diag_config_init);
    return (uint64_t)vj_perform_sample_diag_config_.interval_ms * 1000000ULL;
}

static const char *vj_perform_sample_diag_edge_name(int edge_type)
{
    switch(edge_type) {
        case AUDIO_EDGE_RESET:     return "reset";
        case AUDIO_EDGE_JUMP:      return "jump";
        case AUDIO_EDGE_DIRECTION: return "direction";
        case AUDIO_EDGE_SILENCE:   return "silence";
        case AUDIO_EDGE_NONE:
        default:                   return "none";
    }
}

static void vj_perform_sample_diag_loop_edge(veejay_t *info,
                                             long long cur_frame,
                                             long long next_frame,
                                             long long start,
                                             long long end,
                                             int loop_type,
                                             int speed,
                                             int prev_dir,
                                             int next_dir,
                                             int edge_type,
                                             long long cur_slice,
                                             long long max_sfd,
                                             int seq_active,
                                             int seq_transition_active,
                                             int epoch_before)
{
    static _Thread_local uint64_t last_log_ns = 0;
    static _Thread_local uint64_t suppressed = 0;
    const uint64_t minimum_log_ns = 250000000ULL;
    const uint64_t now_ns = vj_perf_now_ns();

    if(!info->uc ||
       !vj_perform_sample_diag_enabled())
        return;

    if(last_log_ns != 0 && now_ns - last_log_ns < minimum_log_ns) {
        suppressed++;
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[PLAYBACK-DIAG][LOOP] sample=%d frame=%lld->%lld range=%lld..%lld loop=%d speed=%d dir=%d->%d edge=%s slice=%lld/%lld epoch=%d->%d sequence=%d/%d pending=%d suppressed=%llu",
               info->uc->sample_id,
               cur_frame,
               next_frame,
               start,
               end,
               loop_type,
               speed,
               prev_dir,
               next_dir,
               vj_perform_sample_diag_edge_name(edge_type),
               cur_slice,
               max_sfd,
               epoch_before,
               veejay_transport_epoch_get(info),
               seq_active,
               seq_transition_active,
               atomic_load_int(&info->settings->sequence_boundary),
               (unsigned long long)suppressed);

    suppressed = 0;
    last_log_ns = now_ns;
}

static const char *vj_perform_trace_mode_name(int mode)
{
    switch(mode)
    {
        case VJ_PLAYBACK_MODE_SAMPLE: return "sample";
        case VJ_PLAYBACK_MODE_TAG:    return "tag";
        case VJ_PLAYBACK_MODE_PLAIN:  return "plain";
        default:                      return "unknown";
    }
}

static const char *vj_perform_trace_subformat_name(int sub_format)
{
    switch(sub_format)
    {
        case 1:  return "needs-444";
        case 0:  return "legacy-unsafe";
        case -1: return "neutral";
        default: return "custom";
    }
}

static const char *vj_perform_trace_ssm_name(int ssm)
{
    return ssm ? "444" : "422";
}

static void vj_perform_trace_frame_state(const char *stage,
                                         int sample_id,
                                         int mode,
                                         int entry,
                                         int effect_id,
                                         const VJFrame *frame,
                                         ycbcr_frame *holder)
{
    if(!vj_perform_ssm_debug_enabled())
        return;

    veejay_msg(VEEJAY_MSG_DEBUG,
               "[PERF-SSM] %s sample=%d mode=%s entry=%d fx=%d frame=%p y=%p u=%p v=%p ssm=%s uv_len=%d stride_uv=%d holder=%p holder_ssm=%s",
               stage,
               sample_id,
               vj_perform_trace_mode_name(mode),
               entry,
               effect_id,
               (void *)frame,
               frame ? (void *)frame->data[0] : NULL,
               frame ? (void *)frame->data[1] : NULL,
               frame ? (void *)frame->data[2] : NULL,
               frame ? vj_perform_trace_ssm_name(frame->ssm) : "-",
               frame ? frame->uv_len : -1,
               frame ? frame->stride[1] : -1,
               (void *)holder,
               holder ? vj_perform_trace_ssm_name(holder->ssm) : "-");
}

static void vj_perform_trace_chain_entry(const char *stage,
                                         long long frame_num,
                                         int sample_id,
                                         int mode,
                                         int entry,
                                         const sample_eff_chain *fx_entry,
                                         int sub_format,
                                         int extra_frame,
                                         const VJFrame *primary,
                                         const VJFrame *secondary,
                                         int source_type,
                                         int channel,
                                         int subrender)
{
    if(!vj_perform_ssm_debug_enabled() || !vj_perform_ssm_debug_periodic(frame_num))
        return;

    veejay_msg(VEEJAY_MSG_DEBUG,
               "[PERF-SSM] %s frame=%lld sample=%d mode=%s entry=%d fx=%d e=%d beat=%d extra=%d sub=%d/%s src=%d chan=%d subrender=%d primary=%s secondary=%s p_uv=%d s_uv=%d pY=%p sY=%p",
               stage,
               frame_num,
               sample_id,
               vj_perform_trace_mode_name(mode),
               entry,
               fx_entry ? fx_entry->effect_id : -1,
               fx_entry ? fx_entry->e_flag : -1,
               fx_entry ? fx_entry->beat_flag : -1,
               extra_frame,
               sub_format,
               vj_perform_trace_subformat_name(sub_format),
               source_type,
               channel,
               subrender,
               primary ? vj_perform_trace_ssm_name(primary->ssm) : "-",
               secondary ? vj_perform_trace_ssm_name(secondary->ssm) : "-",
               primary ? primary->uv_len : -1,
               secondary ? secondary->uv_len : -1,
               primary ? (void *)primary->data[0] : NULL,
               secondary ? (void *)secondary->data[0] : NULL);
}

static void vj_perform_sample_tick_reset(performer_global_t *g) {
    veejay_memset( g->played_sample_ids, 0 , sizeof(g->played_sample_ids));
    veejay_memset( g->played_sample_positions, 0, sizeof(g->played_sample_positions));
}

static long long vj_perform_sample_already_ticked(performer_global_t *g, int target_id, int chain_id) {
    const size_t played_count = sizeof(g->played_sample_ids) / sizeof(g->played_sample_ids[0]);
    if(chain_id < 0 || (size_t)chain_id >= played_count)
        return -1;

    const size_t last = (size_t)chain_id;
    for(size_t i = 0; i <= last; i++) {
        if(g->played_sample_ids[i] == target_id)
            return g->played_sample_positions[i];
    }
    return -1;
}

static void vj_perform_sample_ticked(performer_global_t *g, int target_id, int chain_id, long long pos) {
    const size_t played_count = sizeof(g->played_sample_ids) / sizeof(g->played_sample_ids[0]);
    if(chain_id < 0 || (size_t)chain_id >= played_count)
        return;

    const size_t index = (size_t)chain_id;
    g->played_sample_ids[index] = target_id;
    g->played_sample_positions[index] = pos;
}


static void vj_perform_supersample(video_playback_setup *settings,performer_t *p, VJFrame *one, VJFrame *two, int sm, int chain_entry)
{
    int requested_sm = sm;
    int force_444 = (sm == 1);

    if(sm == 0) {
        force_444 = ((one && one->ssm) || (two && two->ssm));
        sm = -1;
    }

    if(one != NULL) {
        if(force_444 && one->ssm == 0) {
            if(vj_perform_ssm_debug_enabled())
                veejay_msg(VEEJAY_MSG_DEBUG,
                           "[PERF-SSM] supersample primary entry=%d requested_sub=%d/%s y=%p uv_len=%d -> 444",
                           chain_entry,
                           requested_sm,
                           vj_perform_trace_subformat_name(requested_sm),
                           (void *)one->data[0],
                           one->uv_len);
            chroma_supersample(settings->sample_mode, one, one->data);
            vj_perform_set_444(one);
        }
        vj_perform_sync_primary_ssm(p, one);
        vj_perform_sync_frame_ssm(p, chain_entry, one);
    }

    if(two != NULL) {
        if(force_444 && two->ssm == 0) {
            if(vj_perform_ssm_debug_enabled())
                veejay_msg(VEEJAY_MSG_DEBUG,
                           "[PERF-SSM] supersample secondary entry=%d requested_sub=%d/%s y=%p uv_len=%d -> 444",
                           chain_entry,
                           requested_sm,
                           vj_perform_trace_subformat_name(requested_sm),
                           (void *)two->data[0],
                           two->uv_len);
            chroma_supersample(settings->sample_mode, two, two->data);
            vj_perform_set_444(two);
        }
        else if(sm == -1 && chain_entry >= 0 && chain_entry < SAMPLE_MAX_EFFECTS &&
                p->frame_buffer[chain_entry]->ssm == 1 && two->ssm == 0 &&
                two->data[0] == p->frame_buffer[chain_entry]->Y) {
            if(vj_perform_ssm_debug_enabled())
                veejay_msg(VEEJAY_MSG_DEBUG,
                           "[PERF-SSM] supersample secondary-cache entry=%d requested_sub=%d/%s holder_ssm=444 y=%p uv_len=%d -> 444",
                           chain_entry,
                           requested_sm,
                           vj_perform_trace_subformat_name(requested_sm),
                           (void *)two->data[0],
                           two->uv_len);
            chroma_supersample(settings->sample_mode, two, two->data);
            vj_perform_set_444(two);
        }
        vj_perform_sync_frame_ssm(p, chain_entry, two);
        vj_perform_sync_primary_ssm(p, two);
    }
}

static void vj_perform_promote_extra_pair(video_playback_setup *settings, performer_t *p, VJFrame *primary, VJFrame *secondary, int sub_format, int chain_entry)
{
    int force_444 = (sub_format == 1 || primary->ssm != secondary->ssm);

    if(force_444 && vj_perform_ssm_debug_enabled() && primary->ssm != secondary->ssm)
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[PERF-SSM] extra-frame promote entry=%d requested_sub=%d/%s primary=%s secondary=%s",
                   chain_entry,
                   sub_format,
                   vj_perform_trace_subformat_name(sub_format),
                   vj_perform_trace_ssm_name(primary->ssm),
                   vj_perform_trace_ssm_name(secondary->ssm));

    vj_perform_supersample(settings, p, primary, secondary, force_444 ? 1 : sub_format, chain_entry);
}

static  void    vj_perform_copy3( uint8_t **input, uint8_t **output, int Y_len, int UV_len, int alpha_len )
{
    int     strides[4] = { Y_len, UV_len, UV_len, alpha_len };
    vj_frame_copy(input,output,strides);
}

static inline void vj_perform_alpha_fill(VJFrame *frame, int *alpha_valid, int value)
{
    veejay_memset(frame->data[3], value, frame->stride[3] * frame->height);
    *alpha_valid = 1;
}

static inline int vj_perform_alpha_prepare_a(video_playback_setup *settings, VJFrame *frame, int *alpha_valid)
{
    if(*alpha_valid)
        return 1;

    if(!settings->clear_alpha)
        return 0;

    vj_perform_alpha_fill(frame, alpha_valid, settings->alpha_value);
    return 1;
}

static inline int vj_perform_alpha_prepare_b(video_playback_setup *settings, VJFrame *frame, int *alpha_valid, int alpha_flags)
{
    if(*alpha_valid)
        return 1;

    if(settings->clear_alpha) {
        vj_perform_alpha_fill(frame, alpha_valid, settings->alpha_value);
        return 1;
    }

    if(alpha_flags & FLAG_ALPHA_IN_BLEND) {
        vj_perform_alpha_fill(frame, alpha_valid, 255);
        return 1;
    }

    return 0;
}

static inline int vj_perform_alpha_prepare_effect(video_playback_setup *settings, VJFrame **frames, int alpha_flags, int *alpha_a_valid, int *alpha_b_valid)
{
    if((alpha_flags & FLAG_ALPHA_SRC_A) &&
       !vj_perform_alpha_prepare_a(settings, frames[0], alpha_a_valid))
    {
        return 0;
    }

    if((alpha_flags & FLAG_ALPHA_SRC_B) &&
       !vj_perform_alpha_prepare_b(settings, frames[1], alpha_b_valid, alpha_flags))
    {
        return 0;
    }

    return 1;
}

static inline void vj_perform_alpha_commit_effect(int alpha_flags, int *alpha_a_valid)
{
    if(alpha_flags & FLAG_ALPHA_OUT)
        *alpha_a_valid = 1;
}

static inline void vj_copy_frame_holder(VJFrame *src, ycbcr_frame *data, VJFrame *dst) {
    int i;

    if(data != NULL) {
        dst->data[0] = data->Y;
        dst->data[1] = data->Cb;
        dst->data[2] = data->Cr;
        dst->data[3] = data->alpha;
    }

    dst->uv_len = src->uv_len;
    dst->len = src->len;
    dst->uv_width = src->uv_width;
    dst->uv_height = src->uv_height;
    dst->shift_v = src->shift_v;
    dst->shift_h = src->shift_h;
    dst->format = src->format;
    dst->width = src->width;
    dst->height = src->height;
    dst->ssm = src->ssm;

    for( i = 0; i < 4; i ++ ) {
        dst->stride[i] = src->stride[i];
    }

    dst->stand = src->stand;
    dst->fps = src->fps;
    dst->timecode = src->timecode;
}

#ifdef HAVE_JACK

#ifndef VJ_AUDIO_SOURCE_TRANSITION_GUARD_BLOCKS
#define VJ_AUDIO_SOURCE_TRANSITION_GUARD_BLOCKS 4
#endif

#ifndef VJ_AUDIO_SOURCE_TRANSITION_FADE_BLOCKS
#define VJ_AUDIO_SOURCE_TRANSITION_FADE_BLOCKS 3
#endif

static volatile int vj_audio_source_transition_guard_blocks_ = 0;
static volatile int vj_audio_source_transition_guard_seq_ = 0;
static volatile int vj_audio_source_transition_silence_bytes_ = 0;
static volatile int vj_audio_source_transition_fade_bytes_left_ = 0;
static volatile int vj_audio_source_transition_fade_bytes_total_ = 0;
static volatile int vj_audio_source_transition_frame_bytes_ = 0;



#ifndef VJ_RECORD_OUTPUT_AUDIO_TAP_SECONDS
#define VJ_RECORD_OUTPUT_AUDIO_TAP_SECONDS 8
#endif

static void vj_audio_record_tap_configure(vj_record_audio_tap_t *tap,
                                          int frame_bytes,
                                          int sample_rate)
{
    if(frame_bytes <= 0 || sample_rate <= 0)
        return;

    size_t capacity_frames = (size_t)sample_rate * (size_t)VJ_RECORD_OUTPUT_AUDIO_TAP_SECONDS;
    if(capacity_frames < 8192)
        capacity_frames = 8192;

    if(tap->buffer &&
       tap->capacity_frames == capacity_frames &&
       atomic_load_int(&tap->frame_bytes) == frame_bytes)
    {
        atomic_store_int(&tap->active, 1);
        return;
    }

    uint8_t *buffer = (uint8_t*) vj_calloc(capacity_frames * (size_t)frame_bytes);
    if(!buffer) {
        atomic_store_int(&tap->active, 0);
        return;
    }

    atomic_store_int(&tap->active, 0);
    __sync_synchronize();

    if(tap->buffer)
        free(tap->buffer);

    tap->buffer = buffer;
    tap->capacity_frames = capacity_frames;
    atomic_store_long_long(&tap->write_pos, 0);
    atomic_store_long_long(&tap->read_pos, 0);
    atomic_store_int(&tap->frame_bytes, frame_bytes);
    atomic_store_int(&tap->last_source, 0);
    atomic_store_int(&tap->last_mode, 0);
    atomic_store_long_long(&tap->underruns, 0);
    __sync_synchronize();
    atomic_store_int(&tap->active, 1);
}

static void vj_audio_record_tap_reset(vj_record_audio_tap_t *tap)
{
    long long write_pos = atomic_load_long_long(&tap->write_pos);
    atomic_store_long_long(&tap->read_pos, write_pos);
    atomic_store_long_long(&tap->underruns, 0);
    atomic_store_int(&tap->aligned, 0);
}

/* A recording's first frame takes its audio from the block the audio thread
   began VJ_RECORD_AUDIO_PAIR_BLOCKS presented frames after that frame, the
   frames after it the blocks that follow: the same pairing whatever the
   phase between the two threads when the recording starts. 0 while that
   block is not written yet. */
#define VJ_RECORD_AUDIO_PAIR_BLOCKS 1

static int vj_audio_record_tap_align(vj_record_audio_tap_t *tap, long long display_seq)
{
    const long long n = atomic_load_long_long(&tap->stamp_count);
    const long long read_pos = atomic_load_long_long(&tap->read_pos);
    const long long want = display_seq + VJ_RECORD_AUDIO_PAIR_BLOCKS;
    long long best_seq = -1;
    long long best_pos = -1;

    if(atomic_load_int(&tap->aligned))
        return 1;
    if(display_seq < 0) {
        atomic_store_int(&tap->aligned, 1);
        return 1;
    }

    __sync_synchronize();
    for(long long i = (n > VJ_RECORD_AUDIO_TAP_STAMPS ? n - VJ_RECORD_AUDIO_TAP_STAMPS : 0); i < n; i++) {
        const int k = (int)(i % VJ_RECORD_AUDIO_TAP_STAMPS);
        const long long seq = tap->stamp_seq[k];
        const long long pos = tap->stamp_pos[k];
        if(seq >= want && (best_seq < 0 || seq < best_seq)) {
            best_seq = seq;
            best_pos = pos;
        }
    }

    if(best_seq < 0)
        return 0;

    /* that block is gone, or the frames are not counted: as it starts */
    if(best_seq <= want + 1 &&
       best_pos <= atomic_load_long_long(&tap->write_pos) &&
       atomic_load_long_long(&tap->write_pos) - best_pos < (long long)tap->capacity_frames)
        atomic_store_long_long(&tap->read_pos, best_pos);
    else
        atomic_store_long_long(&tap->read_pos, read_pos);
    atomic_store_int(&tap->aligned, 1);
    return 1;
}

/* does the tap hold the samples of the next frame (or will a pop not wait for
   them anyway)? */
static int vj_audio_record_tap_ready(vj_record_audio_tap_t *tap, int frames, int frame_bytes, long long display_seq)
{
    long long available;

    if(!atomic_load_int(&tap->active) || !tap->buffer || tap->capacity_frames == 0 ||
       atomic_load_int(&tap->frame_bytes) != frame_bytes)
        return 1;
    if(!vj_audio_record_tap_align(tap, display_seq))
        return 0;

    available = atomic_load_long_long(&tap->write_pos) - atomic_load_long_long(&tap->read_pos);
    return available >= (long long)frames;
}

static void vj_audio_record_tap_write(vj_record_audio_tap_t *tap,
                                      const uint8_t *src,
                                      int frames,
                                      int source,
                                      int mode,
                                      long long display_seq)
{
    int frame_bytes = atomic_load_int(&tap->frame_bytes);
    size_t capacity = tap->capacity_frames;
    long long write_pos;
    long long read_pos;
    size_t pos;
    size_t first;

    if(!src || frames <= 0 || frame_bytes <= 0)
        return;
    if(!atomic_load_int(&tap->active) || !tap->buffer || capacity == 0)
        return;

    if((size_t)frames > capacity) {
        src += ((size_t)frames - capacity) * (size_t)frame_bytes;
        frames = (int)capacity;
    }

    write_pos = atomic_load_long_long(&tap->write_pos);
    read_pos = atomic_load_long_long(&tap->read_pos);

    {
        const long long n = atomic_load_long_long(&tap->stamp_count);
        const int k = (int)(n % VJ_RECORD_AUDIO_TAP_STAMPS);
        tap->stamp_pos[k] = write_pos;
        tap->stamp_seq[k] = display_seq;
        __sync_synchronize();
        atomic_store_long_long(&tap->stamp_count, n + 1);
    }

    if(read_pos > write_pos)
        read_pos = write_pos;

    if((write_pos + frames) - read_pos > (long long)capacity) {
        read_pos = (write_pos + frames) - (long long)capacity;
        atomic_store_long_long(&tap->read_pos, read_pos);
    }

    pos = (size_t)(write_pos % (long long)capacity);
    first = capacity - pos;
    if(first > (size_t)frames)
        first = (size_t)frames;

    veejay_memcpy(tap->buffer + (pos * (size_t)frame_bytes),
                  src,
                  first * (size_t)frame_bytes);

    if(first < (size_t)frames) {
        veejay_memcpy(tap->buffer,
                      src + (first * (size_t)frame_bytes),
                      ((size_t)frames - first) * (size_t)frame_bytes);
    }

    atomic_store_int(&tap->last_source, source);
    atomic_store_int(&tap->last_mode, mode);
    __sync_synchronize();
    atomic_store_long_long(&tap->write_pos, write_pos + frames);
}

static int vj_audio_record_tap_pop(vj_record_audio_tap_t *tap,
                                   uint8_t *dst,
                                   int frames,
                                   int frame_bytes)
{
    int tap_frame_bytes = atomic_load_int(&tap->frame_bytes);
    size_t capacity = tap->capacity_frames;
    long long write_pos;
    long long read_pos;
    long long available;
    int copied;
    size_t pos;
    size_t first;

    if(frames <= 0 || frame_bytes <= 0)
        return 0;

    /* taken: where the recording reads now stays */
    atomic_store_int(&tap->aligned, 1);

    if(!atomic_load_int(&tap->active) ||
       !tap->buffer || capacity == 0 ||
       tap_frame_bytes != frame_bytes)
    {
        veejay_memset(dst, 0, (size_t)frames * (size_t)frame_bytes);
        atomic_add_and_fetch_long_long(&tap->underruns, 1);
        return frames;
    }

    write_pos = atomic_load_long_long(&tap->write_pos);
    read_pos = atomic_load_long_long(&tap->read_pos);

    if(read_pos > write_pos)
        read_pos = write_pos;

    available = write_pos - read_pos;
    if(available > (long long)capacity) {
        read_pos = write_pos - (long long)capacity;
        available = capacity;
        atomic_store_long_long(&tap->read_pos, read_pos);
    }

    copied = (available < frames) ? (int)available : frames;

    if(copied > 0) {
        pos = (size_t)(read_pos % (long long)capacity);
        first = capacity - pos;
        if(first > (size_t)copied)
            first = (size_t)copied;

        veejay_memcpy(dst,
                      tap->buffer + (pos * (size_t)frame_bytes),
                      first * (size_t)frame_bytes);

        if(first < (size_t)copied) {
            veejay_memcpy(dst + (first * (size_t)frame_bytes),
                          tap->buffer,
                          ((size_t)copied - first) * (size_t)frame_bytes);
        }

        __sync_synchronize();
        atomic_store_long_long(&tap->read_pos, read_pos + copied);
    }

    if(copied < frames) {
        veejay_memset(dst + ((size_t)copied * (size_t)frame_bytes),
                      0,
                      (size_t)(frames - copied) * (size_t)frame_bytes);
        atomic_add_and_fetch_long_long(&tap->underruns, 1);
    }

    return frames;
}

void vj_perform_record_output_audio_tap_configure(veejay_t *info, int frame_bytes, int sample_rate)
{
    if(!info->recording)
        return;

    vj_audio_record_tap_configure(&info->recording->output_audio, frame_bytes, sample_rate);
    vj_audio_record_tap_configure(&info->recording->sync_audio, frame_bytes, sample_rate);
}

void vj_perform_record_output_audio_tap_reset(veejay_t *info)
{
    if(!info->recording)
        return;

    vj_audio_record_tap_reset(&info->recording->output_audio);
}

static void vj_perform_record_output_audio_tap_write(veejay_t *info, const uint8_t *src, int frames)
{
    if(!info->recording)
        return;

    vj_audio_record_tap_write(&info->recording->output_audio, src, frames, 0, 0,
                              atomic_load_long_long(&info->settings->display_frame.seq));
}

static int vj_perform_record_output_audio_tap_pop(veejay_t *info, uint8_t *dst, int frames, int frame_bytes)
{
    if(!info->recording) {
        veejay_memset(dst, 0, (size_t)frames * (size_t)frame_bytes);
        return frames;
    }

    return vj_audio_record_tap_pop(&info->recording->output_audio, dst, frames, frame_bytes);
}

static void vj_perform_record_sync_audio_tap_reset(veejay_t *info)
{
    if(!info->recording)
        return;

    vj_audio_record_tap_reset(&info->recording->sync_audio);
}

static void vj_perform_record_sync_audio_tap_write(veejay_t *info, const uint8_t *src, int frames, int source, int mode)
{
    if(!info->recording)
        return;

    vj_audio_record_tap_write(&info->recording->sync_audio, src, frames, source, mode,
                              atomic_load_long_long(&info->settings->display_frame.seq));
}

static int vj_perform_record_sync_audio_tap_pop(veejay_t *info, uint8_t *dst, int frames, int frame_bytes)
{
    if(!info->recording) {
        veejay_memset(dst, 0, (size_t)frames * (size_t)frame_bytes);
        return frames;
    }

    return vj_audio_record_tap_pop(&info->recording->sync_audio, dst, frames, frame_bytes);
}


void vj_perform_audio_source_transition_guard_ex(int blocks,
                                                 const char *reason,
                                                 int old_source,
                                                 int new_source,
                                                 int sync_mode,
                                                 int mute)
{
    int seq;

    (void)reason;
    (void)old_source;
    (void)new_source;
    (void)sync_mode;
    (void)mute;

    blocks = vj_perform_clampi(blocks, 0, 8);

    seq = atomic_load_int(&vj_audio_source_transition_guard_seq_) + 1;
    if(seq <= 0)
        seq = 1;

    atomic_store_int(&vj_audio_source_transition_guard_seq_, seq);
    atomic_store_int(&vj_audio_source_transition_guard_blocks_, blocks);
    atomic_store_int(&vj_audio_source_transition_silence_bytes_, 0);
    atomic_store_int(&vj_audio_source_transition_fade_bytes_left_, 0);
    atomic_store_int(&vj_audio_source_transition_fade_bytes_total_, 0);
    atomic_store_int(&vj_audio_source_transition_frame_bytes_, 0);
}

void vj_perform_audio_source_transition_guard(int blocks)
{
    vj_perform_audio_source_transition_guard_ex(blocks,
                                                "legacy-call",
                                                -1,
                                                -1,
                                                -1,
                                                -1);
}

static inline int vj_perform_audio_source_transition_guard_active(void)
{
    return atomic_load_int(&vj_audio_source_transition_guard_blocks_) > 0;
}

static inline int vj_perform_audio_source_transition_guard_left(void)
{
    return atomic_load_int(&vj_audio_source_transition_guard_blocks_);
}

int vj_perform_audio_source_transition_guard_pending(void)
{
    return atomic_load_int(&vj_audio_source_transition_guard_blocks_);
}

int vj_perform_audio_source_transition_silence_pending(void)
{
    return atomic_load_int(&vj_audio_source_transition_silence_bytes_);
}

int vj_perform_audio_source_transition_fade_pending(void)
{
    return atomic_load_int(&vj_audio_source_transition_fade_bytes_left_);
}

int vj_perform_audio_source_transition_guard_seq_debug(void)
{
    return atomic_load_int(&vj_audio_source_transition_guard_seq_);
}

static inline int vj_perform_audio_source_transition_guard_seq(void)
{
    return atomic_load_int(&vj_audio_source_transition_guard_seq_);
}

static inline int vj_perform_audio_source_transition_guard_consume_block(int frames,
                                                                         int frame_bytes,
                                                                         int audio_source,
                                                                         int mute,
                                                                         int *seq_out,
                                                                         int *left_before_out,
                                                                         int *left_after_out,
                                                                         int *silence_bytes_out,
                                                                         int *fade_bytes_out)
{
    int left = atomic_load_int(&vj_audio_source_transition_guard_blocks_);
    int seq = atomic_load_int(&vj_audio_source_transition_guard_seq_);
    int after;
    int silence_bytes;
    int fade_bytes = 0;

    if(seq_out)
        *seq_out = seq;
    if(left_before_out)
        *left_before_out = left;
    if(left_after_out)
        *left_after_out = left;
    if(silence_bytes_out)
        *silence_bytes_out = 0;
    if(fade_bytes_out)
        *fade_bytes_out = 0;

    if(left <= 0 || frames <= 0 || frame_bytes <= 0)
        return 0;

    silence_bytes = frames * frame_bytes;
    if(silence_bytes < 0)
        silence_bytes = 0;

    after = left - 1;
    atomic_store_int(&vj_audio_source_transition_guard_blocks_, after);
    atomic_store_int(&vj_audio_source_transition_frame_bytes_, frame_bytes);
    atomic_store_int(&vj_audio_source_transition_silence_bytes_, silence_bytes);

    if(left_after_out)
        *left_after_out = after;
    if(silence_bytes_out)
        *silence_bytes_out = silence_bytes;

    if(after == 0) {
        if(!mute &&
           (audio_source == VJ_RECORD_AUDIO_SOURCE_ORIGINAL ||
            audio_source == VJ_RECORD_AUDIO_SOURCE_AUTO))
        {
            fade_bytes = silence_bytes * VJ_AUDIO_SOURCE_TRANSITION_FADE_BLOCKS;
            atomic_store_int(&vj_audio_source_transition_fade_bytes_left_, fade_bytes);
            atomic_store_int(&vj_audio_source_transition_fade_bytes_total_, fade_bytes);
            if(fade_bytes_out)
                *fade_bytes_out = fade_bytes;
        } else {
            atomic_store_int(&vj_audio_source_transition_fade_bytes_left_, 0);
            atomic_store_int(&vj_audio_source_transition_fade_bytes_total_, 0);
        }

    }

    return 1;
}



static inline int vj_perform_audio_source_transition_take_silence_bytes(int want_bytes)
{
    int left = atomic_load_int(&vj_audio_source_transition_silence_bytes_);
    int take;

    if(left <= 0 || want_bytes <= 0)
        return 0;

    take = (left < want_bytes) ? left : want_bytes;
    atomic_store_int(&vj_audio_source_transition_silence_bytes_, left - take);
    return take;
}

static void vj_perform_audio_source_transition_apply_fade(uint8_t *source, int len)
{
    int frame_bytes;
    int left;
    int total;
    int fade_bytes;
    int start_done;
    int sample_count;

    if(source == NULL || len <= 0)
        return;

    left = atomic_load_int(&vj_audio_source_transition_fade_bytes_left_);
    total = atomic_load_int(&vj_audio_source_transition_fade_bytes_total_);
    frame_bytes = atomic_load_int(&vj_audio_source_transition_frame_bytes_);

    if(left <= 0 || total <= 0 || frame_bytes <= 0)
        return;

    fade_bytes = (left < len) ? left : len;
    if(fade_bytes <= 0)
        return;

    if(frame_bytes > 0)
        fade_bytes -= (fade_bytes % frame_bytes);
    if(fade_bytes <= 0)
        return;

    start_done = total - left;
    sample_count = fade_bytes / 2;


    if((frame_bytes & 1) == 0 && sample_count > 0) {
        int frames = fade_bytes / frame_bytes;
        int start_frame = start_done / frame_bytes;
        int total_frames = total / frame_bytes;
        int samples_per_frame = frame_bytes / 2;

            total_frames = (total_frames < 1) ? 1 : total_frames;

        for(int f = 0; f < frames; f++) {
            int num = start_frame + f + 1;
            num = (num > total_frames) ? total_frames : num;

            for(int s = 0; s < samples_per_frame; s++) {
                int idx = (f * samples_per_frame) + s;
                int off = idx * 2;
                int16_t v = (int16_t)((uint16_t)source[off] |
                                      ((uint16_t)source[off + 1] << 8));
                int scaled = ((int)v * num) / total_frames;
                scaled = vj_perform_clampi(scaled, -32768, 32767);
                source[off] = (uint8_t)(scaled & 0xff);
                source[off + 1] = (uint8_t)((scaled >> 8) & 0xff);
            }
        }
    }

    atomic_store_int(&vj_audio_source_transition_fade_bytes_left_, left - fade_bytes);

}


/*
 * Output stage: every block that leaves the engine goes through
 * vj_perform_output_write(), which applies the master volume and then the
 * master dynamics (vj-audio-dynamics.h) before handing the block to JACK.
 *
 * Output meter, taken from the block as written, after the master volume
 * and the dynamics: the peak is the largest |sample| written since the
 * status line last took it, the clip count is the number of written blocks
 * with a sample at full scale. With the soft clipper or the limiter and a
 * ceiling below 0 dBFS nothing reaches full scale, so the count only grows
 * in hard clip mode or with the ceiling at 0 dBFS. While JACK input
 * passthrough replaces the engine's output, the device applies the master
 * volume instead and the meter scales by it.
 */
static volatile int vj_audio_output_peak_ = 0;
static volatile long vj_audio_output_clip_blocks_ = 0;

#ifndef VJ_AUDIO_OUTPUT_STAGE_FRAMES
#define VJ_AUDIO_OUTPUT_STAGE_FRAMES 8192
#endif
static int16_t vj_audio_output_stage_[VJ_AUDIO_OUTPUT_STAGE_FRAMES * 2];

static void vj_perform_meter_output(const uint8_t *buf, int frames, int post_gain_pct)
{
    int channels = vj_jack_get_output_channels();
    int frame_bytes = (int)vj_jack_get_bytes_per_frame();
    int samples;
    int peak = 0;
    int clipped = 0;

    if(!buf || frames <= 0 || channels <= 0 || frame_bytes <= 0)
        return;

    samples = frames * channels;

    if(frame_bytes == channels * 2) {
        for(int i = 0; i < samples; i++) {
            int v = (int)(int16_t)((uint16_t)buf[i * 2] | ((uint16_t)buf[i * 2 + 1] << 8));
            if(v < 0)
                v = -v;
            if(v > peak)
                peak = v;
        }
        clipped = (peak >= 32767);
    }
    else if(frame_bytes == channels) {
        for(int i = 0; i < samples; i++) {
            int v = ((int)buf[i] - 128) * 256;
            if(v < 0)
                v = -v;
            if(v > peak)
                peak = v;
        }
        clipped = (peak >= 32512);
    }
    else {
        return;
    }

    if(post_gain_pct < 100)
        peak = (peak * post_gain_pct) / 100;

    {
        int old = __atomic_load_n(&vj_audio_output_peak_, __ATOMIC_RELAXED);
        while(peak > old &&
              !__atomic_compare_exchange_n(&vj_audio_output_peak_, &old, peak, 1,
                                           __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            ;
    }

    if(clipped)
        __atomic_add_fetch(&vj_audio_output_clip_blocks_, 1, __ATOMIC_RELAXED);
}

/* peak since the previous call, 0..32768, and reset */
int vj_perform_audio_output_peak_take(void)
{
    return __atomic_exchange_n(&vj_audio_output_peak_, 0, __ATOMIC_RELAXED);
}

long vj_perform_audio_output_clip_blocks(void)
{
    return __atomic_load_n(&vj_audio_output_clip_blocks_, __ATOMIC_RELAXED);
}

/*
 * JACK takes a block whole or not at all; a block it refused is offered
 * again, so the dynamics state only advances once a block was written.
 * Blocks longer than the stage are written in part; the caller writes the
 * rest. The record tap takes the block as the engine made it, before the
 * master volume and dynamics.
 */
static int vj_perform_output_write(veejay_t *info, uint8_t *buf, int len)
{
    const int channels = vj_jack_get_output_channels();
    const int frame_bytes = (int)vj_jack_get_bytes_per_frame();
    /* input passthrough replaces what is written here: nothing to process */
    const int stage = (buf != NULL && channels > 0 && channels <= 2 &&
                       frame_bytes == channels * 2 && len >= frame_bytes &&
                       !vj_jack_get_input_passthrough());
    const int master = vj_jack_get_volume();
    const int volume = vj_jack_engine_volume(stage);
    uint8_t *out = buf;
    int written;

    if(!stage)
        vj_audio_dyn_bypass();
    else {
        int frames = len / frame_bytes;
        if(frames > VJ_AUDIO_OUTPUT_STAGE_FRAMES)
            frames = VJ_AUDIO_OUTPUT_STAGE_FRAMES;
        if(vj_audio_dyn_process_s16((const int16_t*)buf,
                                    vj_audio_output_stage_,
                                    frames,
                                    channels,
                                    vj_jack_get_client_samplerate(),
                                    volume))
        {
            out = (uint8_t*)vj_audio_output_stage_;
            len = frames * frame_bytes;
        }
    }

    written = vj_jack_play(out, len);

    if(written > 0) {
        if(out != buf)
            vj_audio_dyn_commit();
        vj_perform_meter_output(out, written, (volume == 100) ? master : 100);
        vj_perform_record_output_audio_tap_write(info, buf, written);
    }

    return written;
}

int vj_perform_play_audio(veejay_t *info, video_playback_setup *settings, uint8_t *source, int len, uint8_t *silence )
{
    int audio_muted = atomic_load_int(&settings->audio_mute);
    int guard_left_before = atomic_load_int(&vj_audio_source_transition_guard_blocks_);
    int silence_take = 0;
    int output_reason = 0;

    if(audio_muted)
        output_reason = 1;
    else {
        silence_take = vj_perform_audio_source_transition_take_silence_bytes(len);
        if(silence_take > 0)
            output_reason = 3;
        else if(guard_left_before > 0)
            output_reason = 4;
        else
            output_reason = 0;
    }

    if(output_reason == 1) {
        return vj_perform_output_write(info, silence, len);
    }

    if(output_reason == 4) {
        return vj_perform_output_write(info, silence, len);
    }

    if(output_reason == 3) {
        int frame_bytes = atomic_load_int(&vj_audio_source_transition_frame_bytes_);
        int total_frames = 0;

        if(frame_bytes <= 0) {
            return vj_perform_output_write(info, silence, len);
        }

        silence_take = (silence_take > len) ? len : silence_take;
        silence_take -= (silence_take % frame_bytes);
        if(silence_take <= 0) {
            return vj_perform_output_write(info, silence, len);
        }

        int written = vj_perform_output_write(info, silence, silence_take);
        if(written <= 0)
            return written;

        total_frames += written;

        int written_bytes = written * frame_bytes;
        if(written_bytes < silence_take)
            return total_frames;

        if(silence_take < len) {
            uint8_t *tail = source ? source + silence_take : source;
            int tail_len = len - silence_take;
            vj_perform_audio_source_transition_apply_fade(tail, tail_len);
            written = vj_perform_output_write(info, tail, tail_len);
            if(written > 0)
                total_frames += written;
        }

        return total_frames;
    }

    vj_perform_audio_source_transition_apply_fade(source, len);
    return vj_perform_output_write(info, source, len);
}
#endif

static ycbcr_frame *vj_perform_cache_get_frame(veejay_t *info, performer_t *p, int id, int mode)
{
    int n_cached;

    if(!p)
        return NULL;

    n_cached = p->source_n_cached_frames;
    if(n_cached > CACHE_SIZE)
        n_cached = CACHE_SIZE;

    for(int c = 0; c < n_cached; c++)
    {
        if(p->source_cached_frames[c].sample_id == id &&
           p->source_cached_frames[c].mode == mode)
        {
            if(info && info->settings && info->settings->feedback && info->uc &&
               info->uc->sample_id == id &&
               info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG)
            {
                return NULL;
            }
            return p->source_cached_frames[c].frame;
        }
    }

    return NULL;
}

static void vj_perform_cache_put_frame(performer_t *p, int id, int mode, ycbcr_frame *frame)
{
    int n_cached;

    if(!p || !frame)
        return;

    if(mode != VJ_PLAYBACK_MODE_SAMPLE && mode != VJ_PLAYBACK_MODE_TAG)
        return;

    n_cached = p->source_n_cached_frames;
    if(n_cached > CACHE_SIZE)
        n_cached = CACHE_SIZE;

    for(int c = 0; c < n_cached; c++)
    {
        if(p->source_cached_frames[c].sample_id == id &&
           p->source_cached_frames[c].mode == mode)
        {
            p->source_cached_frames[c].frame = frame;
            return;
        }
    }

    if(n_cached < CACHE_SIZE)
    {
        p->source_cached_frames[n_cached].sample_id = id;
        p->source_cached_frames[n_cached].mode = mode;
        p->source_cached_frames[n_cached].entry = -1;
        p->source_cached_frames[n_cached].frame = frame;
        p->source_n_cached_frames = n_cached + 1;
    }
}

static inline int vj_perform_cache_use_frame(ycbcr_frame *cached_frame, VJFrame *dst, int *dst_alpha_valid)
{
    const int cached_in_ssm = cached_frame->ssm;

    vj_perform_frame_from_ssm(dst, cached_in_ssm);

    const int len = cached_in_ssm ? dst->len : dst->uv_len;

    veejay_memcpy(dst->data[0], cached_frame->Y, dst->len);
    veejay_memcpy(dst->data[1], cached_frame->Cb, len);
    veejay_memcpy(dst->data[2], cached_frame->Cr, len);

    if(cached_frame->alpha_valid)
        veejay_memcpy(dst->data[3], cached_frame->alpha, dst->stride[3] * dst->height);

    if(dst_alpha_valid)
        *dst_alpha_valid = cached_frame->alpha_valid;

    return dst->ssm;
}

static inline void vj_perform_cache_copy_frame_to_holder(VJFrame *src, int src_alpha_valid, ycbcr_frame *holder)
{
    const int uv_len = src->ssm ? src->len : src->uv_len;

    veejay_memcpy(holder->Y, src->data[0], src->len);
    veejay_memcpy(holder->Cb, src->data[1], uv_len);
    veejay_memcpy(holder->Cr, src->data[2], uv_len);

    if(src_alpha_valid)
        veejay_memcpy(holder->alpha, src->data[3], src->stride[3] * src->height);

    holder->alpha_valid = src_alpha_valid;
    holder->ssm = src->ssm;
}

static inline void vj_perform_source_cache_reset(performer_t *p)
{
    p->stream_source_cache_tick++;
    p->stream_source_cache_id = 0;
    p->stream_source_cache_valid = 0;
    p->sample_source_cache_tick++;
    p->sample_source_cache_id = 0;
    p->sample_source_cache_valid = 0;
    veejay_memset(p->source_cached_frames, 0, sizeof(p->source_cached_frames));
    p->source_n_cached_frames = 0;
}

static inline void vj_perform_sample_source_cache_store(performer_t *p, int sample_id, VJFrame *src, int src_alpha_valid)
{
    if(!p->sample_source_cache)
        return;

    vj_perform_cache_copy_frame_to_holder(src, src_alpha_valid, p->sample_source_cache);
    p->sample_source_cache_id = sample_id;
    p->sample_source_cache_valid = 1;
    vj_perform_cache_put_frame(p, sample_id, VJ_PLAYBACK_MODE_SAMPLE, p->sample_source_cache);
}

static inline int vj_perform_sample_source_cache_use(performer_t *p, int sample_id, VJFrame *dst, int *dst_alpha_valid)
{
    if(p->sample_source_cache_valid &&
       p->sample_source_cache_id == sample_id &&
       p->sample_source_cache != NULL)
    {
        vj_perform_cache_use_frame(p->sample_source_cache, dst, dst_alpha_valid);
        return 1;
    }

    return 0;
}

static int vj_perform_tag_get_frame_cached(veejay_t *info,
                                           performer_t *p,
                                           int sample_id,
                                           VJFrame *dst,
                                           uint8_t *abuffer,
                                           ycbcr_frame *holder,
                                           int *dst_alpha_valid)
{
    ycbcr_frame *cached_frame = NULL;
    vj_tag *tag = vj_tag_get(sample_id);

    if(!tag)
        return -1;

    if(holder != NULL)
    {
        cached_frame = vj_perform_cache_get_frame(info, p, sample_id, VJ_PLAYBACK_MODE_TAG);
        if(cached_frame != NULL)
        {
            vj_perform_cache_use_frame(cached_frame, dst, dst_alpha_valid);
            return 1;
        }

        if(p->stream_source_cache_valid &&
           p->stream_source_cache_id == sample_id &&
           p->stream_source_cache != NULL)
        {
            vj_perform_cache_use_frame(p->stream_source_cache, dst, dst_alpha_valid);
            return 1;
        }
    }

    if(tag->source_type == VJ_TAG_TYPE_CLONE &&
       tag->video_channel > 0 &&
       tag->video_channel != sample_id)
    {
        int res = vj_perform_tag_get_frame_cached(info,
                                                  p,
                                                  tag->video_channel,
                                                  dst,
                                                  abuffer,
                                                  holder,
                                                  dst_alpha_valid);
        if(res <= 0)
            return res;

        if(holder != NULL)
            vj_perform_cache_put_frame(p, sample_id, VJ_PLAYBACK_MODE_TAG, holder);

        if(holder == p->stream_source_cache)
        {
            p->stream_source_cache_id = sample_id;
            p->stream_source_cache_valid = 1;
        }

        return res;
    }

    if(!vj_tag_get_active(sample_id))
        vj_tag_set_active(sample_id, 1);

    int res = vj_tag_get_frame(sample_id, dst, abuffer);
    if(res <= 0)
        return res;

    if(holder != NULL)
    {
        if(dst->data[0] != holder->Y || dst->data[1] != holder->Cb || dst->data[2] != holder->Cr)
            vj_perform_cache_copy_frame_to_holder(dst, dst_alpha_valid ? *dst_alpha_valid : 0, holder);
        else {
            holder->ssm = dst->ssm;
            if(dst_alpha_valid)
                holder->alpha_valid = *dst_alpha_valid;
        }

        vj_perform_cache_put_frame(p, sample_id, VJ_PLAYBACK_MODE_TAG, holder);
    }

    if(holder == p->stream_source_cache)
    {
        p->stream_source_cache_id = sample_id;
        p->stream_source_cache_valid = 1;
    }

    return res;
}


static inline int vj_perform_tag_source_renderable_for_secondary(int type)
{
    switch(type) {
        case VJ_TAG_TYPE_YUV4MPEG:
        case VJ_TAG_TYPE_V4L:
        case VJ_TAG_TYPE_AVFORMAT:
        case VJ_TAG_TYPE_NET:
        case VJ_TAG_TYPE_MCAST:
        case VJ_TAG_TYPE_PICTURE:
        case VJ_TAG_TYPE_COLOR:
        case VJ_TAG_TYPE_GENERATOR:
        case VJ_TAG_TYPE_CALI:
        case VJ_TAG_TYPE_DV1394:
        case VJ_TAG_TYPE_CLONE:
            return 1;
        default:
            return 0;
    }
}

static void vj_perform_initiate_edge_change_ex(
    veejay_t *info,
    int edge_type,
    int prev_dir,
    int cur_dir
)
{
    if (edge_type == AUDIO_EDGE_NONE)
        return;

    if (info->audio == NO_AUDIO || info->performer == NULL)
        return;

    performer_global_t *g = (performer_global_t*)info->performer;
    if (g->A == NULL || g->B == NULL ||
        g->A->audio_edge == NULL || g->B->audio_edge == NULL)
        return;

    const int real_direction_change =
        (prev_dir != 0 && cur_dir != 0 && prev_dir != cur_dir);

    if (edge_type == AUDIO_EDGE_DIRECTION && !real_direction_change)
        edge_type = AUDIO_EDGE_JUMP;

    atomic_store_int(&g->A->audio_edge->pending_edge, edge_type);
    atomic_store_int(&g->B->audio_edge->pending_edge, edge_type);
}

void vj_perform_initiate_edge_change(
    veejay_t *info,
    int edge_type,
    int prev_dir,
    int cur_dir
)
{
    vj_perform_initiate_edge_change_ex(info, edge_type, prev_dir, cur_dir);
}

static inline int vj_audio_clampi(int v, int lo, int hi)
{
    return vj_perform_clampi(v, lo, hi);
}

#ifdef HAVE_JACK
typedef struct
{
    sample_eff_chain **chain[2];
    int chain_count;
} vj_perform_ab_render_ctx_t;

static int vj_perform_ab_ctx_add_chain(vj_perform_ab_render_ctx_t *ctx, sample_eff_chain **chain)
{
    if(!ctx || !chain || ctx->chain_count >= 2)
        return 0;

    for(int i = 0; i < ctx->chain_count; i++)
    {
        if(ctx->chain[i] == chain)
            return 0;
    }

    ctx->chain[ctx->chain_count++] = chain;
    return 1;
}

static sample_eff_chain *vj_perform_ab_ctx_entry(void *vctx, int chain_pos)
{
    vj_perform_ab_render_ctx_t *ctx = (vj_perform_ab_render_ctx_t *)vctx;
    int lane;
    int entry;

    if(!ctx || chain_pos < 0)
        return NULL;

    lane = chain_pos / SAMPLE_MAX_EFFECTS;
    entry = chain_pos % SAMPLE_MAX_EFFECTS;

    if(lane < 0 || lane >= ctx->chain_count || entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
        return NULL;

    if(!ctx->chain[lane])
        return NULL;

    return ctx->chain[lane][entry];
}

static int vj_perform_ab_chain_get_fx_id(void *ctx, int chain_pos)
{
    sample_eff_chain *entry = vj_perform_ab_ctx_entry(ctx, chain_pos);

    if(!entry)
        return 0;


    if(entry->e_flag == 0)
        return 0;


    return entry->effect_id;
}

static int vj_perform_ab_chain_get_arg(void *ctx, int chain_pos, int param_nr)
{
    sample_eff_chain *entry = vj_perform_ab_ctx_entry(ctx, chain_pos);

    if(!entry)
        return 0;

    if(param_nr < 0 || param_nr >= SAMPLE_MAX_PARAMETERS)
        return 0;

    return entry->arg[param_nr];
}

static int vj_perform_ab_chain_set_arg(void *ctx, int chain_pos, int param_nr, int value)
{
    sample_eff_chain *entry = vj_perform_ab_ctx_entry(ctx, chain_pos);

    if(!entry)
        return 0;

    if(param_nr < 0 || param_nr >= SAMPLE_MAX_PARAMETERS)
        return 0;

    entry->arg[param_nr] = value;
    return 1;
}

static sample_eff_chain *vj_perform_ab_chain_get_entry(void *ctx, int chain_pos)
{
    return vj_perform_ab_ctx_entry(ctx, chain_pos);
}

static int vj_perform_ab_ctx_active_fx_count(vj_perform_ab_render_ctx_t *ctx)
{
    int active = 0;

    if(!ctx)
        return 0;

    for(int lane = 0; lane < ctx->chain_count; lane++)
    {
        sample_eff_chain **chain = ctx->chain[lane];

        if(!chain)
            continue;

        for(int entry_nr = 0; entry_nr < SAMPLE_MAX_EFFECTS; entry_nr++)
        {
            sample_eff_chain *entry = chain[entry_nr];

            if(!entry)
                continue;

            if(entry->e_flag == 0 || entry->effect_id <= 0)
                continue;

            active++;
        }
    }

    return active;
}

static void vj_perform_ab_ctx_debug_dump(
    veejay_t *veejay_instance_,
    const char *tag,
    int sample_id,
    int playmode,
    int renderer_id,
    vj_perform_ab_render_ctx_t *ctx,
    int local_enabled,
    int global_enabled,
    int active_fx,
    int changed
)
{
    (void)veejay_instance_;
    (void)tag;
    (void)sample_id;
    (void)playmode;
    (void)renderer_id;
    (void)ctx;
    (void)local_enabled;
    (void)global_enabled;
    (void)active_fx;
    (void)changed;
}
static int vj_perform_audio_beat_playmode_has_fx_chain(int playmode)
{
    return playmode == VJ_PLAYBACK_MODE_SAMPLE ||
           playmode == VJ_PLAYBACK_MODE_TAG;
}
static int vj_perform_audio_beat_global_chain_is_rendered(
    veejay_t *info,
    int sample_id,
    int playmode
)
{
    (void)sample_id;

    if(!vj_perform_audio_beat_playmode_has_fx_chain(playmode))
        return 0;


    if(!info->global_chain || !info->global_chain->enabled)
        return 0;

    return 1;
}

static int vj_perform_ab_ctx_beat_fx_count(vj_perform_ab_render_ctx_t *ctx)
{
    int active = 0;

    if(!ctx)
        return 0;

    for(int lane = 0; lane < ctx->chain_count; lane++)
    {
        sample_eff_chain **chain = ctx->chain[lane];

        if(!chain)
            continue;

        for(int entry_nr = 0; entry_nr < SAMPLE_MAX_EFFECTS; entry_nr++)
        {
            sample_eff_chain *entry = chain[entry_nr];

            if(!entry)
                continue;

            if(entry->e_flag == 0 || entry->effect_id <= 0)
                continue;

            if(entry->beat_flag == 0)
                continue;

            active++;
        }
    }

    return active;
}

static int vj_perform_audio_beat_apply_render_chains(
    veejay_t *info,
    int sample_id,
    int playmode,
    int renderer_id,
    sample_eff_chain **local_chain,
    int local_enabled
)
{
    video_playback_setup *settings;
    vj_perform_ab_render_ctx_t ctx;
    sample_eff_chain **global_chain = NULL;
    int global_enabled = 0;
    int active_fx = 0;
    int beat_fx = 0;
    int changed = 0;



    settings = info->settings;

    if(!vj_audio_beat_auto_requires_render_pass(&settings->audio_beat))
        return 0;

    if(!vj_perform_audio_beat_playmode_has_fx_chain(playmode))
        return 0;

    veejay_memset(&ctx, 0, sizeof(ctx));

    if(vj_perform_audio_beat_global_chain_is_rendered(info, sample_id, playmode))
    {
        global_chain = info->global_chain->fx_chain;
        global_enabled = info->global_chain->enabled;
    }

    if(global_enabled == 2)
        vj_perform_ab_ctx_add_chain(&ctx, global_chain);

    if(local_enabled && local_chain)
        vj_perform_ab_ctx_add_chain(&ctx, local_chain);

    if(global_enabled == 1)
        vj_perform_ab_ctx_add_chain(&ctx, global_chain);

    if(ctx.chain_count <= 0)
    {
        vj_perform_ab_ctx_debug_dump(info, "skip-no-chain",
                                     sample_id,
                                     playmode,
                                     renderer_id,
                                     &ctx,
                                     (local_enabled && local_chain) ? 1 : 0,
                                     global_enabled,
                                     -1,
                                     0);
        return 0;
    }

    active_fx = vj_perform_ab_ctx_active_fx_count(&ctx);

    if(active_fx <= 0)
    {
        vj_perform_ab_ctx_debug_dump(info, "no-active-fx-release-check",
                                     sample_id,
                                     playmode,
                                     renderer_id,
                                     &ctx,
                                     (local_enabled && local_chain) ? 1 : 0,
                                     global_enabled,
                                     active_fx,
                                     0);
    }

    beat_fx = vj_perform_ab_ctx_beat_fx_count(&ctx);

    if(beat_fx <= 0)
    {
        vj_perform_ab_ctx_debug_dump(info, "no-beat-fx-release-check",
                                     sample_id,
                                     playmode,
                                     renderer_id,
                                     &ctx,
                                     (local_enabled && local_chain) ? 1 : 0,
                                     global_enabled,
                                     active_fx,
                                     0);
    }

#ifdef _OPENMP
#pragma omp critical(vj_perform_audio_beat_auto_apply)
#endif
    {
        changed = vj_audio_beat_auto_apply_chain_ex(
            &settings->audio_beat,
            &ctx,
            ctx.chain_count * SAMPLE_MAX_EFFECTS,
            vj_perform_ab_chain_get_fx_id,
            vj_perform_ab_chain_get_arg,
            vj_perform_ab_chain_set_arg,
            vj_perform_ab_chain_get_entry
        );
    }

    vj_perform_ab_ctx_debug_dump(info, "state",
                                 sample_id,
                                 playmode,
                                 renderer_id,
                                 &ctx,
                                 (local_enabled && local_chain) ? 1 : 0,
                                 global_enabled,
                                 active_fx,
                                 changed);

    return changed;
}

#endif

static void vj_perform_clear_audio_edges(
    veejay_t *info,
    audio_edge_t *edge,
    int cur_dir
) {
    if (info->performer == NULL) {
        vj_audio_clear_edge(edge, cur_dir);
        return;
    }

    performer_global_t *g = (performer_global_t*)info->performer;
    audio_edge_t *edge_a = (g != NULL && g->A != NULL) ? g->A->audio_edge : NULL;
    audio_edge_t *edge_b = (g != NULL && g->B != NULL) ? g->B->audio_edge : NULL;

    if (edge_a != NULL)
        vj_audio_clear_edge(edge_a, cur_dir);
    if (edge_b != NULL && edge_b != edge_a)
        vj_audio_clear_edge(edge_b, cur_dir);
    if (edge == NULL && edge_a == NULL && edge_b == NULL)
        vj_audio_clear_edge(edge, cur_dir);
}

static inline int vj_seq_type_to_playback_mode(int type)
{
    return (type == 0 || type == VJ_PLAYBACK_MODE_SAMPLE)
        ? VJ_PLAYBACK_MODE_SAMPLE
        : VJ_PLAYBACK_MODE_TAG;
}

static inline int vj_perform_sequence_bank_valid(int bank)
{
    return bank >= 0 && bank < VJ_SEQUENCE_BANKS;
}

static inline int vj_perform_sequence_all_bank_mask(void)
{
    return (1 << VJ_SEQUENCE_BANKS) - 1;
}

static int vj_perform_sequence_selected_mask(sequencer_t *seq)
{
    int mask;
    int active_bank;

    if(!seq)
        return 0;

    active_bank = seq->active_bank;
    if(!vj_perform_sequence_bank_valid(active_bank))
        active_bank = 0;

    mask = seq->selected_bank_mask & vj_perform_sequence_all_bank_mask();
    if(mask == 0)
        mask = (1 << active_bank);

    mask |= (1 << active_bank);
    seq->selected_bank_mask = mask;

    return mask;
}

static int vj_perform_sequence_count_slots(const seq_sample_t *samples)
{
    int count = 0;

    for(int i = 0; i < MAX_SEQUENCES; i++)
        if(samples[i].sample_id > 0)
            count++;

    return count;
}

static void vj_perform_sequence_store_active_bank(veejay_t *info)
{
    sequencer_t *seq = info ? info->seq : NULL;
    int bank;

    if(!seq)
        return;

    bank = seq->active_bank;
    if(!vj_perform_sequence_bank_valid(bank))
        bank = 0;

    veejay_memcpy(seq->banks[bank].samples,
                  seq->samples,
                  sizeof(seq_sample_t) * MAX_SEQUENCES);
    seq->banks[bank].size = vj_perform_sequence_count_slots(seq->samples);
    seq->banks[bank].current = seq->current;
    seq->size = seq->banks[bank].size;
}

static void vj_perform_sequence_load_bank(veejay_t *info, int bank)
{
    sequencer_t *seq = info ? info->seq : NULL;

    if(!seq)
        return;

    if(!vj_perform_sequence_bank_valid(bank))
        bank = 0;

    if(seq->active_bank == bank) {
        veejay_memcpy(seq->samples,
                      seq->banks[bank].samples,
                      sizeof(seq_sample_t) * MAX_SEQUENCES);
        seq->size = vj_perform_sequence_count_slots(seq->samples);
        if(seq->current < 0 || seq->current >= MAX_SEQUENCES)
            seq->current = 0;
        return;
    }

    vj_perform_sequence_store_active_bank(info);

    seq->active_bank = bank;
    veejay_memcpy(seq->samples,
                  seq->banks[bank].samples,
                  sizeof(seq_sample_t) * MAX_SEQUENCES);
    seq->size = vj_perform_sequence_count_slots(seq->samples);
    seq->current = seq->banks[bank].current;

    if(seq->current < 0 || seq->current >= MAX_SEQUENCES)
        seq->current = 0;

    vj_perform_sequence_selected_mask(seq);
}

static int vj_perform_find_sequence_id(veejay_t *info,
                                       int *type,
                                       int start_bank,
                                       int start_slot,
                                       int *new_bank,
                                       int *new_slot)
{
    sequencer_t *seq = info ? info->seq : NULL;
    int mask;
    int start_linear;
    int total;

    if(!seq)
        return 0;

    mask = vj_perform_sequence_selected_mask(seq);
    if(mask == 0)
        return 0;

    if(!vj_perform_sequence_bank_valid(start_bank) || !(mask & (1 << start_bank))) {
        start_bank = seq->active_bank;
        if(!vj_perform_sequence_bank_valid(start_bank) || !(mask & (1 << start_bank))) {
            for(int b = 0; b < VJ_SEQUENCE_BANKS; b++) {
                if(mask & (1 << b)) {
                    start_bank = b;
                    break;
                }
            }
        }
    }

    if(start_slot < 0)
        start_slot = 0;

    start_linear = (start_bank * MAX_SEQUENCES) + start_slot;
    total = VJ_SEQUENCE_BANKS * MAX_SEQUENCES;

    for(int offset = 0; offset < total; offset++) {
        int linear = start_linear + offset;
        int bank = (linear / MAX_SEQUENCES) % VJ_SEQUENCE_BANKS;
        int slot = linear % MAX_SEQUENCES;
        sequence_bank_t *b;
        seq_sample_t *entry;

        if(!(mask & (1 << bank)))
            continue;

        b = &seq->banks[bank];
        entry = &b->samples[slot];

        if(entry->sample_id <= 0)
            continue;

        if(type)
            *type = entry->type;
        if(new_bank)
            *new_bank = bank;
        if(new_slot)
            *new_slot = slot;

        return entry->sample_id;
    }

    return 0;
}

static int vj_perform_find_sequence_id_in_bank(sequencer_t *seq,
                                                int bank,
                                                int start_slot,
                                                int *type,
                                                int *slot_out)
{
    if(!seq || !vj_perform_sequence_bank_valid(bank))
        return 0;

    if(start_slot < 0)
        start_slot = 0;

    for(int slot = start_slot; slot < MAX_SEQUENCES; slot++) {
        seq_sample_t *entry = &seq->banks[bank].samples[slot];

        if(entry->sample_id <= 0)
            continue;

        if(type)
            *type = entry->type;
        if(slot_out)
            *slot_out = slot;
        return entry->sample_id;
    }

    return 0;
}

static inline void vj_perform_sequence_set_current(veejay_t *info, int bank, int slot)
{
    if(!info->seq)
        return;

    int consume_queue =
        vj_perform_sequence_bank_valid(bank) &&
        bank == info->seq->queued_bank &&
        bank != info->seq->active_bank;

    if(vj_perform_sequence_bank_valid(bank) && bank != info->seq->active_bank)
        vj_perform_sequence_load_bank(info, bank);

    info->seq->current = slot;

    if(info->seq->active_bank >= 0 && info->seq->active_bank < VJ_SEQUENCE_BANKS)
        info->seq->banks[info->seq->active_bank].current = slot;

    if(consume_queue)
        info->seq->queued_bank = -1;
}

static int vj_perform_sequence_transition_still_valid(veejay_t *info)
{
    if (!info->seq || !info->seq->active)
        return 1;

    video_playback_setup *settings = info->settings;
    const int bank = settings->transition.seq_bank;
    const int slot = settings->transition.seq_index;

    if (!vj_perform_sequence_bank_valid(bank) || slot < 0 || slot >= MAX_SEQUENCES)
        return 0;

    const int armed_id = settings->transition.next_id;
    const int armed_mode = vj_seq_type_to_playback_mode(settings->transition.next_type);
    const sequence_bank_t *b = &info->seq->banks[bank];
    const int slot_id = b->samples[slot].sample_id;
    const int slot_mode = vj_seq_type_to_playback_mode(b->samples[slot].type);

    return armed_id > 0 && slot_id == armed_id && slot_mode == armed_mode;
}

int vj_perform_get_next_sequence_id(veejay_t *info, int *type, int current, int *new_current)
{
    int bank = 0;
    int slot = 0;
    int id;

    if(!info->seq)
        return 0;

    bank = info->seq->active_bank;
    id = vj_perform_find_sequence_id(info, type, bank, current, &bank, &slot);

    if(id <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "No valid sequence to play. Sequence Play disabled");
        info->seq->active = 0;
        return 0;
    }

    vj_perform_sequence_load_bank(info, bank);

    if(new_current)
        *new_current = slot;

    return id;
}

int vj_perform_setup_manual_transition(veejay_t *info,
                                       int next_sample_id,
                                       int next_type,
                                       int sample_id,
                                       int current_type)
{


    video_playback_setup *settings = info->settings;
    atomic_store_int(&settings->manual_transition, 1);
    atomic_store_int(&settings->manual_transition_target_owned, 0);
    atomic_store_long_long(&settings->manual_transition_elapsed, 0);
    atomic_store_long_long(&settings->manual_transition_duration, 0);

    if(next_sample_id <= 0)
        return 0;

    vj_perform_setup_transition(info,
                                next_sample_id,
                                next_type,
                                sample_id,
                                current_type,
                                -1,
                                -1);
    return atomic_load_int(&settings->transition.active) != 0;
}

int vj_perform_manual_transition_audio_begin(veejay_t *info, int source_id)
{


    video_playback_setup *settings = info->settings;
    atomic_store_int(&settings->manual_transition, 1);
    atomic_store_int(&settings->manual_transition_target_owned, 1);
    atomic_store_long_long(&settings->manual_transition_elapsed, 0);

    const long long start = atomic_load_long_long(&settings->transition.start);
    const long long end = atomic_load_long_long(&settings->transition.end);
    const long long span = end >= start ? end - start : start - end;
    atomic_store_long_long(&settings->manual_transition_duration, span > 0 ? span : 1);

    (void)source_id;
    return 1;
}

void vj_perform_manual_transition_audio_end(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    atomic_store_int(&settings->manual_transition_target_owned, 0);
    atomic_store_long_long(&settings->manual_transition_elapsed, 0);
    atomic_store_long_long(&settings->manual_transition_duration, 0);
}

long vj_perform_take_manual_transition_audio_frame(veejay_t *info, int source_id)
{
    (void)source_id;

    video_playback_setup *settings = info->settings;
    long long elapsed = atomic_load_long_long(&settings->manual_transition_elapsed);
    const long long duration = atomic_load_long_long(&settings->manual_transition_duration);

    if(duration <= 0)
        return -1;

    elapsed = elapsed + 1;
    atomic_store_long_long(&settings->manual_transition_elapsed, elapsed);

    if(elapsed >= duration)
        return -1;

    return elapsed;
}

void vj_perform_setup_transition(veejay_t *info,
                                 int next_sample_id,
                                 int next_type,
                                 int sample_id,
                                 int current_type,
                                 int next_seq_bank,
                                 int next_seq_idx)
{
    video_playback_setup *settings = info->settings;

    current_type = vj_seq_type_to_playback_mode(current_type);
    next_type    = vj_seq_type_to_playback_mode(next_type);

    if(!vj_perform_sequence_bank_valid(next_seq_bank))
        next_seq_bank = info->seq ? info->seq->active_bank : 0;

    if (next_sample_id <= 0) {
        vj_perform_reset_transition(info);
        return;
    }

    int transition_active = (current_type == VJ_PLAYBACK_MODE_SAMPLE) ? sample_get_transition_active(sample_id) : vj_tag_get_transition_active(sample_id);

    if (!transition_active) {
        vj_perform_reset_transition(info);
        return;
    }

    int transition_length = (current_type == VJ_PLAYBACK_MODE_SAMPLE) ? sample_get_transition_length(sample_id) : vj_tag_get_transition_length(sample_id);

    if (transition_length <= 0) {
        vj_perform_reset_transition(info);
        return;
    }

    int transition_shape = (current_type == VJ_PLAYBACK_MODE_SAMPLE) ? sample_get_transition_shape(sample_id) : vj_tag_get_transition_shape(sample_id);

    if (transition_shape == -1) {
        const int shape_count = shapewipe_get_shape_count(settings->transition.ptr);
        const long long frame_num =
            atomic_load_long_long(&settings->current_frame_num);
        const unsigned long long seed =
            ((unsigned long long)(unsigned int)sample_id << 32) ^
            (unsigned long long)(unsigned int)next_sample_id ^
            ((unsigned long long)(unsigned int)next_seq_bank << 16) ^
            (unsigned long long)(unsigned int)next_seq_idx;

        transition_shape = shape_count > 0 ?
            (int)vj_frame_rand(frame_num, 0, shape_count - 1, seed) : 0;
    }

    int speed =
        (current_type == VJ_PLAYBACK_MODE_SAMPLE) ? sample_get_speed(sample_id) : 1;

    int start =
        (current_type == VJ_PLAYBACK_MODE_SAMPLE) ? sample_get_startFrame(sample_id) : 0;

    int end = (current_type == VJ_PLAYBACK_MODE_SAMPLE) ? sample_get_endFrame(sample_id) : 0;
    if(current_type != VJ_PLAYBACK_MODE_SAMPLE) {
        if(vj_tag_buffer_active(sample_id)) {
            end = vj_tag_get_buffer_duration(sample_id);
            if(end < 1)
                end = 1;
        } else {
            end = vj_tag_get_n_frames(sample_id);
        }
    }

    if (end <= start) {
        vj_perform_reset_transition(info);
        return;
    }

    const int span = end - start;

    if (transition_length >= span) {
        if (info->seq && info->seq->active) {
            vj_perform_reset_transition(info);
            return;
        }
        transition_length = span - 1;
    }

    if (transition_length <= 0) {
        vj_perform_reset_transition(info);
        return;
    }

    if (info->seq && info->seq->active) {
        int max_seq_transition = span / 2;

        if (max_seq_transition < 1) {
            vj_perform_reset_transition(info);
            return;
        }

        if (transition_length > max_seq_transition)
            transition_length = max_seq_transition;
    }

    long long start_tx;
    long long end_tx;

    if (speed < 0) {
        start_tx = start + transition_length;
        end_tx   = start;
    }
    else {
        start_tx = end - transition_length;
        end_tx   = end;
    }

    settings->transition.shape     = transition_shape;
    settings->transition.next_type = next_type;
    settings->transition.next_id   = next_sample_id;
    settings->transition.ready     = 0;
    settings->transition.seq_bank  = next_seq_bank;
    settings->transition.seq_index = next_seq_idx;

    atomic_store_long_long(&settings->transition.start, start_tx);
    atomic_store_long_long(&settings->transition.end, end_tx);
    atomic_store_int(&settings->transition.active, transition_active);
}

int vj_perform_next_sequence( veejay_t *info, int *type, int *next_bank, int *next_slot )
{
    int current_bank = 0;
    int current_slot = 0;
    int current_type = -1;
    int sample_id;
    int next_current_bank = 0;
    int next_current_slot = 0;
    int next_sample_id = 0;

    if(!info->seq)
        return 0;

    current_bank = info->seq->active_bank;
    current_slot = info->seq->current;

    sample_id = vj_perform_find_sequence_id(info,
                                            &current_type,
                                            current_bank,
                                            current_slot,
                                            &current_bank,
                                            &current_slot);
    if(sample_id <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "No valid sequence to play. Sequence Play disabled");
        info->seq->active = 0;
        return 0;
    }

    int queued_bank = info->seq->queued_bank;
    if(vj_perform_sequence_bank_valid(queued_bank) && queued_bank != current_bank) {
        int later_slot = -1;
        int later_id = vj_perform_find_sequence_id_in_bank(info->seq,
                                                           current_bank,
                                                           current_slot + 1,
                                                           NULL,
                                                           &later_slot);

        if(later_id <= 0) {
            next_sample_id = vj_perform_find_sequence_id_in_bank(info->seq,
                                                                  queued_bank,
                                                                  0,
                                                                  type,
                                                                  &next_current_slot);
            if(next_sample_id > 0)
                next_current_bank = queued_bank;
        }
    }

    if(next_sample_id <= 0) {
        next_sample_id = vj_perform_find_sequence_id(info,
                                                     type,
                                                     current_bank,
                                                     current_slot + 1,
                                                     &next_current_bank,
                                                     &next_current_slot);
    }

    if(next_sample_id <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "No valid next sequence to play. Sequence Play disabled");
        info->seq->active = 0;
        return 0;
    }

    if(next_bank)
        *next_bank = next_current_bank;
    if(next_slot)
        *next_slot = next_current_slot;

    if( info->bezerk && current_type == 0 ) {
        sample_set_resume_override( sample_id, -1 );
    }

    return next_sample_id;
}

int vj_perform_try_sequence(veejay_t *info)
{
    if (!info->seq->active)
        return 0;

    video_playback_setup *settings = info->settings;

    if (!atomic_load_int(&settings->sequence_boundary))
        return 0;

    atomic_store_int(&settings->sequence_boundary, 0);

    int id = info->uc->sample_id;
    int loops = -1;

    if (info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        loops = sample_get_loops(id);
    else if (info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG)
        loops = vj_tag_get_loops(id);
    else
        return 0;

    if (loops != 0) {
#ifdef HAVE_DEBUG_SEQUENCER
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[SEQ] boundary held mode=%s id=%d loops=%d bank=%d slot=%d transport=%lld",
                   vj_playback_mode_label(info->uc->playback_mode),
                   id,
                   loops,
                   info->seq->active_bank,
                   info->seq->current,
                   atomic_load_long_long(&settings->current_frame_num));
#endif
        return 0;
    }

    int type = 0;
    int next_bank_id = info->seq->active_bank;
    int next_slot_id = 0;
    int next_id = vj_perform_next_sequence(info, &type, &next_bank_id, &next_slot_id);

    if (next_id <= 0) {
#ifdef HAVE_DEBUG_SEQUENCER
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[SEQ] boundary reached but no next slot from bank=%d slot=%d id=%d",
                   info->seq->active_bank,
                   info->seq->current,
                   id);
#endif
        return 0;
    }

    int playback_mode = vj_seq_type_to_playback_mode(type);

    const int global_transition_on =
        atomic_load_int(&settings->transition.global_state);

    int armed_transition_active =
        atomic_load_int(&settings->transition.active);

    if (armed_transition_active && !vj_perform_sequence_transition_still_valid(info)) {
#ifdef HAVE_DEBUG_SEQUENCER
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[SEQ] stale armed transition dropped bank=%d slot=%d next=%d",
                   settings->transition.seq_bank,
                   settings->transition.seq_index,
                   settings->transition.next_id);
#endif
        vj_perform_reset_transition(info);
        armed_transition_active = 0;
    }

#ifdef HAVE_DEBUG_SEQUENCER
    veejay_msg(VEEJAY_MSG_DEBUG,
               "[SEQ] advance bank=%d slot=%d -> bank=%d slot=%d %s:%d -> %s:%d transition_global=%d transition_active=%d transport=%lld",
               info->seq->active_bank,
               info->seq->current,
               next_bank_id,
               next_slot_id,
               vj_playback_mode_label(info->uc->playback_mode),
               id,
               vj_playback_mode_label(playback_mode),
               next_id,
               global_transition_on,
               armed_transition_active,
               atomic_load_long_long(&settings->current_frame_num));
#endif

    if (!global_transition_on || !armed_transition_active) {
        vj_perform_sequence_set_current(info, next_bank_id, next_slot_id);
        veejay_change_playback_mode(info, playback_mode, next_id);
    }

    return 0;
}


static int vj_perform_record_buffer_init(veejay_t *info)
{
    performer_global_t *g = (performer_global_t*) info->performer;

    g->offline_frame = (VJFrame*) vj_calloc(sizeof(VJFrame));
    if(!g->offline_frame) return 0;

    veejay_memcpy( g->offline_frame, info->effect_frame1, sizeof(VJFrame) );

    uint8_t *region = (uint8_t*) vj_malloc(sizeof(uint8_t) * g->offline_frame->len * 3);
    if(!region) return 0;

    g->offline_frame->data[0] = region;
    g->offline_frame->data[1] = region + ( g->offline_frame->len );
    g->offline_frame->data[2] = region + ( g->offline_frame->len + g->offline_frame->uv_len );

    veejay_memset( g->offline_frame->data[0] , pixel_Y_lo_, g->offline_frame->len );
    veejay_memset( g->offline_frame->data[1], 128, g->offline_frame->uv_len );
    veejay_memset( g->offline_frame->data[2], 128, g->offline_frame->uv_len );

    g->offline_frame->data[3] = NULL;

    return 1;
}

static void vj_perform_record_buffer_free(performer_global_t *g)
{
    if(g->offline_frame) {
        if(g->offline_frame->data[0]) {
            free(g->offline_frame->data[0]);
            g->offline_frame->data[0] = NULL;
        }
        free(g->offline_frame);
        g->offline_frame = NULL;
    }

}

int vj_init_audio_fader_luts(veejay_t *info) {
    performer_global_t *global = (performer_global_t*) info->performer;
    editlist *el = vj_perform_audio_editlist(info);

    if(!global)
        return 0;

    if(!vj_perform_audio_media_valid(el)) {
        if(el && !el->has_audio)
            veejay_msg(VEEJAY_MSG_INFO, "[AUDIO] No embedded audio stream; audio mixer runs silent");
        else
            veejay_msg(VEEJAY_MSG_WARNING, "[AUDIO] Invalid embedded audio parameters; audio mixer disabled");
        return 1;
    }

    const int audio_rate = el->audio_rate;
    const double video_fps = el->video_fps;
    const int frame_bytes = el->audio_bps;
    const int max_samples_per_frame = (int)ceil((double)audio_rate / video_fps);

    if(max_samples_per_frame < 2 || frame_bytes <= 0) {
        veejay_msg(VEEJAY_MSG_WARNING, "[AUDIO] Invalid mixer geometry; audio mixer disabled");
        return 1;
    }

    size_t buffer_size = (size_t)max_samples_per_frame * (size_t)frame_bytes;

    global->fade_lut = (float*) vj_calloc(sizeof(float) * buffer_size);
    if(!global->fade_lut)
        return 0;

    global->gain_lut[0] = (float*) vj_calloc(sizeof(float) * buffer_size);
    if(!global->gain_lut[0])
        return 0;

    global->gain_lut[1] = (float*) vj_calloc(sizeof(float) * buffer_size);
    if(!global->gain_lut[1])
        return 0;

    for (int i = 0; i < max_samples_per_frame; i++) {
        float t = (float)i / (float)(max_samples_per_frame - 1);

        global->gain_lut[0][i] = cosf(t * (M_PI / 2.0f));
        global->gain_lut[1][i] = sinf(t * (M_PI / 2.0f));
        global->fade_lut[i] = t;
    }

    global->gain_lut[0][max_samples_per_frame - 1] = 0.0f;
    global->gain_lut[0][max_samples_per_frame - 2] = 0.0f;

    global->gain_lut[1][max_samples_per_frame - 1] = 1.0f;
    global->gain_lut[1][max_samples_per_frame - 2] = 1.0f;

    global->gain_lut_len = max_samples_per_frame;

    int mid = max_samples_per_frame / 2;
    int last = max_samples_per_frame - 1;

    veejay_msg(VEEJAY_MSG_DEBUG, "[AudioMix] Init Fader LUT | rate=%d Hz fps=%.3f samples/frame=%d bytes=%zu", audio_rate, video_fps, max_samples_per_frame, buffer_size);
    veejay_msg(VEEJAY_MSG_DEBUG, "[AudioMix] Fade curve: equal-power (cos/sin)");
    veejay_msg(VEEJAY_MSG_DEBUG, "[AudioMix] LUT[0]   : out=%.3f in=%.3f (start)", global->gain_lut[0][0], global->gain_lut[1][0]);
    veejay_msg(VEEJAY_MSG_DEBUG, "[AudioMix] LUT[%d]  : out=%.3f in=%.3f (mid)", mid, global->gain_lut[0][mid], global->gain_lut[1][mid]);
    veejay_msg(VEEJAY_MSG_DEBUG, "[AudioMix] LUT[%d]  : out=%.3f in=%.3f (end)", last, global->gain_lut[0][last], global->gain_lut[1][last]);

    float energy_mid = global->gain_lut[0][mid] * global->gain_lut[0][mid] +
                    global->gain_lut[1][mid] * global->gain_lut[1][mid];

    veejay_msg(VEEJAY_MSG_DEBUG, "[AudioMix] Mid energy check: %.3f (should be ~1.000 for equal-power)", energy_mid);
    return 1;
}


int vj_perform_allocate(veejay_t *info)
{
    performer_global_t *global = (performer_global_t*) vj_calloc( sizeof(performer_global_t ));

    if(!global) {
        return 1;
    }

    info->performer = global;

    if(info->audio != NO_AUDIO) {
        if( vj_init_audio_fader_luts(info) == 0 ) {
            veejay_msg(VEEJAY_MSG_ERROR, "Failed to initialize audio mixer");
            return 1;
        }
    }

    global->preview_buffer = (ycbcr_frame*) vj_calloc(sizeof(ycbcr_frame));
    if(!global->preview_buffer) {
        return 1;
    }
    global->preview_max_w = info->video_output_width * 2;
    global->preview_max_h = info->video_output_height * 2;
    global->preview_buffer->Y = (uint8_t*) vj_calloc( global->preview_max_w * global->preview_max_h * 2 );
    if(!global->preview_buffer->Y) {
        return 1;
    }

    const int w = info->video_output_width;
    const int h = info->video_output_height;
    const size_t preview_plane_len = (size_t)w * (size_t)h;
    global->pre_projection_preview_buffer = (uint8_t*)vj_malloc(preview_plane_len * 3u);
    if(!global->pre_projection_preview_buffer)
        return 1;
    veejay_memset(global->pre_projection_preview_buffer, 0, preview_plane_len * 3u);
    veejay_memcpy(&global->pre_projection_preview_frame, info->effect_frame1, sizeof(VJFrame));
    global->pre_projection_preview_frame.data[0] = global->pre_projection_preview_buffer;
    global->pre_projection_preview_frame.data[1] = global->pre_projection_preview_buffer + preview_plane_len;
    global->pre_projection_preview_frame.data[2] = global->pre_projection_preview_buffer + preview_plane_len * 2u;
    global->pre_projection_preview_frame.data[3] = NULL;
    global->pre_projection_preview_valid = 0;
    {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        atomic_store_long_long(&global->pre_projection_preview_deadline_ms,
                               ((long long)now.tv_sec * 1000LL) +
                               ((long long)now.tv_nsec / 1000000LL) +
                               VJ_PREVIEW_DEMAND_TTL_MS);
    }
    if(pthread_mutex_init(&global->pre_projection_preview_mutex, NULL) != 0) {
        free(global->pre_projection_preview_buffer);
        global->pre_projection_preview_buffer = NULL;
        return 1;
    }
    global->pre_projection_preview_mutex_initialized = 1;

    const long frame_len = ((w*h)+w+w);
    size_t buf_len = frame_len * 4 * sizeof(uint8_t);

    sample_record_init(frame_len);
    vj_tag_record_init(w,h);


    global->feedback_buffer[0] = (uint8_t*) vj_malloc( buf_len );
    global->feedback_buffer[1] = global->feedback_buffer[0] + frame_len;
    global->feedback_buffer[2] = global->feedback_buffer[1] + frame_len;
    global->feedback_buffer[3] = global->feedback_buffer[2] + frame_len;

    veejay_memset( global->feedback_buffer[0], pixel_Y_lo_,frame_len);
    veejay_memset( global->feedback_buffer[1],128,frame_len);
    veejay_memset( global->feedback_buffer[2],128,frame_len);
    veejay_memset( global->feedback_buffer[3],0,frame_len);

    veejay_memcpy(&(global->feedback_frame), info->effect_frame1, sizeof(VJFrame));

    global->feedback_frame.data[0] = global->feedback_buffer[0];
    global->feedback_frame.data[1] = global->feedback_buffer[1];
    global->feedback_frame.data[2] = global->feedback_buffer[2];
    global->feedback_frame.data[3] = global->feedback_buffer[3];

    info->performer = (void*) global;
    return 0;
}

void vj_perform_destroy(veejay_t *info) {
    performer_global_t *global = (performer_global_t*) info->performer;
    free(global->preview_buffer->Y);
    free(global->preview_buffer);
    free(global->pre_projection_preview_buffer);
    if(global->pre_projection_preview_mutex_initialized)
        pthread_mutex_destroy(&global->pre_projection_preview_mutex);
    free(global);
}

static performer_t *vj_perform_init_performer(veejay_t *info, int chain_id)
{
    const int w = info->video_output_width;
    const int h = info->video_output_height;

    unsigned int c;
    long total_used = 0;

    performer_t *p = (performer_t*) vj_calloc(sizeof(performer_t));
    if(!p) {
        return NULL;
    }

    p->wav_rev_target_ms = -1;
    p->tmp1 = (VJFrame*) vj_calloc(sizeof(VJFrame));
    p->tmp2 = (VJFrame*) vj_calloc(sizeof(VJFrame));


    p->frame_buffer = (ycbcr_frame **) vj_calloc(sizeof(ycbcr_frame*) * SAMPLE_MAX_EFFECTS);
    if(!p->frame_buffer) {
        return NULL;
    }

    p->primary_buffer = (ycbcr_frame **) vj_calloc(sizeof(ycbcr_frame **) * PRIMARY_FRAMES);
    if(!p->primary_buffer) {
        return NULL;
    }

    size_t plane_len = (size_t)w * (size_t)h;
    size_t frame_len = 4u * plane_len;

    /* One primary frame is Y/U/V/A: four full-capacity planes. The previous
     * layout multiplied that four-plane size by four again and then spaced
     * every plane four plane-lengths apart, reserving sixteen planes per
     * frame. No primary-buffer user addresses beyond one full plane. */
    size_t performer_frame_size = frame_len;

    p->pribuf_len = PRIMARY_FRAMES * performer_frame_size;
    p->pribuf_area = vj_hmalloc( p->pribuf_len, "in primary buffers" );
    if( !p->pribuf_area ) {
        return NULL;
    }

    for( c = 0; c < PRIMARY_FRAMES; c ++ )
    {
        p->primary_buffer[c] = (ycbcr_frame*) vj_calloc(sizeof(ycbcr_frame));
        p->primary_buffer[c]->Y = p->pribuf_area + (performer_frame_size * c);
        p->primary_buffer[c]->Cb = p->primary_buffer[c]->Y  + plane_len;
        p->primary_buffer[c]->Cr = p->primary_buffer[c]->Cb + plane_len;
        p->primary_buffer[c]->alpha = p->primary_buffer[c]->Cr + plane_len;

        veejay_memset( p->primary_buffer[c]->Y, pixel_Y_lo_,plane_len);
        veejay_memset( p->primary_buffer[c]->Cb,128,plane_len);
        veejay_memset( p->primary_buffer[c]->Cr,128,plane_len);
        veejay_memset( p->primary_buffer[c]->alpha,0,plane_len);
        total_used += performer_frame_size;
    }

    p->stream_source_cache = p->primary_buffer[5];
    p->stream_source_cache_tick = 0;
    p->stream_source_cache_id = 0;
    p->stream_source_cache_valid = 0;
    p->sample_source_cache = p->primary_buffer[6];
    p->sample_source_cache_tick = 0;
    p->sample_source_cache_id = 0;
    p->sample_source_cache_valid = 0;
    p->source_n_cached_frames = 0;

    p->temp_buffer[0] = (uint8_t*) vj_malloc( frame_len );
    if(!p->temp_buffer[0]) {
        return NULL;
    }
    p->temp_buffer[1] = p->temp_buffer[0] + plane_len;
    p->temp_buffer[2] = p->temp_buffer[1] + plane_len;
    p->temp_buffer[3] = p->temp_buffer[2] + plane_len;

    veejay_memset(p->temp_buffer[2], 128, plane_len);
    veejay_memset(p->temp_buffer[1], 128, plane_len);
    veejay_memset(p->temp_buffer[3], 0, plane_len);
    veejay_memset(p->temp_buffer[0], 0, plane_len);

    p->rgba_buffer[0] = (uint8_t*) vj_malloc( frame_len * 2 );
    if(!p->rgba_buffer[0] ) {
        return NULL;
    }

    p->rgba_buffer[1] = p->rgba_buffer[0] + frame_len;

    veejay_memset( p->rgba_buffer[0], 0, frame_len * 2 );

    /* 4 planes of subrender output, followed by the p0/p1 reference frames
       (4 planes each) used by vj_perform_preprocess_secundary */
    p->subrender_buffer[0] = (uint8_t*) vj_malloc( frame_len * 3 );
    if(!p->subrender_buffer[0]) {
        return NULL;
    }
    p->subrender_buffer[1] = p->subrender_buffer[0] + plane_len;
    p->subrender_buffer[2] = p->subrender_buffer[1] + plane_len;
    p->subrender_buffer[3] = p->subrender_buffer[2] + plane_len;

    veejay_memset( p->subrender_buffer[0], pixel_Y_lo_,plane_len);
    veejay_memset( p->subrender_buffer[1],128,plane_len);
    veejay_memset( p->subrender_buffer[2],128,plane_len);
    veejay_memset( p->subrender_buffer[3],0,plane_len);

    total_used += frame_len;
    total_used += frame_len;
    total_used += (frame_len * 2);

    size_t fx_chain_size = (frame_len + frame_len + frame_len) * SAMPLE_MAX_EFFECTS;
    p->fx_chain_buffer = vj_hmalloc( fx_chain_size, "in fx chain buffers" );
    if(p->fx_chain_buffer == NULL ) {
        veejay_msg(VEEJAY_MSG_WARNING,"Unable to allocate sufficient memory to keep all FX chain buffers in RAM");
        return NULL;
    }
    total_used += fx_chain_size;
    p->fx_chain_buflen = fx_chain_size;


    for (c = 0; c < SAMPLE_MAX_EFFECTS; c++) {
        p->frame_buffer[c] = (ycbcr_frame *) vj_calloc(sizeof(ycbcr_frame));
         if(!p->frame_buffer[c]) {
             return NULL;
         }

         const int space = frame_len * 3;
         uint8_t *ptr = p->fx_chain_buffer + (c * space);
         p->frame_buffer[c]->Y = ptr;
         p->frame_buffer[c]->Cb = p->frame_buffer[c]->Y + plane_len;
         p->frame_buffer[c]->Cr = p->frame_buffer[c]->Cb + plane_len;
         p->frame_buffer[c]->alpha = p->frame_buffer[c]->Cr + plane_len;

         p->frame_buffer[c]->P0  = ptr + frame_len;
         p->frame_buffer[c]->P1  = p->frame_buffer[c]->P0 + frame_len;

         veejay_memset( p->frame_buffer[c]->Y, pixel_Y_lo_,plane_len);
         veejay_memset( p->frame_buffer[c]->Cb,128,plane_len);
         veejay_memset( p->frame_buffer[c]->Cr,128,plane_len);
         veejay_memset( p->frame_buffer[c]->alpha,0,plane_len);
         veejay_memset( p->frame_buffer[c]->P0, pixel_Y_lo_, plane_len );
         veejay_memset( p->frame_buffer[c]->P0 + plane_len, 128, plane_len * 2);
         veejay_memset( p->frame_buffer[c]->P1, pixel_Y_lo_, plane_len );
         veejay_memset( p->frame_buffer[c]->P1 + plane_len, 128, plane_len * 2);
     }

    veejay_memset( &(p->pvar_), 0, sizeof( varcache_t));


    veejay_msg(VEEJAY_MSG_INFO,
        "[PRODUCER] Using %.2f MB RAM, %.2f MB RAM pre-allocated for FX",
            ((float)total_used/1048576.0f),
            ((float)fx_chain_size/1048576.0f)
        );

    p->chain_id = chain_id;

    return p;
}

int vj_perform_init(veejay_t * info)
{
    int res = vj_perform_allocate( info );
    if( res != 0 ) {
        veejay_msg(0, "Failed to initialize performer.");
        return 0;
    }

    performer_global_t *global = (performer_global_t*) info->performer;

    chroma_subsample_init();
    chroma_supersample_init();

    global->A = vj_perform_init_performer(info,0);
    global->B = vj_perform_init_performer(info,1);

    if( info->uc->scene_detection ) {
        vj_el_auto_detect_scenes( info->edit_list, global->A->temp_buffer,info->video_output_width,info->video_output_height, info->uc->scene_detection );
    }

    return 1;
}

static void vj_perform_wav_live_lock(int lock);

static void vj_perform_close_audio(performer_t *p) {
    if (!p) return;

    if (p->lin_audio_buffer_)
        free(p->lin_audio_buffer_);
    p->lin_audio_buffer_ = NULL;

    if (p->audio_silence_)
        free(p->audio_silence_);
    p->audio_silence_ = NULL;

    veejay_memset(p->audio_buffer, 0, sizeof(uint8_t*) * SAMPLE_MAX_EFFECTS);

#ifdef HAVE_JACK
    vj_audio_declick_forget_owner(p);

    if (p->top_audio_buffer) {
        free(p->top_audio_buffer);
        p->top_audio_buffer = NULL;
        p->top_audio_buffer_capacity = 0;
    }
    if (p->external_audio_history) {
        /* an automatic mux may be copying from it */
        vj_perform_wav_live_lock(1);
        free(p->external_audio_history);
        p->external_audio_history = NULL;
        __atomic_add_fetch(&p->external_audio_history_gen, 1, __ATOMIC_RELEASE);
        vj_perform_wav_live_lock(0);
        p->external_audio_history_capacity = 0;
        p->external_audio_history_write = 0;
        p->external_audio_history_filled = 0;
        p->external_audio_history_frame_bytes = 0;
        p->external_audio_history_abs_write = 0;
        p->external_audio_read_pos = 0.0;
        p->external_audio_read_vel = 0.0;
        p->external_audio_live_reverse_valid = 0;
        p->external_audio_live_reverse_start = 0;
        p->external_audio_live_reverse_end = 0;
        p->external_audio_prev_valid = 0;
        p->external_audio_prev_frame_bytes = 0;
        p->clip_target_last_frame = -1;
        p->clip_target_last_mode = -1;
        p->clip_target_last_id = -1;
        veejay_memset(p->external_audio_prev_frame, 0, sizeof(p->external_audio_prev_frame));
    }
    if (p->external_audio_context) {
        free(p->external_audio_context);
        p->external_audio_context = NULL;
        p->external_audio_context_capacity = 0;
    }
    p->external_audio_transport_active = 0;
    p->external_audio_last_speed = 0;
    p->external_audio_last_rate_key = 0;
    p->external_audio_last_sync_key = -1;
    p->external_audio_prev_valid = 0;
    p->external_audio_prev_frame_bytes = 0;
    p->clip_target_last_frame = -1;
    p->clip_target_last_mode = -1;
    p->clip_target_last_id = -1;
    p->track_align_last_wide_search_ms = 0;
    p->track_align_last_wide_search_mode = -1;
    p->track_align_last_wide_search_id = -1;
    p->track_align_last_sync_mode = -999;
    p->track_align_last_sync_target_mode = -999;
    p->track_align_last_sync_reset_seq = -1;
    p->track_align_last_wide_snap_ms = 0;
    p->track_align_last_wide_snap_delta = 0;
    p->track_align_seen_reacquire_seq = 0;
    p->track_align_last_reacquire_ms = 0;
    p->track_align_last_servo_offer_ms = 0;
    p->track_align_servo_candidate_ms = 0;
    p->track_align_servo_sign = 0;
    p->track_align_servo_count = 0;
    p->track_align_servo_min_conf = 0;
    p->track_align_last_sync_mode = -999;
    p->track_align_last_sync_target_mode = -999;
    p->track_align_last_sync_reset_seq = -1;
    vj_perform_track_align_clear_candidate(p);
    vj_perform_track_align_clear_wide_buckets(p);
    veejay_memset(p->external_audio_prev_frame, 0, sizeof(p->external_audio_prev_frame));
    if (p->audio_rec_buffer) {
        free(p->audio_rec_buffer);
        p->audio_rec_buffer = NULL;
    }
    if (p->audio_render_buffer) {
        free(p->audio_render_buffer);
        p->audio_render_buffer = NULL;
    }

    if (p->audio_chain_final_buffer) {
        free(p->audio_chain_final_buffer);
        p->audio_chain_final_buffer = NULL;
    }

    if (p->down_sample_buffer) {
        free(p->down_sample_buffer);
        p->down_sample_buffer = NULL;
        p->down_sample_rec_buffer = NULL;
    }
    if( p->audio_downmix_buffer) {
        free(p->audio_downmix_buffer);
        p->audio_downmix_buffer = NULL;
    }

    if (p->audio_edge) {
        audio_edge_t *edge = p->audio_edge;
        if (edge->fwdL) free(edge->fwdL);
        if (edge->fwdR) free(edge->fwdR);
        if (edge->silenceL) free(edge->silenceL);
        if (edge->silenceR) free(edge->silenceR);
        if (edge->history) free(edge->history);
        if (edge->fade_lut) free(edge->fade_lut);
        free(edge);
        p->audio_edge = NULL;
    }

#endif

}

int init_audio_resampler(veejay_t *info, performer_t *p) {
#ifdef HAVE_JACK
    editlist *el = vj_perform_audio_editlist(info);

    if(!vj_perform_audio_media_valid(el))
        return 1;

    const int chans = el->audio_chans;
    const int rate  = el->audio_rate;

    p->audio_scratcher = vj_scratch_init(chans, rate, el->video_fps);
#endif
    return 1;
}


int vj_perform_init_audio(veejay_t * info, int AorB)
{
#ifndef HAVE_JACK
    veejay_msg(VEEJAY_MSG_DEBUG, "Jack was not enabled during build, no support for audio");
#else

    performer_global_t *global = (performer_global_t*) info->performer;
    editlist *el = vj_perform_audio_editlist(info);

    if(!vj_perform_audio_params_valid(el)) {
        if(!vj_perform_prepare_silence_audio_params(el)) {
            veejay_msg(VEEJAY_MSG_WARNING, "[AUDIO] Unable to prepare silent audio runtime parameters");
            return 0;
        }
    }

    performer_t *p = (AorB ? global->A : global->B);

    if(p && p->top_audio_buffer && p->audio_edge && p->audio_silence_)
        return 1;

    double samples_per_frame = (double)el->audio_rate / (double)el->video_fps;
    const uint32_t sample_len = ceil(samples_per_frame) * el->audio_bps;


    const uint32_t runtime_audio_len = (uint32_t)(ceil((double)el->audio_rate * 2.0) * el->audio_bps) + 4096;
    const uint32_t top_audio_len = (runtime_audio_len > (8 * PERFORM_AUDIO_SIZE)) ? runtime_audio_len : (8 * PERFORM_AUDIO_SIZE);

    p->top_audio_buffer =
        (uint8_t *) vj_calloc(sizeof(uint8_t) * top_audio_len);
    if(!p->top_audio_buffer)
        return 0;
    p->top_audio_buffer_capacity = top_audio_len;


    double external_history_seconds = VJ_EXTERNAL_AUDIO_HISTORY_SECONDS;
    if(external_history_seconds < 8.0)
        external_history_seconds = 8.0;
    else if(external_history_seconds > VJ_EXTERNAL_AUDIO_HISTORY_MAX_SECONDS)
        external_history_seconds = VJ_EXTERNAL_AUDIO_HISTORY_MAX_SECONDS;

    const uint32_t external_history_len =
        (uint32_t)(ceil((double)el->audio_rate * external_history_seconds) * el->audio_bps) + top_audio_len;

    p->external_audio_history =
        (uint8_t*) vj_calloc(sizeof(uint8_t) * external_history_len);
    if(!p->external_audio_history)
        return 0;
    p->external_audio_history_capacity = external_history_len;
    p->external_audio_history_write = 0;
    p->external_audio_history_filled = 0;
    p->external_audio_history_frame_bytes = 0;
    p->external_audio_history_abs_write = 0;
    __atomic_add_fetch(&p->external_audio_history_gen, 1, __ATOMIC_RELEASE);
    p->external_audio_read_pos = 0.0;
    p->external_audio_read_vel = 0.0;
    p->external_audio_tape_feed_abs = 0;
    p->external_audio_tape_feed_valid = 0;
    p->external_audio_live_reverse_valid = 0;
    p->external_audio_live_reverse_start = 0;
    p->external_audio_live_reverse_end = 0;

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-EXT] JACK monitor history %.1f seconds (%u bytes, rate=%d frame_bytes=%d)",
               external_history_seconds,
               external_history_len,
               el->audio_rate,
               el->audio_bps);

    p->external_audio_context =
        (uint8_t*) vj_calloc(sizeof(uint8_t) * top_audio_len);
    if(!p->external_audio_context)
        return 0;
    p->external_audio_context_capacity = top_audio_len;
    p->external_audio_transport_active = 0;
    p->external_audio_last_speed = 0;
    p->external_audio_last_rate_key = 0;
    p->external_audio_last_sync_key = -1;
    p->external_audio_prev_valid = 0;
    p->external_audio_prev_frame_bytes = 0;
    p->clip_target_last_frame = -1;
    p->clip_target_last_mode = -1;
    p->clip_target_last_id = -1;
    p->track_align_last_wide_search_ms = 0;
    p->track_align_last_wide_search_mode = -1;
    p->track_align_last_wide_search_id = -1;
    p->track_align_last_sync_mode = -999;
    p->track_align_last_sync_target_mode = -999;
    p->track_align_last_sync_reset_seq = -1;
    p->track_align_last_wide_snap_ms = 0;
    p->track_align_last_wide_snap_delta = 0;
    p->track_align_seen_reacquire_seq = 0;
    p->track_align_last_reacquire_ms = 0;
    p->track_align_last_servo_offer_ms = 0;
    p->track_align_servo_candidate_ms = 0;
    p->track_align_servo_sign = 0;
    p->track_align_servo_count = 0;
    p->track_align_servo_min_conf = 0;
    p->track_align_last_sync_mode = -999;
    p->track_align_last_sync_target_mode = -999;
    p->track_align_last_sync_reset_seq = -1;
    vj_perform_track_align_clear_candidate(p);
    vj_perform_track_align_clear_wide_buckets(p);
    veejay_memset(p->external_audio_prev_frame, 0, sizeof(p->external_audio_prev_frame));

    p->audio_rec_buffer =
        (uint8_t *) vj_calloc(sizeof(uint8_t) * top_audio_len );
    if(!p->audio_rec_buffer)
        return 0;

    p->down_sample_buffer = (uint8_t*) vj_calloc(sizeof(uint8_t) * (sample_len * MAX_SPEED_AV) + 1024 + 128 );
    if(!p->down_sample_buffer)
        return 0;
    p->down_sample_rec_buffer = p->down_sample_buffer + (sizeof(uint8_t) * sample_len * MAX_SPEED_AV );

    {
        int audio_render_frames = TRACK_ALIGN_AUDIO_RENDER_FRAMES;
        if(audio_render_frames < SAMPLE_MAX_EFFECTS)
            audio_render_frames = SAMPLE_MAX_EFFECTS;
        p->audio_render_buffer = (uint8_t*) vj_calloc(sizeof(uint8_t) * sample_len * audio_render_frames );
        if(!p->audio_render_buffer)
            return 0;
        p->audio_render_buffer_capacity = (size_t)sample_len * (size_t)audio_render_frames;
    }

    p->audio_chain_final_buffer = (uint8_t*) vj_calloc(sizeof(uint8_t) * sample_len );
    if(!p->audio_chain_final_buffer)
        return 0;

    p->audio_downmix_buffer =  (uint8_t *) vj_calloc(sizeof(uint8_t) * sample_len * SAMPLE_MAX_EFFECTS );
    if(!p->audio_downmix_buffer)
        return 0;


    p->lin_audio_buffer_ = (uint8_t*) vj_calloc( sizeof(uint8_t) * sample_len * SAMPLE_MAX_EFFECTS );
    if(!p->lin_audio_buffer_)
        return 0;

    for (int i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
        p->audio_buffer[i] = p->lin_audio_buffer_ + (sample_len * i);
    }

    p->audio_silence_ = (uint8_t*) vj_calloc( sizeof(uint8_t) * sample_len );
    if(!p->audio_silence_)
        return 0;

    audio_edge_t *edge = (audio_edge_t*) vj_calloc( sizeof(audio_edge_t) );
    if(!edge) {
        return 0;
    }

    edge->buflen = (sample_len * MAX_SPEED_AV * sizeof(int16_t));

    edge->fwdL = (int16_t*) vj_calloc( sizeof(int16_t) * edge->buflen);
    edge->fwdR = (int16_t*) vj_calloc( sizeof(int16_t) * edge->buflen);
    edge->silenceL = (int16_t*) vj_calloc( sizeof(int16_t) * edge->buflen);
    edge->silenceR = (int16_t*) vj_calloc( sizeof(int16_t) * edge->buflen);

    edge->history = (int16_t*) vj_calloc( sizeof(int16_t) * edge->buflen * el->audio_chans);

    edge->fade_lut = (float*) vj_calloc( sizeof(float) * 257);
    for (int i = 0; i <= FADE_LUT_SIZE; i++) {

        edge->fade_lut[i] = sinf(((float)i / FADE_LUT_SIZE) * (1.57079632679f));
    }

    p->audio_edge = edge;


    return init_audio_resampler(info, p );

#endif
    return 0;
}

static void vj_perform_free_performer(performer_t *p)
{
    int c;
    if(p->frame_buffer) {
        for(c = 0; c < SAMPLE_MAX_EFFECTS; c ++ )
        {
            if(p->frame_buffer[c]) {
                free(p->frame_buffer[c]);
                p->frame_buffer[c] = NULL;
            }
        }
        free(p->frame_buffer);
        p->frame_buffer = NULL;
    }

    if(p->primary_buffer){
        for( c = 0;c < PRIMARY_FRAMES; c++ )
        {
            free(p->primary_buffer[c] );
            p->primary_buffer[c] = NULL;
        }
        free(p->primary_buffer);
        p->primary_buffer = NULL;
    }


   if(p->temp_buffer[0]) {
       free(p->temp_buffer[0]);
       p->temp_buffer[0] = NULL;
   }
   if(p->subrender_buffer[0]) {
       free(p->subrender_buffer[0]);
       p->subrender_buffer[0] = NULL;
   }

   if(p->rgba_buffer[0]) {
       free(p->rgba_buffer[0]);
       p->rgba_buffer[0] = NULL;
   }

   if(p->fx_chain_buffer)
   {
        munlock(p->fx_chain_buffer, p->fx_chain_buflen);
        free(p->fx_chain_buffer);
   }

   if(p->output_hold_buffer) {
       free(p->output_hold_buffer);
       p->output_hold_buffer = NULL;
       p->output_hold_buflen = 0;
   }

   if(p->pribuf_area)
   {
       munlock(p->pribuf_area, p->pribuf_len);
       free(p->pribuf_area);
   }

   yuv_free_swscaler( p->rgba2yuv_scaler );
   yuv_free_swscaler( p->yuv2rgba_scaler );
   yuv_free_swscaler( p->yuv420_scaler );

   free(p->rgba_frame[0]);
   free(p->rgba_frame[1]);

   for(c = 0; c < VJ_PERFORM_SLOW_SLOTS; c++) {
       vj_slowmo_free(p->slow[c].motion);
       p->slow[c].motion = NULL;
       p->slow[c].valid = 0;
   }
}

void vj_perform_free(veejay_t * info)
{
    performer_global_t *global = (performer_global_t*)info->performer;
    if( global == NULL ) {
        return;
    }

    munlockall();

    sample_record_free();

    if (global->preview_buffer){
        if(global->preview_buffer->Y)
            free(global->preview_buffer->Y);
        free(global->preview_buffer);
    }
    if(global->pre_projection_preview_buffer) {
        free(global->pre_projection_preview_buffer);
        global->pre_projection_preview_buffer = NULL;
        global->pre_projection_preview_valid = 0;
    }
    if(global->pre_projection_preview_mutex_initialized) {
        pthread_mutex_destroy(&global->pre_projection_preview_mutex);
        global->pre_projection_preview_mutex_initialized = 0;
    }
    if(global->feedback_buffer[0]) {
       free(global->feedback_buffer[0]);
       global->feedback_buffer[0] = NULL;
    }

    if( global->A )
        vj_perform_free_performer( global->A );
    if( global->B )
        vj_perform_free_performer( global->B );

    if(info->edit_list && info->edit_list->has_audio) {
        vj_perform_close_audio(global->A);
        vj_perform_close_audio(global->B);
    }

    vj_perform_record_buffer_free(global);

    vj_avcodec_stop(global->encoder_,0);

    free(global);
}

int vj_perform_preview_max_width(veejay_t *info) {
    performer_global_t *global = (performer_global_t*)info->performer;
    return global->preview_max_w;
}

int vj_perform_preview_max_height(veejay_t *info) {
    performer_global_t *global = (performer_global_t*)info->performer;
    return global->preview_max_h;
}

int vj_perform_audio_start(veejay_t * info)
{
    editlist *el = info->edit_list;

    if(!el)
        return 0;

#ifdef HAVE_JACK
    if(info->settings && atomic_load_int(&info->settings->audio_threads_disabled))
        return 0;

    if(el->has_audio && !vj_perform_audio_params_valid(el)) {
        veejay_msg(VEEJAY_MSG_WARNING, "[AUDIO] Embedded audio stream has invalid parameters; audio playback disabled");
        return 0;
    }

    {
        long now_ms = vj_audio_jack_start_now_ms();
        if(!vj_audio_jack_start_may_attempt(now_ms))
            return 0;
    }

    const int silent_output = !el->has_audio;
    int saved_has_audio = el->has_audio;

    if(silent_output) {
        if(!vj_perform_prepare_silence_audio_params(el)) {
            veejay_msg(VEEJAY_MSG_WARNING, "[AUDIO] Unable to prepare silent playback parameters");
            return 0;
        }

        if(info->current_edit_list && info->current_edit_list != el)
            vj_perform_prepare_silence_audio_params(info->current_edit_list);

        veejay_msg(VEEJAY_MSG_INFO,
                   "[AUDIO] No embedded audio stream; starting JACK silence output (%ld Hz, %d channels, %d bit)",
                   (long)el->audio_rate,
                   el->audio_chans,
                   el->audio_bits);
        el->has_audio = 1;
    }

    vj_jack_initialize();

    int res = vj_jack_init_duplex(el);

    if( res <= 0 ) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO] Jack duplex start failed; falling back to playback-only mode");

        vj_jack_initialize();
        res = vj_jack_init(el);
    }

    if(silent_output)
        el->has_audio = saved_has_audio;

    if( res <= 0 ) {
        vj_audio_jack_start_note_failure(vj_audio_jack_start_now_ms(),
                                         "unable to connect to JACK server");
        veejay_msg(0, "[AUDIO] Audio playback disabled");
        info->audio = NO_AUDIO;
        return 0;
    }

    vj_audio_jack_start_backoff_reset();

    if(vj_jack_has_input())
        veejay_msg(VEEJAY_MSG_DEBUG,"[AUDIO] Jack audio playback started with capture input ports");
    else
        veejay_msg(VEEJAY_MSG_WARNING,"[AUDIO] Jack audio playback started without capture input ports");

    return 1;
#else
    if(el->has_audio)
        veejay_msg(VEEJAY_MSG_WARNING, "[AUDIO] Jack support not compiled in (no audio)");
    return 0;
#endif
}

void vj_perform_audio_stop(veejay_t * info)
{
    if (info->audio == AUDIO_PLAY) {
#ifdef HAVE_JACK
        vj_jack_stop();
#endif
        info->audio = NO_AUDIO;
    }
}

void vj_perform_get_primary_frame(veejay_t * info, uint8_t **frame)
{
    performer_global_t *g = (performer_global_t*) info->performer;
    performer_t *p = g->A;

    if(info->effect_frame1 && info->effect_frame1->data[0]) {
        frame[0] = info->effect_frame1->data[0];
        frame[1] = info->effect_frame1->data[1];
        frame[2] = info->effect_frame1->data[2];
        frame[3] = info->effect_frame1->data[3];
        return;
    }

    frame[0] = p->primary_buffer[info->out_buf]->Y;
    frame[1] = p->primary_buffer[info->out_buf]->Cb;
    frame[2] = p->primary_buffer[info->out_buf]->Cr;
    frame[3] = p->primary_buffer[info->out_buf]->alpha;
}

uint8_t *vj_perform_get_preview_buffer(veejay_t *info)
{
    performer_global_t *global = (performer_global_t*)info->performer;
    return global->preview_buffer->Y;
}

static inline long long vj_perform_preview_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return ((long long)now.tv_sec * 1000LL) +
           ((long long)now.tv_nsec / 1000000LL);
}

void vj_perform_request_pre_projection_preview(veejay_t *info)
{
    performer_global_t *global;
    if(!info->performer)
        return;

    global = (performer_global_t*)info->performer;
    atomic_store_long_long(&global->pre_projection_preview_deadline_ms,
                           vj_perform_preview_now_ms() +
                           VJ_PREVIEW_DEMAND_TTL_MS);
}

/* Snapshot the current fully rendered video immediately before viewport
 * projection. This path is source-agnostic: sample, stream, V4L2, network and
 * generated sources all use the same active frame. The snapshot lets the VIMS
 * preview request read a stable previous frame at the producer boundary. */
static void vj_perform_capture_pre_projection_preview(veejay_t *info, const VJFrame *frame)
{
    performer_global_t *global = (performer_global_t*)info->performer;
    if(!global || !global->pre_projection_preview_buffer ||
       !global->pre_projection_preview_mutex_initialized || !frame || !frame->data[0])
        return;

    if(vj_perform_preview_now_ms() >
       atomic_load_long_long(&global->pre_projection_preview_deadline_ms))
        return;

    const size_t plane_capacity = (size_t)info->video_output_width *
                                  (size_t)info->video_output_height;
    if(frame->width <= 0 || frame->height <= 0 ||
       frame->uv_width <= 0 || frame->uv_height <= 0 ||
       frame->stride[0] < frame->width ||
       (frame->data[1] && frame->stride[1] < frame->uv_width) ||
       (frame->data[2] && frame->stride[2] < frame->uv_width) ||
       (size_t)frame->width * (size_t)frame->height > plane_capacity ||
       (size_t)frame->uv_width * (size_t)frame->uv_height > plane_capacity)
        return;

    pthread_mutex_lock(&global->pre_projection_preview_mutex);
    global->pre_projection_preview_valid = 0;
    veejay_memcpy(&global->pre_projection_preview_frame, frame, sizeof(VJFrame));
    global->pre_projection_preview_frame.data[0] = global->pre_projection_preview_buffer;
    global->pre_projection_preview_frame.data[1] = global->pre_projection_preview_buffer + plane_capacity;
    global->pre_projection_preview_frame.data[2] = global->pre_projection_preview_buffer + plane_capacity * 2u;
    global->pre_projection_preview_frame.data[3] = NULL;
    global->pre_projection_preview_frame.format = alpha_fmt_to_yuv(frame->format);
    global->pre_projection_preview_frame.yuv_fmt =
        alpha_fmt_to_yuv(frame->yuv_fmt);
    global->pre_projection_preview_frame.stride[0] = frame->width;
    global->pre_projection_preview_frame.stride[1] = frame->uv_width;
    global->pre_projection_preview_frame.stride[2] = frame->uv_width;
    global->pre_projection_preview_frame.stride[3] = 0;
    global->pre_projection_preview_frame.len = frame->width * frame->height;
    global->pre_projection_preview_frame.uv_len = frame->uv_width * frame->uv_height;

    for(int y = 0; y < frame->height; y++)
        veejay_memcpy(global->pre_projection_preview_frame.data[0] +
                          (size_t)y * (size_t)frame->width,
                      frame->data[0] + (size_t)y * (size_t)frame->stride[0],
                      (size_t)frame->width);

    for(int y = 0; y < frame->uv_height; y++) {
        uint8_t *dst_u = global->pre_projection_preview_frame.data[1] +
                         (size_t)y * (size_t)frame->uv_width;
        uint8_t *dst_v = global->pre_projection_preview_frame.data[2] +
                         (size_t)y * (size_t)frame->uv_width;
        if(frame->data[1])
            veejay_memcpy(dst_u,
                          frame->data[1] + (size_t)y * (size_t)frame->stride[1],
                          (size_t)frame->uv_width);
        else
            veejay_memset(dst_u, 128, (size_t)frame->uv_width);
        if(frame->data[2])
            veejay_memcpy(dst_v,
                          frame->data[2] + (size_t)y * (size_t)frame->stride[2],
                          (size_t)frame->uv_width);
        else
            veejay_memset(dst_v, 128, (size_t)frame->uv_width);
    }

    global->pre_projection_preview_valid = 1;
    pthread_mutex_unlock(&global->pre_projection_preview_mutex);
}

int vj_perform_lock_pre_projection_preview_frame(veejay_t *info, VJFrame *frame)
{
    performer_global_t *global;
    if(!frame || !info->performer)
        return 0;

    global = (performer_global_t*)info->performer;
    if(!global->pre_projection_preview_buffer ||
       !global->pre_projection_preview_mutex_initialized)
        return 0;

    pthread_mutex_lock(&global->pre_projection_preview_mutex);
    if(!global->pre_projection_preview_valid) {
        pthread_mutex_unlock(&global->pre_projection_preview_mutex);
        return 0;
    }

    veejay_memcpy(frame, &global->pre_projection_preview_frame, sizeof(VJFrame));
    return 1;
}

void vj_perform_unlock_pre_projection_preview_frame(veejay_t *info)
{
    performer_global_t *global;
    if(!info->performer)
        return;
    global = (performer_global_t*)info->performer;
    if(global->pre_projection_preview_mutex_initialized)
        pthread_mutex_unlock(&global->pre_projection_preview_mutex);
}

void    vj_perform_get_crop_dimensions(veejay_t *info, int *w, int *h)
{
    *w = info->video_output_width - info->settings->viewport.left - info->settings->viewport.right;
    *h = info->video_output_height - info->settings->viewport.top - info->settings->viewport.bottom;
}

static long stream_pts_ = 0;
static int vj_perform_compress_primary_frame_s2(veejay_t *info,VJFrame *frame )
{
    performer_global_t *g = (performer_global_t*) info->performer;
    if( g->encoder_ == NULL ) {
        g->encoder_ = vj_avcodec_start(info->effect_frame1, ENCODER_MJPEG, NULL);
        if(g->encoder_ == NULL) {
            return 0;
        }
    }

    return vj_avcodec_encode_frame(g->encoder_,
            stream_pts_ ++,
            ENCODER_MJPEG,
            frame->data,
            vj_avcodec_get_buf(g->encoder_),
            vj_avcodec_get_buf_size(g->encoder_),
            frame->format);
}

void    vj_perform_send_primary_frame_s2(veejay_t *info, int mcast, int to_mcast_link_id, VJFrame *display_frame)
{
    int i;
    performer_global_t *g = (performer_global_t*) info->performer;

    if( info->splitter ) {
        for ( i = 0; i < VJ_MAX_CONNECTIONS ; i ++ ) {
            if( info->rlinks[i] >= 0 ) {
                int link_id = info->rlinks[i];
                if( link_id == -1 )
                    continue;

                int screen_id = info->splitted_screens[ i ];
                if( screen_id < 0 )
                    continue;

                VJFrame *frame = vj_split_get_screen( info->splitter, screen_id );
                if(!frame) {
                    info->rlinks[i] = -1;
                    info->splitted_screens[i] = -1;
                    continue;
                }

                int data_len = vj_perform_compress_primary_frame_s2( info, frame );
                if(data_len <= 0)
                    continue;

                if( vj_server_send_frame( info->vjs[3], link_id, vj_avcodec_get_buf(g->encoder_),data_len, frame ) <= 0 ) {
                    _vj_server_del_client( info->vjs[3], link_id );
                }

                info->rlinks[i] = -1;
                info->splitted_screens[i] = -1;
            }
        }

        atomic_store_int(&info->settings->unicast_frame_sender, 0);
    }
    else {

        int data_len = vj_perform_compress_primary_frame_s2( info, display_frame );
        if( data_len <= 0) {
            return;
        }

        int id = (mcast ? 2: 3);

        if(!mcast)
        {
            for( i = 0; i < VJ_MAX_CONNECTIONS; i++ ) {
                if( info->rlinks[i] != -1 ) {
                    if(vj_server_send_frame( info->vjs[id], info->rlinks[i], vj_avcodec_get_buf(g->encoder_), data_len, display_frame )<=0)
                    {
                            _vj_server_del_client( info->vjs[id], info->rlinks[i] );
                    }
                    info->rlinks[i] = -1;
                }
            }

            atomic_store_int(&info->settings->unicast_frame_sender ,0);
        }
        else
        {
            if(vj_server_send_frame( info->vjs[id], to_mcast_link_id, vj_avcodec_get_buf(g->encoder_), data_len, display_frame )<=0)
            {
                veejay_msg(VEEJAY_MSG_DEBUG,  "Error sending multicast frame");
            }
        }
    }
}

void vj_perform_get_primary_frame_420p(veejay_t *info, uint8_t **frame )
{
    performer_global_t *g = (performer_global_t*) info->performer;
    performer_t *p = g->A;

    p->yuv420_frame[0]->data[0] = frame[0] = p->temp_buffer[0];
    p->yuv420_frame[0]->data[1] = frame[1] = p->temp_buffer[1];
    p->yuv420_frame[0]->data[2] = frame[2] = p->temp_buffer[2];
    p->yuv420_frame[0]->data[3] = frame[3] = p->temp_buffer[3];

    VJFrame pframe;
    memcpy(&pframe, info->effect_frame1, sizeof(VJFrame));
    pframe.data[0] = info->effect_frame1->data[0];
    pframe.data[1] = info->effect_frame1->data[1];
    pframe.data[2] = info->effect_frame1->data[2];
    pframe.stride[0] = p->yuv420_frame[0]->stride[0];
    pframe.stride[1] = p->yuv420_frame[0]->stride[0] >> 1;
    pframe.stride[2] = p->yuv420_frame[0]->stride[1];
    pframe.stride[3] = 0;

    vj_perform_format_changed_yuv(p, &pframe);
    yuv_convert_and_scale( p->yuv420_scaler, &pframe, p->yuv420_frame[0] );
}

static void *vj_perform_init_scaler(VJFrame *src, VJFrame *dst) {
    sws_template templ;
    veejay_memset(&templ,0,sizeof(sws_template));
    templ.flags = yuv_which_scaler();

    return yuv_init_swscaler( src, dst, &templ, yuv_sws_get_cpu_flags() );
}

static int vj_perform_format_changed_yuv(performer_t *p, VJFrame *frame) {

    if( p->yuv420_scaler == NULL || p->yuv420_frame[0] == NULL || p->fx_yuv_format != frame->format) {
        if(p->yuv420_frame[0]) {
           free(p->yuv420_frame[0]);
        }
        p->yuv420_frame[0] = yuv_yuv_template(NULL, NULL,NULL, frame->width,frame->height,
            frame->range ? PIX_FMT_YUVJ420P : PIX_FMT_YUV420P);
        if(!p->yuv420_frame[0]) {
            return 0;
        }
        if(p->yuv420_scaler)
            yuv_free_swscaler(p->yuv420_scaler);
        p->yuv420_scaler = vj_perform_init_scaler(frame, p->yuv420_frame[0]);
        if(p->yuv420_scaler == NULL )
            return 0;
    }

    p->fx_yuv_format = frame->format;

    return 1;

}

static int vj_perform_format_changed_rgb(performer_t *p, VJFrame *frame) {


    if( p->yuv2rgba_scaler == NULL || p->rgba_frame[0] == NULL || p->fx_rgb_format != frame->format ) {
        if(p->rgba_frame[0]) {
            free(p->rgba_frame[0]);
        }

        p->rgba_frame[0] = yuv_rgb_template( p->rgba_buffer[0], frame->width, frame->height, PIX_FMT_RGBA );
        if(!p->rgba_frame[0])
            return 0;

        if(p->yuv2rgba_scaler) {
            yuv_free_swscaler(p->yuv2rgba_scaler);
        }

        p->yuv2rgba_scaler = vj_perform_init_scaler(frame, p->rgba_frame[0]);
        if(p->yuv2rgba_scaler == NULL )
            return 0;
    }


    if( p->rgba2yuv_scaler == NULL || p->rgba_frame[1] == NULL || p->fx_rgb_format != frame->format ) {
        if(p->rgba_frame[1]) {
            free(p->rgba_frame[1]);
        }

        p->rgba_frame[1] = yuv_rgb_template( p->rgba_buffer[0], frame->width, frame->height, PIX_FMT_RGBA );
        if(!p->rgba_frame[1])
            return 0;

        if(p->rgba2yuv_scaler) {
            yuv_free_swscaler(p->rgba2yuv_scaler);
        }
        p->rgba2yuv_scaler = vj_perform_init_scaler(p->rgba_frame[1], frame);
        if(p->rgba2yuv_scaler == NULL )
            return 0;
    }


    p->rgba_frame[0]->data[0] = p->rgba_buffer[0];
    p->rgba_frame[1]->data[0] = p->rgba_buffer[1];
    p->fx_rgb_format = frame->format;

    return 1;
}

/*
 * Sample presentation clock.
 *
 * The audio producer moves the transport cursor (current_frame_num) once per
 * audio block in vj_perform_inc_frame.  It is paced by room in the JACK ring,
 * so the moments it moves jitter by up to a JACK period against the video
 * clock, and a render that reads the cursor whenever it wakes sees it move 0
 * or 2 steps now and then: a repeated frame followed by a skipped one.
 *
 * Every move is logged here instead (frame, slow motion slice, the mapping
 * generation around the move and the auto-mux counters after it).  A render
 * of a sample or stream presents the logged moves in order, as many as
 * master ticks passed since the render before (one in steady playback), so
 * the picture (of a stream: its FX timeline) walks exactly the path the
 * audio walks (loop edges, ping-pong, random, speed, frame duplication) at
 * the pace of the video clock.  The reader stays as few moves behind the
 * newest as the jitter allows: it holds a move when the next one is not
 * there yet, and drops one spare move after it had one in hand for
 * VJ_SCLOCK_TRIM_S, at the next jump of the path when one comes within twice
 * that time.  With frame repeat it drops only a whole frame (all its
 * slices), at a frame boundary, once it had that many spare moves in hand
 * for VJ_SCLOCK_TRIM_S, so the slow motion shows every slice of the frames
 * it shows.  A hold that follows such a drop shows
 * the drop came too early: the time doubles, up to VJ_SCLOCK_TRIM_MAX_S.  A
 * jump made outside the audio producer (seek, sample change) is presented
 * at once.
 *
 * One writer (the audio producer), one reader (the video producer); the
 * reader never waits for the writer.
 */
#define VJ_SCLOCK_RING 64        /* power of two */
#define VJ_SCLOCK_LAG_MAX 4      /* moves behind the newest before catching up */
#define VJ_SCLOCK_TRIM_S 2.0     /* a spare move held this long is dropped */
#define VJ_SCLOCK_TRIM_MAX_S 16.0
#define VJ_SCLOCK_MAX_TICKS 16   /* more master ticks than this restart the reader */

typedef struct {
    long long frame;
    long long mux_tick;
    long long mux_edge_tick;
    long long mux_edge_frame;
    int slice;
    int slice_len;
    int id;
    int mode;
    int epoch_before;
    int epoch_after;
    int reseat_seq;
    int arm_seq;
} vj_sclock_step_t;

static struct {
    vj_sclock_step_t ring[VJ_SCLOCK_RING];
    volatile long long written;  /* moves logged; written by the audio producer */
    volatile int busy;           /* odd while the audio producer is in a move */

    /* video producer only */
    int valid;
    int presenting;              /* this render presents a sample or stream from the log */
    int id;
    int mode;
    int epoch;                   /* mapping generation of the presented move */
    long long index;             /* log index of the presented move */
    long long tick;              /* master tick of the render before */
    int trim_ticks;
    int trim_min;
    int trimmed;                 /* the last correction dropped a move */
    int trim_due;                /* renders left to drop a spare move at a jump */
    double trim_s;               /* 0: VJ_SCLOCK_TRIM_S */
    long long frame;
    int slice;
    int slice_len;
    int phase_ok;                /* the presented move follows the one before */
} vj_sclock;

static int vj_sclock_mapping(video_playback_setup *settings, long long *frame, int fallback)
{
    for(int i = 0; i < 1024; i++) {
        const int before = __atomic_load_n(&settings->video_mapping_epoch, __ATOMIC_ACQUIRE);
        long long target;
        if(before & 1)
            continue;
        target = atomic_load_long_long(&settings->video_mapping_frame);
        if(__atomic_load_n(&settings->video_mapping_epoch, __ATOMIC_ACQUIRE) == before) {
            if(frame)
                *frame = target;
            return before;
        }
    }
    return fallback;
}

static int vj_sclock_read(long long index, vj_sclock_step_t *s)
{
    if(index < 0)
        return 0;
    *s = vj_sclock.ring[index & (VJ_SCLOCK_RING - 1)];
    /* overwritten while copied */
    return atomic_load_long_long(&vj_sclock.written) - index < VJ_SCLOCK_RING - 1;
}

/* audio producer: log the move vj_perform_inc_frame just made */
static void vj_sclock_log(veejay_t *info, int epoch_before)
{
    video_playback_setup *settings = info->settings;
    const long long w = vj_sclock.written;
    vj_sclock_step_t *s = &vj_sclock.ring[w & (VJ_SCLOCK_RING - 1)];

    s->frame = atomic_load_long_long(&settings->current_frame_num);
    s->slice = atomic_load_int(&settings->audio_slice);
    s->slice_len = atomic_load_int(&settings->audio_slice_len);
    s->id = info->uc->sample_id;
    s->mode = info->uc->playback_mode;
    s->epoch_before = epoch_before;
    s->epoch_after = vj_sclock_mapping(settings, NULL, epoch_before + 1);
    s->reseat_seq = atomic_load_int(&settings->audio_wav_reseat_seq);
    s->arm_seq = atomic_load_int(&settings->audio_wav_arm_seq);
    vj_audio_mux_advance_state(&s->mux_tick, &s->mux_edge_tick, &s->mux_edge_frame);

    atomic_store_long_long(&vj_sclock.written, w + 1);
}

static long long vj_sclock_restart(veejay_t *info, long long live, long long w, int epoch, long long tick)
{
    vj_sclock.valid = 1;
    vj_sclock.id = info->uc->sample_id;
    vj_sclock.mode = info->uc->playback_mode;
    vj_sclock.epoch = epoch;
    vj_sclock.index = w - 1;
    vj_sclock.tick = tick;
    vj_sclock.trim_ticks = 0;
    vj_sclock.trim_min = INT_MAX;
    vj_sclock.trim_due = 0;
    vj_sclock.frame = live;
    vj_sclock.slice = 0;
    vj_sclock.slice_len = 0;
    vj_sclock.phase_ok = 0;
    vj_audio_mux_note_transport(info);
    return live;
}

/* the moves from index on hold one whole frame of 'span' slices, and the
   move after them starts the next frame */
static int vj_sclock_whole_frame(long long index, int span)
{
    vj_sclock_step_t a, s;

    if(!vj_sclock_read(index, &a) || a.slice != 0 || a.slice_len != span)
        return 0;
    for(int k = 1; k < span; k++) {
        if(!vj_sclock_read(index + k, &s) || s.frame != a.frame ||
           s.slice != k || s.slice_len != span)
            return 0;
    }
    return vj_sclock_read(index + span, &s) && s.slice == 0;
}

/* video producer: the frame this render of a sample presents */
static long long vj_sclock_present(veejay_t *info, long long live)
{
    video_playback_setup *settings = info->settings;
    const long long tick = atomic_load_long_long(&settings->master_frame_num);
    long long mapping = live;
    /* in this order: a generation the audio producer published in a move is
       either still in that move (busy) or logged with it */
    const int epoch = vj_sclock_mapping(settings, &mapping, vj_sclock.epoch);
    const int busy = atomic_load_int(&vj_sclock.busy) & 1;
    const long long w = atomic_load_long_long(&vj_sclock.written);
    vj_sclock_step_t s;
    long long ticks, next, slack;
    int trim_len, span, jumped = 0;

    vj_sclock.presenting = 1;

    if(!vj_sclock.valid ||
       vj_sclock.id != info->uc->sample_id ||
       vj_sclock.mode != info->uc->playback_mode)
        return vj_sclock_restart(info, live, w, epoch, tick);

    ticks = tick - vj_sclock.tick;
    if(ticks < 0 || ticks > VJ_SCLOCK_MAX_TICKS ||
       w - 1 - vj_sclock.index >= VJ_SCLOCK_RING - 1)
        return vj_sclock_restart(info, live, w, epoch, tick);
    vj_sclock.tick = tick;

    /* a jump the audio producer has not moved from yet: show its frame now */
    if(epoch != vj_sclock.epoch && !busy &&
       (w == 0 || !vj_sclock_read(w - 1, &s) || s.epoch_after != epoch))
        return vj_sclock_restart(info, mapping, w, epoch, tick);

    /* the log may hold moves of another source, or a jump made between two
       moves: present from the first move after it */
    {
        int prev = vj_sclock.epoch;
        for(long long i = vj_sclock.index + 1; i < w; i++) {
            if(!vj_sclock_read(i, &s))
                return vj_sclock_restart(info, live, w, epoch, tick);
            if(s.id != vj_sclock.id || s.mode != vj_sclock.mode) {
                vj_sclock.index = i;
                jumped = 1;
            }
            else if(s.epoch_before != prev) {
                vj_sclock.index = i - 1;
                ticks = 1;
                jumped = 1;
            }
            prev = s.epoch_after;
        }
    }

    next = vj_sclock.index + ticks;
    if(next > w - 1)
        next = w - 1;
    slack = (w - 1) - next;
    if(slack > VJ_SCLOCK_LAG_MAX) {
        next = w - 2;
        slack = 1;
    }

    if(vj_sclock.trim_s < VJ_SCLOCK_TRIM_S)
        vj_sclock.trim_s = VJ_SCLOCK_TRIM_S;
    trim_len = (int)(vj_sclock.trim_s / (settings->spvf > 0.0 ? settings->spvf : 0.04) + 0.5);
    /* with frame repeat a frame spans its slices' moves; only whole frames
       are dropped */
    span = vj_sclock.slice_len > 1 ? vj_sclock.slice_len : 1;
    if(slack < vj_sclock.trim_min)
        vj_sclock.trim_min = (int)slack;
    if(++vj_sclock.trim_ticks >= trim_len) {
        if(vj_sclock.trim_min >= span)
            vj_sclock.trim_due = 2 * trim_len;
        vj_sclock.trim_ticks = 0;
        vj_sclock.trim_min = INT_MAX;
    }

    /* the spare move is dropped where the path jumps anyway (a loop edge, a
       ping-pong turn, a random jump), or when none came within two trim
       windows */
    if(vj_sclock.trim_due > 0 && next > vj_sclock.index && span > 1) {
        /* frame repeat: the slow motion shows every slice of the frames it
           shows, so the spare frame is dropped whole, at a frame boundary */
        int drop = (--vj_sclock.trim_due == 0);
        if(next + span <= w - 1 && vj_sclock_whole_frame(next, span)) {
            next += span;
            vj_sclock.trimmed = 1;
            vj_sclock.trim_due = 0;
        }
        else if(drop)
            vj_sclock.trim_due = 0;
    }
    else if(vj_sclock.trim_due > 0 && next > vj_sclock.index) {
        int drop = (--vj_sclock.trim_due == 0);
        if(next < w - 1) {
            vj_sclock_step_t a, b;
            if(!drop && vj_sclock_read(next, &a) && vj_sclock_read(next + 1, &b))
                drop = (b.frame - a.frame) != (a.frame - vj_sclock.frame);
            if(drop) {
                next++;
                vj_sclock.trimmed = 1;
                vj_sclock.trim_due = 0;
            }
        }
        else if(drop)
            vj_sclock.trim_due = 0;
    }

    if(next <= vj_sclock.index) {
        /* no new move: a stopped transport follows the cursor, a running one
           holds the presented frame until the audio producer moves */
        if(atomic_load_int(&settings->current_playback_speed) == 0) {
            if(live != vj_sclock.frame) {
                vj_sclock.frame = live;
                vj_sclock.phase_ok = 0;
                vj_audio_mux_note_transport(info);
            }
        }
        else if(ticks > 0) {
            vj_sclock.trim_due = 0;
            if(vj_sclock.trimmed) {
                vj_sclock.trimmed = 0;
                vj_sclock.trim_s *= 2.0;
                if(vj_sclock.trim_s > VJ_SCLOCK_TRIM_MAX_S)
                    vj_sclock.trim_s = VJ_SCLOCK_TRIM_MAX_S;
            }
        }
        return vj_sclock.frame;
    }

    if(!vj_sclock_read(next, &s))
        return vj_sclock_restart(info, live, w, epoch, tick);

    vj_sclock.phase_ok = !jumped && next == vj_sclock.index + 1;
    vj_sclock.index = next;
    vj_sclock.epoch = s.epoch_after;
    vj_sclock.frame = s.frame;
    vj_sclock.slice = s.slice;
    vj_sclock.slice_len = s.slice_len;
    vj_audio_mux_note_transport_at(info, s.reseat_seq, s.arm_seq,
                                   s.mux_tick, s.mux_edge_tick, s.mux_edge_frame);
    return s.frame;
}

/* the transport frame this render presents */
static long long vj_perform_transport_frame(veejay_t *info)
{
    if(vj_sclock.presenting)
        return vj_sclock.frame;
    return atomic_load_long_long(&info->settings->current_frame_num);
}

/*
 * The frame duplication (slow motion) phase of 'frame' of sample 'id' when
 * this render presents it from the sample clock: the audio producer's slice
 * of the move, 0 when the move does not follow the one presented before (the
 * blend restarts from this frame).  -1 when the clock does not drive it.
 */
static int vj_perform_sample_clock_dup_phase(int id, long long frame, int max_sfd)
{
    if(!vj_sclock.presenting || vj_sclock.mode != VJ_PLAYBACK_MODE_SAMPLE ||
       vj_sclock.id != id || vj_sclock.frame != frame ||
       vj_sclock.slice_len != max_sfd)
        return -1;
    if(!vj_sclock.phase_ok || vj_sclock.slice < 0 || vj_sclock.slice >= max_sfd)
        return 0;
    return vj_sclock.slice;
}

/* frame at which the FX chain of sample/stream 'id' is evaluated */
static long long vj_perform_fx_frame(veejay_t *info, int id, int mode)
{
    const long long n_frame = vj_perform_transport_frame(info);

    if(mode == VJ_PLAYBACK_MODE_SAMPLE)
        return sample_fx_frame(id, n_frame);
    if(mode == VJ_PLAYBACK_MODE_TAG)
        return vj_tag_fx_frame(id, n_frame);
    return n_frame;
}

/* advance the FX timeline transport of sample/stream 'id' by one video tick */
static long long vj_perform_fx_transport_tick(veejay_t *info, int id, int mode, long long sample_frame)
{
    video_playback_setup *settings = info->settings;
    vj_fx_transport_input_t in;
    vj_fx_transport_t *t = NULL;
    long long range_start = 0;
    long long range_end = 0;
    int speed = 0;

    if(mode == VJ_PLAYBACK_MODE_SAMPLE) {
        t = sample_get_fx_transport(id);
        if(!t || !sample_fx_transport_range(id, &range_start, &range_end))
            return sample_frame;
        speed = sample_get_speed(id);
    }
    else if(mode == VJ_PLAYBACK_MODE_TAG) {
        t = vj_tag_get_fx_transport(id);
        if(!t || !vj_tag_fx_transport_range(id, &range_start, &range_end))
            return sample_frame;
        speed = atomic_load_int(&settings->current_playback_speed);
    }
    else
        return sample_frame;

    memset(&in, 0, sizeof(in));
    in.sample_frame = sample_frame;
    in.range_start = range_start;
    in.range_end = range_end;
    in.master_tick = atomic_load_long_long(&settings->master_frame_num);
    in.sample_speed = speed;
    in.loop_edges = atomic_load_int(&settings->fx_loop_edges);

#ifdef HAVE_JACK
    if(t->mode == VJ_FX_TRANSPORT_BEAT_NUDGED ||
       (t->mode == VJ_FX_TRANSPORT_ELASTIC && t->nudge > 0)) {
        vj_audio_beat_snapshot_t snap;
        if(vj_audio_beat_get_snapshot(&settings->audio_beat, &snap)) {
            in.kick = snap.kick;
            in.snare = snap.snare;
            in.bass = snap.bass;
        }
    }
#endif

    return vj_fx_transport_tick(t, &in);
}

static void vj_perform_apply_first(veejay_t *info,performer_t *p, vjp_kf *todo_info,
    VJFrame **frames, sample_eff_chain *entry, int e , int c, long long n_frame, void *ptr, int playmode, int *alpha_a_valid, int *alpha_b_valid)
{
    int n_params = 0;
    int is_mixer = 0;
    int rgb = 0;
    int effect_id = -1;
    int e_flag = 0;
    void *fx_instance = NULL;
    int alpha_flags = vje_get_alpha_flags(e);

    if(entry == NULL || !vje_get_info( e, &is_mixer, &n_params, &rgb)) {
        return;
    }

    if(n_params > SAMPLE_MAX_PARAMETERS) {
        veejay_msg(VEEJAY_MSG_WARNING, "FX %d has more than %d parameters", e, SAMPLE_MAX_PARAMETERS);
        n_params = SAMPLE_MAX_PARAMETERS;
    }

    int args[SAMPLE_MAX_PARAMETERS];
    veejay_memset(args,0,sizeof(args));

    if( info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG )
    {
        if(!vj_tag_get_all_effect_args(entry, args, n_params, (int) n_frame))
            return;
    }
    else
    {
        if(!sample_get_all_effect_arg(entry, args, n_params, (int) n_frame))
            return;
    }

#ifdef HAVE_JACK
    if(info && info->settings)
    {
#ifdef _OPENMP
#pragma omp critical(vj_perform_audio_beat_auto_apply)
#endif
        {
            vj_audio_beat_auto_modulate_args(&info->settings->audio_beat,
                                             entry,
                                             e,
                                             args,
                                             n_params,
                                             n_frame);
        }
    }
#endif

    if(!vj_perform_alpha_prepare_effect(
            info->settings,
            frames,
            alpha_flags,
            alpha_a_valid,
            alpha_b_valid))
    {
        return;
    }

    VJFrame **apply_frames = frames;

    if( rgb ) {

        if(!vj_perform_format_changed_rgb(p, frames[0])) {
            return;
        }

        yuv_convert_and_scale_rgb( p->yuv2rgba_scaler, frames[0], p->rgba_frame[0] );
        if(is_mixer) {
            yuv_convert_and_scale_rgb( p->yuv2rgba_scaler, frames[1], p->rgba_frame[1] );
        }

        apply_frames = p->rgba_frame;
    }

    vjert_frame_begin();
    if(vjert_prepare_frame(entry, p->chain_id, c, apply_frames[0],
                           &effect_id, &e_flag, &fx_instance)) {
#ifdef _OPENMP
        const int n_threads = vje_advise_num_threads(apply_frames[0]->len);
#pragma omp parallel num_threads(n_threads) \
    shared(effect_id, e_flag, fx_instance, apply_frames, args)
        {
            vjert_apply_frame(effect_id, e_flag, fx_instance,
                              apply_frames, args);
        }
#else
        vjert_apply_frame(effect_id, e_flag, fx_instance, apply_frames, args);
#endif
    }
    vjert_frame_end();

    if( rgb ) {
        yuv_convert_and_scale_from_rgb( p->rgba2yuv_scaler, p->rgba_frame[0],frames[0] );
    }

    vj_perform_alpha_commit_effect(alpha_flags, alpha_a_valid);
}

static long vj_calc_next_sample_offset(
    sample_b_t *sb,
    int *advance_out
) {
    long start = sb->start;
    long end = sb->end;
    int speed = sb->speed;
    int loop_mode = sb->loopmode;

    const long len = (end - start) + 1;

    if (len <= 0) {
        *advance_out = 0;
        sb->offset = 0;
        return 0;
    }

    const long max_off = len - 1;
    int advance = 1;

    if(speed == 0) {
        long off = sb->offset;

        if(off < 0)
            off = 0;
        else if(off > max_off)
            off = max_off;

        *advance_out = 0;
        sb->offset = off;
        return off;
    }

    if (sb->direction_changed) {
        sb->cur_sfd = 0;
        sb->direction_changed = 0;
    }

    if (sb->max_sfd > 0) {
        sb->cur_sfd++;

        if (sb->cur_sfd < sb->max_sfd) {
            advance = 0;
        } else {
            sb->cur_sfd = 0;
            advance = 1;
        }
    }

    *advance_out = advance;

    long off = sb->offset;

    if (off < 0)
        off = 0;
    else if (off > max_off)
        off = max_off;

    if (advance && loop_mode == 3) {
        const unsigned long long seed =
            ((unsigned long long)(unsigned int)sb->sample_id << 32) ^
            (unsigned long long)(unsigned int)sb->sample_type ^
            (unsigned long long)(unsigned int)sb->direction;

        sb->random_state += 0x9e3779b97f4a7c15ULL;
        off = vj_frame_rand((long long)sb->random_state,
                            0,
                            max_off,
                            seed);

        sb->offset = off;
        return off;
    }

    if (advance) {
        const long step = llabs((long long)speed);

        off += step * sb->direction;

        if (off > max_off) {
            if (loop_mode == 2) {
                off = max_off;
                sb->direction = -1;
            } else if (loop_mode == 1) {
                off = 0;
            } else {
                off = max_off;
            }
        } else if (off < 0) {
            if (loop_mode == 2) {
                off = 0;
                sb->direction = +1;
            } else if (loop_mode == 1) {
                off = max_off;
            } else {
                off = 0;
            }
        }

        sb->offset = off;
    }

    return off;
}

long vj_calc_next_sub_audioframe(veejay_t *info, int b, audio_chain_entry_t *audio_entry) {
    sample_b_t sb = {0};

    sb.start = audio_entry->start;
    sb.end = audio_entry->end;
    sb.speed = audio_entry->speed;
    sb.sample_id = b;
    sb.offset = audio_entry->offset;
    sb.direction = (sb.speed < 0 ? -1: 1);
    sb.loopmode = audio_entry->loopmode;
    sb.cur_sfd = audio_entry->cur_sfd;
    sb.max_sfd = audio_entry->max_sfd;

    int advance = 0;
    long off = vj_calc_next_sample_offset(
        &sb,
        &advance
    );

    return sb.start + off;
}

long vj_calc_next_subframe(veejay_t *info, int b)
{
    performer_global_t *g = info->performer;
    performer_t *perf = g->A;
    sample_b_t *sb = &perf->sample_b;

    int sample_i[6];

    if(sample_get_long_info(b,&sample_i[0],&sample_i[1],&sample_i[2],&sample_i[3],&sample_i[4], &sample_i[5])!=0) return -1;

    const long start = sample_i[0];
    const long end   = sample_i[1];

    sb->offset  = atomic_load_long_long(&sb->offset);
    sb->cur_sfd = sample_i[4];
    sb->max_sfd = sample_i[5];
    sb->speed   = sample_i[3];
    sb->start   = start;
    sb->end     = end;
    sb->loopmode= sample_i[2];

    if (sb->direction == 0) {
        int dir = (sb->speed < 0) ? -1 : +1;
        sb->direction_changed = (dir != sb->direction);
        sb->direction = dir;
    }

    int advance = 0;

    long off = vj_calc_next_sample_offset(
        sb,
        &advance
    );

    atomic_store_long_long(&sb->offset, off);
    atomic_store_long_long(&sb->start, start);

    sample_set_framedups(b, sb->cur_sfd);

    return start + off;
}

#ifdef HAVE_JACK

static void slow_motion_update_turn_history(sample_b_t *posdata,
                                            const uint8_t *buf,
                                            int samples,
                                            int frame_bytes);


static int get_audio_frame_safe(
    veejay_t *info,
    editlist *el,
    long long frame,
    uint8_t *audio_buf,
    int pred_len,
    int frame_bytes,
    int speed
) {
    (void)speed;

    if (el == NULL || audio_buf == NULL || pred_len <= 0 || frame_bytes <= 0)
        return 0;

    int n_samples = vj_el_get_audio_frame(el, frame, audio_buf);

    if (n_samples <= 0) {
        veejay_memset(audio_buf, 0, pred_len * frame_bytes);
        if(info && info->settings) {
            atomic_add_fetch_old_long_long(&info->settings->audio_osd.prod_anomalies, 1);
            atomic_add_fetch_old_long_long(&info->settings->audio_osd.prod_write_zero, 1);
        }
        return pred_len;
    }

    if (n_samples < pred_len) {
        veejay_memset(audio_buf + ((size_t)n_samples * (size_t)frame_bytes), 0,
                      (pred_len - n_samples) * frame_bytes);
        if(info && info->settings) {
            atomic_add_fetch_old_long_long(&info->settings->audio_osd.prod_anomalies, 1);
            atomic_add_fetch_old_long_long(&info->settings->audio_osd.prod_write_short, 1);
        }
        return pred_len;
    }

    return n_samples;
}


static inline double slow_motion_sync_abs_pos(const editlist *el,
                                       const sample_b_t *posdata,
                                       long long source_frame,
                                       int pred_len,
                                       int slice_count,
                                       int cur_slice,
                                       int direction);
static inline int slow_motion_frame_len_exact(const editlist *el,
                                              long long frame,
                                              int pred_len);
static int slow_motion_fetch_scratch_context(veejay_t *info,
                                             editlist *el,
                                             sample_b_t *posdata,
                                             uint8_t *ctx,
                                             slow_scratch_ctx_map_t *map,
                                             int pred_len,
                                             int frame_bytes,
                                             int speed_int,
                                             double pos_a,
                                             double pos_b,
                                             double *ctx_abs_start_out,
                                             int *ctx_samples_out,
                                             long long *ctx_first_frame_out,
                                             long long *ctx_last_frame_out);
static double slow_motion_ctx_exact_to_actual_rel(const slow_scratch_ctx_map_t *map,
                                                  double abs_pos,
                                                  int ctx_samples);
static inline int16_t slow_motion_cubic_interp_s16(int p0, int p1, int p2, int p3, double t);

static inline void normal_ctx_sample_frame_s16(const uint8_t *ctx,
                                               int ctx_samples,
                                               double ctx_abs_start,
                                               const slow_scratch_ctx_map_t *ctx_map,
                                               double abs_pos,
                                               int frame_bytes,
                                               int16_t *dst,
                                               int dst_words)
{
    if (dst == NULL || dst_words <= 0)
        return;

    for (int c = 0; c < dst_words; c++)
        dst[c] = 0;

    if (ctx == NULL || ctx_samples <= 0 || frame_bytes <= 0 || (frame_bytes & 1))
        return;

    const int words = frame_bytes / 2;
    const int out_words = (dst_words < words) ? dst_words : words;
    const int max_index = ctx_samples - 1;
    const int16_t *in = (const int16_t*)ctx;

    double rel = (ctx_map != NULL && ctx_map->valid)
        ? slow_motion_ctx_exact_to_actual_rel(ctx_map, abs_pos, ctx_samples)
        : (abs_pos - ctx_abs_start);

    if (rel < 0.0)
        rel = 0.0;
    else if (rel > (double)max_index)
        rel = (double)max_index;

    int idx = (int)floor(rel);
    double frac = rel - (double)idx;
    if (idx < 0) {
        idx = 0;
        frac = 0.0;
    } else if (idx > max_index) {
        idx = max_index;
        frac = 0.0;
    }

    int i0 = idx - 1;
    int i1 = idx;
    int i2 = idx + 1;
    int i3 = idx + 2;
    if (i0 < 0) i0 = 0;
    if (i2 > max_index) i2 = max_index;
    if (i3 > max_index) i3 = max_index;

    const int b0 = i0 * words;
    const int b1 = i1 * words;
    const int b2 = i2 * words;
    const int b3 = i3 * words;

    for (int c = 0; c < out_words; c++) {
        dst[c] = slow_motion_cubic_interp_s16(
            in[b0 + c], in[b1 + c], in[b2 + c], in[b3 + c], frac);
    }
}


static inline double normal_turn_hermite_pos(double start_pos,
                                             double end_pos,
                                             double v0,
                                             double v1,
                                             int i,
                                             int turn_samples)
{
    if(turn_samples <= 1)
        return end_pos;

    const double T = (double)(turn_samples - 1);
    double t = (double)i / T;
    if(t < 0.0)
        t = 0.0;
    else if(t > 1.0)
        t = 1.0;

    const double t2 = t * t;
    const double t3 = t2 * t;
    const double h00 = (2.0 * t3) - (3.0 * t2) + 1.0;
    const double h10 = t3 - (2.0 * t2) + t;
    const double h01 = (-2.0 * t3) + (3.0 * t2);
    const double h11 = t3 - t2;

    return (h00 * start_pos) + (h10 * T * v0) +
           (h01 * end_pos)   + (h11 * T * v1);
}

static int normal_ctx_turn_candidate_cost_s16(const uint8_t *ctx,
                                              int ctx_samples,
                                              double ctx_abs_start,
                                              const slow_scratch_ctx_map_t *ctx_map,
                                              double base_pos,
                                              double start_pos,
                                              double v0,
                                              double v1,
                                              int turn_samples,
                                              int frame_bytes,
                                              const uint8_t *prev_prev_frame,
                                              const uint8_t *prev_frame,
                                              int *value_delta_out,
                                              int *slope_delta_out,
                                              int *step_max_out)
{
    if (value_delta_out != NULL)
        *value_delta_out = 0x3fffffff;
    if (slope_delta_out != NULL)
        *slope_delta_out = 0x3fffffff;
    if (step_max_out != NULL)
        *step_max_out = 0x3fffffff;

    if (ctx == NULL || prev_frame == NULL || ctx_samples <= 0 ||
        frame_bytes <= 0 || (frame_bytes & 1))
        return 0x3fffffff;

    if (turn_samples < 8)
        turn_samples = 8;

    const int words = frame_bytes / 2;
    const int local_words = (words > 8) ? 8 : words;
    const int preview = (turn_samples < 32) ? turn_samples : 32;
    const double end_pos = base_pos + (v1 * (double)(turn_samples - 1));
    const int16_t *prev = (const int16_t*)prev_frame;
    const int16_t *prev2 = (const int16_t*)prev_prev_frame;
    int16_t cur[8];
    int16_t last[8];
    int have_last = 0;
    int value_delta = 0;
    int slope_delta = 0;
    int step_max = 0;
    int cost;

    normal_ctx_sample_frame_s16(ctx, ctx_samples, ctx_abs_start, ctx_map,
                                start_pos, frame_bytes, cur, local_words);

    for (int c = 0; c < local_words; c++) {
        int d = (int)cur[c] - (int)prev[c];
        d = (d < 0) ? -d : d;
        if (d > value_delta)
            value_delta = d;
        last[c] = cur[c];
    }
    have_last = 1;

    for (int i = 1; i < preview; i++) {
        const double pos = normal_turn_hermite_pos(start_pos, end_pos, v0, v1,
                                                   i, turn_samples);
        normal_ctx_sample_frame_s16(ctx, ctx_samples, ctx_abs_start, ctx_map,
                                    pos, frame_bytes, cur, local_words);
        for (int c = 0; c < local_words; c++) {
            const int sample = (int)cur[c];
            if (have_last) {
                int st = sample - (int)last[c];
                st = (st < 0) ? -st : st;
                if (st > step_max)
                    step_max = st;
            }
            last[c] = cur[c];
        }
    }

    if (prev_prev_frame != NULL) {
        const double pos1 = normal_turn_hermite_pos(start_pos, end_pos, v0, v1,
                                                    1, turn_samples);
        normal_ctx_sample_frame_s16(ctx, ctx_samples, ctx_abs_start, ctx_map,
                                    pos1, frame_bytes, cur, local_words);
        for (int c = 0; c < local_words; c++) {
            int old_slope = (int)prev[c] - (int)prev2[c];
            int new_slope = (int)cur[c] - (int)prev[c];
            int sd = new_slope - old_slope;
            sd = (sd < 0) ? -sd : sd;
            if (sd > slope_delta)
                slope_delta = sd;
        }
    } else {
        slope_delta = step_max;
    }

    cost = (value_delta * 8) + (slope_delta * 12) + (step_max * 18);
    if (value_delta > 4096)
        cost += (value_delta - 4096) * 48;
    if (slope_delta > 8192)
        cost += (slope_delta - 8192) * 24;
    if (step_max > 768)
        cost += (step_max - 768) * 64;

    if (value_delta_out != NULL)
        *value_delta_out = value_delta;
    if (slope_delta_out != NULL)
        *slope_delta_out = slope_delta;
    if (step_max_out != NULL)
        *step_max_out = step_max;

    return cost;
}

static int perform_normal_turn_render_s16(uint8_t *dst,
                                          int dst_samples,
                                          const uint8_t *ctx,
                                          int ctx_samples,
                                          double ctx_abs_start,
                                          const slow_scratch_ctx_map_t *ctx_map,
                                          double base_pos,
                                          double start_pos,
                                          double v0,
                                          double v1,
                                          int turn_samples,
                                          int frame_bytes,
                                          int *step_max_out,
                                          int *step_avg_out)
{
    if (step_max_out != NULL)
        *step_max_out = 0;
    if (step_avg_out != NULL)
        *step_avg_out = 0;

    if (dst == NULL || ctx == NULL || dst_samples <= 0 || ctx_samples <= 0 ||
        frame_bytes <= 0 || (frame_bytes & 1))
        return 0;

    if (turn_samples < 8)
        turn_samples = 8;
    if (turn_samples > dst_samples)
        turn_samples = dst_samples;

    const int words = frame_bytes / 2;
    const int local_words = (words > 8) ? 8 : words;
    const double end_pos = base_pos + (v1 * (double)(turn_samples - 1));
    int16_t *out = (int16_t*)dst;
    int16_t sample_words[8];
    int16_t prev_words[8];
    int prev_valid = 0;
    int step_peak = 0;
    int64_t step_sum = 0;
    int step_n = 0;

    for (int i = 0; i < dst_samples; i++) {
        const int bo = i * words;
        int frame_step = 0;
        double pos;

        if (i < turn_samples)
            pos = normal_turn_hermite_pos(start_pos, end_pos, v0, v1,
                                          i, turn_samples);
        else
            pos = base_pos + (v1 * (double)i);

        if (words <= 8) {
            normal_ctx_sample_frame_s16(ctx, ctx_samples, ctx_abs_start, ctx_map,
                                        pos, frame_bytes, sample_words, words);
            for (int c = 0; c < words; c++) {
                out[bo + c] = sample_words[c];
                if (prev_valid) {
                    int d = (int)sample_words[c] - (int)prev_words[c];
                    d = (d < 0) ? -d : d;
                    if (d > frame_step)
                        frame_step = d;
                }
                prev_words[c] = sample_words[c];
            }
        } else {
            for (int c = 0; c < words; c++) {
                int16_t one[1];
                normal_ctx_sample_frame_s16(ctx, ctx_samples, ctx_abs_start, ctx_map,
                                            pos, frame_bytes, one, 1);
                out[bo + c] = one[0];
            }
            normal_ctx_sample_frame_s16(ctx, ctx_samples, ctx_abs_start, ctx_map,
                                        pos, frame_bytes, sample_words, local_words);
            for (int c = 0; c < local_words; c++) {
                if (prev_valid) {
                    int d = (int)sample_words[c] - (int)prev_words[c];
                    d = (d < 0) ? -d : d;
                    if (d > frame_step)
                        frame_step = d;
                }
                prev_words[c] = sample_words[c];
            }
        }

        if (prev_valid) {
            if (frame_step > step_peak)
                step_peak = frame_step;
            step_sum += frame_step;
            step_n++;
        }
        prev_valid = 1;
    }

    if (step_max_out != NULL)
        *step_max_out = step_peak;
    if (step_avg_out != NULL)
        *step_avg_out = (step_n > 0) ? (int)(step_sum / step_n) : 0;

    return dst_samples;
}

static int perform_normal_direction_turn(veejay_t *info,
                                         editlist *el,
                                         performer_t *p,
                                         uint8_t *audio_buf,
                                         uint8_t *ctx_buf,
                                         int pred_len,
                                         int frame_bytes,
                                         long long cur_frame,
                                         sample_b_t *sample_ptr,
                                         int cur_dir,
                                         int last_dir,
                                         int pending_edge)
{
    if (el == NULL || p == NULL || audio_buf == NULL ||
        ctx_buf == NULL || sample_ptr == NULL || pred_len <= 0 || frame_bytes <= 0 ||
        cur_dir == 0 || last_dir == 0 || cur_dir == last_dir)
        return 0;

    int out_samples = slow_motion_frame_len_exact(el, cur_frame, pred_len);
    if (out_samples <= 0)
        out_samples = pred_len;
    if (out_samples > pred_len + 64)
        out_samples = pred_len + 64;

    const double base_pos = slow_motion_sync_abs_pos(el, sample_ptr, cur_frame,
                                                     pred_len, 1, 0, cur_dir);
    int turn_speed = abs(sample_ptr->speed);
    if (turn_speed < 1)
        turn_speed = 1;
    if (turn_speed > 4)
        turn_speed = 4;
    const double v0 = (double)(last_dir * turn_speed);
    const double v1 = (double)(cur_dir * turn_speed);
    int phase_radius = 768 * turn_speed;
    if (phase_radius > 3072)
        phase_radius = 3072;

    int turn_samples = 96;
    if (turn_samples > out_samples)
        turn_samples = out_samples;
    if (turn_samples < 16)
        turn_samples = (out_samples < 16) ? out_samples : 16;

    const double direct_end = base_pos + (v1 * (double)((out_samples > 1) ? (out_samples - 1) : 0));
    const double turn_end = base_pos + (v1 * (double)((turn_samples > 1) ? (turn_samples - 1) : 0));
    const double turn_overshoot = base_pos + (v0 * (double)turn_samples);

    double minp = base_pos - (double)phase_radius;
    double maxp = base_pos + (double)phase_radius;
    if (direct_end < minp) minp = direct_end;
    if (direct_end > maxp) maxp = direct_end;
    if (turn_end < minp) minp = turn_end;
    if (turn_end > maxp) maxp = turn_end;
    if (turn_overshoot < minp) minp = turn_overshoot;
    if (turn_overshoot > maxp) maxp = turn_overshoot;

    double ctx_abs_start = 0.0;
    int ctx_samples = 0;
    long long ctx_first = 0;
    long long ctx_last = 0;
    slow_scratch_ctx_map_t ctx_map;
    veejay_memset(&ctx_map, 0, sizeof(ctx_map));

    int got_ctx = slow_motion_fetch_scratch_context(info, el, sample_ptr,
                                                    ctx_buf, &ctx_map,
                                                    pred_len, frame_bytes,
                                                    cur_dir, minp, maxp,
                                                    &ctx_abs_start,
                                                    &ctx_samples,
                                                    &ctx_first,
                                                    &ctx_last);
    if (got_ctx <= 0)
        return 0;

    int phase_shift = 0;
    int phase_delta = -1;
    int phase_slope = -1;
    int phase_step = -1;
    if (sample_ptr->audio_diag_valid &&
        sample_ptr->audio_diag_frame_bytes == frame_bytes) {
        int best_cost = 0x3fffffff;
        int best_off = 0;
        int best_delta = 0x3fffffff;
        int best_slope = 0x3fffffff;
        int best_step = 0x3fffffff;

        for (int off = -phase_radius; off <= phase_radius; off += 16) {
            int d = 0, sd = 0, st = 0;
            int cost = normal_ctx_turn_candidate_cost_s16(ctx_buf, ctx_samples,
                                                          ctx_abs_start, &ctx_map,
                                                          base_pos, base_pos + (double)off,
                                                          v0, v1, turn_samples,
                                                          frame_bytes,
                                                          sample_ptr->audio_diag_prev_frame,
                                                          sample_ptr->audio_diag_last_frame,
                                                          &d, &sd, &st);
            cost += ((off < 0 ? -off : off) * 1);
            if (cost < best_cost) {
                best_cost = cost;
                best_off = off;
                best_delta = d;
                best_slope = sd;
                best_step = st;
            }
        }

        int fine_lo = best_off - 8;
        int fine_hi = best_off + 8;
        if (fine_lo < -phase_radius) fine_lo = -phase_radius;
        if (fine_hi >  phase_radius) fine_hi =  phase_radius;

        for (int off = fine_lo; off <= fine_hi; off++) {
            int d = 0, sd = 0, st = 0;
            int cost = normal_ctx_turn_candidate_cost_s16(ctx_buf, ctx_samples,
                                                          ctx_abs_start, &ctx_map,
                                                          base_pos, base_pos + (double)off,
                                                          v0, v1, turn_samples,
                                                          frame_bytes,
                                                          sample_ptr->audio_diag_prev_frame,
                                                          sample_ptr->audio_diag_last_frame,
                                                          &d, &sd, &st);
            cost += ((off < 0 ? -off : off) * 1);
            if (cost < best_cost) {
                best_cost = cost;
                best_off = off;
                best_delta = d;
                best_slope = sd;
                best_step = st;
            }
        }

        phase_shift = best_off;
        phase_delta = best_delta;
        phase_slope = best_slope;
        phase_step = best_step;
    }

    const int unsafe_step_limit = (turn_speed > 1) ? 1024 : 768;
    const int unsafe_slope_limit = (turn_speed > 1) ? 14000 : 12000;
    if (phase_delta > 4096 || phase_slope > unsafe_slope_limit || phase_step > unsafe_step_limit) {


        return 0;
    }

    int abs_shift = (phase_shift < 0) ? -phase_shift : phase_shift;
    if (phase_delta > 2500 || phase_slope > 8000 || phase_step > 512)
        turn_samples = 128;
    else if (abs_shift > 384)
        turn_samples = 160;
    else if (abs_shift > 192)
        turn_samples = 144;
    else if (abs_shift > 64)
        turn_samples = 112;

    if (turn_samples > out_samples)
        turn_samples = out_samples;

    const double start_pos = base_pos + (double)phase_shift;

    int copied = perform_normal_turn_render_s16(audio_buf, out_samples,
                                                ctx_buf, ctx_samples,
                                                ctx_abs_start, &ctx_map,
                                                base_pos, start_pos, v0, v1,
                                                turn_samples,
                                                frame_bytes,
                                                NULL, NULL);
    if (copied <= 0)
        return 0;

    const int declick_path = (turn_speed > 1) ? AUDIO_PATH_FAST : AUDIO_PATH_DIRECT;
    vj_audio_declick_apply(p, audio_buf, copied, frame_bytes,
                           declick_path, sample_ptr->speed, cur_dir,
                           AUDIO_EDGE_DIRECTION, 1);

    sample_ptr->scratch_initialized = 0;
    sample_ptr->scratch_pos = 0.0;
    sample_ptr->scratch_vel = 0.0;
    sample_ptr->scratch_target_vel = 0.0;
    sample_ptr->scratch_last_dir = 0;
    sample_ptr->scratch_last_sfd = 0;
    sample_ptr->scratch_ramp_left = 0;
    sample_ptr->scratch_sync_bias = 0.0;
    sample_ptr->scratch_sync_hold_blocks = 0;
    sample_ptr->scratch_stable_blocks = 0;

    return copied;
}

static int perform_normal_playback(
    veejay_t *info,
    editlist *el,
    performer_t *p,
    uint8_t *audio_buf,
    uint8_t *temporary_buffer,
    int pred_len,
    int sample_size,
    long long cur_frame,
    sample_b_t *sample_ptr
) {
    if (el == NULL || p == NULL || audio_buf == NULL || temporary_buffer == NULL ||
        sample_ptr == NULL || pred_len <= 0 || sample_size <= 0)
        return 0;

    const int speed = sample_ptr->speed;
    const int frame_bytes = sample_size;
    const int abs_speed = abs(speed);
    const int cur_dir = (speed > 0) ? 1 : ((speed < 0) ? -1 : 0);
    audio_edge_t *edge = p->audio_edge;

    int pending_edge = AUDIO_EDGE_NONE;
    int last_dir = 0;

    if (edge != NULL) {
        pending_edge = atomic_load_int(&edge->pending_edge);
        last_dir = atomic_load_int(&edge->last_direction);
    }

    if (pending_edge == AUDIO_EDGE_SILENCE && cur_dir != 0)
        pending_edge = AUDIO_EDGE_JUMP;

    const int direction_flipped =
        (last_dir != 0 && cur_dir != 0 && last_dir != cur_dir);


    if (speed == 0 || pending_edge == AUDIO_EDGE_SILENCE) {
        veejay_memset(audio_buf, 0, pred_len * frame_bytes);

        vj_audio_declick_apply(p, audio_buf, pred_len, frame_bytes,
                            AUDIO_PATH_SILENCE, 0, 0,
                            pending_edge, direction_flipped);

        vj_perform_clear_audio_edges(info, edge, 0);
        sample_ptr->direction_changed = 0;
        sample_ptr->prev_n_samples = pred_len;
        return pred_len;
    }

    if (abs_speed <= 1) {
        if (vj_audio_edge_is_hard(pending_edge) && p->audio_scratcher != NULL)
            vj_scratch_reset(p->audio_scratcher);

        const int stale_direction_edge =
            (pending_edge == AUDIO_EDGE_DIRECTION && !direction_flipped);
        const int effective_edge = stale_direction_edge ? AUDIO_EDGE_NONE : pending_edge;
        const int normal_turn = direction_flipped &&
            (pending_edge == AUDIO_EDGE_NONE || pending_edge == AUDIO_EDGE_DIRECTION);

        int n_samples = 0;
        int guarded_turn_skipped = 0;
        if (normal_turn) {
            n_samples = perform_normal_direction_turn(info, el, p,
                                                      audio_buf,
                                                      temporary_buffer,
                                                      pred_len,
                                                      frame_bytes,
                                                      cur_frame,
                                                      sample_ptr,
                                                      cur_dir,
                                                      last_dir,
                                                      pending_edge);
            guarded_turn_skipped = (n_samples <= 0);
        }

        if (n_samples <= 0) {
            n_samples = get_audio_frame_safe(info, el, cur_frame,
                                             audio_buf, pred_len,
                                             frame_bytes, speed);

            if (speed < 0)
                vj_audio_reverse_buffer(audio_buf, n_samples, frame_bytes);

            if (guarded_turn_skipped) {
                vj_audio_declick_apply(p, audio_buf, n_samples, frame_bytes,
                                       AUDIO_PATH_DIRECT, speed, cur_dir,
                                       AUDIO_EDGE_DIRECTION, 1);


            } else {
                vj_audio_declick_apply(p, audio_buf, n_samples, frame_bytes,
                                    AUDIO_PATH_DIRECT, speed, cur_dir,
                                    effective_edge, 0);
            }
        }

        slow_motion_update_turn_history(sample_ptr, audio_buf, n_samples, frame_bytes);

        if (sample_ptr->audio_diag_valid &&
            sample_ptr->audio_diag_frame_bytes == frame_bytes) {
            vj_audio_copy_last_frame(sample_ptr->audio_diag_prev_frame,
                                     (int)sizeof(sample_ptr->audio_diag_prev_frame),
                                     sample_ptr->audio_diag_last_frame, 1, frame_bytes);
        } else {
            veejay_memset(sample_ptr->audio_diag_prev_frame, 0,
                          sizeof(sample_ptr->audio_diag_prev_frame));
        }

        vj_audio_copy_last_frame(sample_ptr->audio_diag_last_frame,
                                 (int)sizeof(sample_ptr->audio_diag_last_frame),
                                 audio_buf, n_samples, frame_bytes);
        sample_ptr->audio_diag_valid = 1;
        sample_ptr->audio_diag_frame_bytes = frame_bytes;

        vj_perform_clear_audio_edges(info, edge, cur_dir);

        sample_ptr->direction_changed = 0;
        sample_ptr->prev_n_samples = n_samples;
        return n_samples;
    }

    if (vj_audio_edge_is_hard(pending_edge) && p->audio_scratcher != NULL)
        vj_scratch_reset(p->audio_scratcher);

    int n_frames = abs_speed;
    n_frames = (n_frames >= MAX_SPEED) ? (MAX_SPEED - 1) : n_frames;
    n_frames = (n_frames < 1) ? 1 : n_frames;

    const int fast_turn = direction_flipped &&
        (pending_edge == AUDIO_EDGE_NONE || pending_edge == AUDIO_EDGE_DIRECTION);

    if (fast_turn) {
        int turn_out = perform_normal_direction_turn(info, el, p,
                                                     audio_buf,
                                                     temporary_buffer,
                                                     pred_len,
                                                     frame_bytes,
                                                     cur_frame,
                                                     sample_ptr,
                                                     cur_dir,
                                                     last_dir,
                                                     pending_edge);
        if (turn_out > 0) {
            slow_motion_update_turn_history(sample_ptr, audio_buf, turn_out, frame_bytes);
            if (sample_ptr->audio_diag_valid &&
                sample_ptr->audio_diag_frame_bytes == frame_bytes) {
                vj_audio_copy_last_frame(sample_ptr->audio_diag_prev_frame,
                                         (int)sizeof(sample_ptr->audio_diag_prev_frame),
                                         sample_ptr->audio_diag_last_frame, 1, frame_bytes);
            } else {
                veejay_memset(sample_ptr->audio_diag_prev_frame, 0,
                              sizeof(sample_ptr->audio_diag_prev_frame));
            }
            vj_audio_copy_last_frame(sample_ptr->audio_diag_last_frame,
                                     (int)sizeof(sample_ptr->audio_diag_last_frame),
                                     audio_buf, turn_out, frame_bytes);
            sample_ptr->audio_diag_valid = 1;
            sample_ptr->audio_diag_frame_bytes = frame_bytes;
            vj_perform_clear_audio_edges(info, edge, cur_dir);
            sample_ptr->direction_changed = 0;
            sample_ptr->prev_n_samples = turn_out;
            return turn_out;
        }


    }

    uint8_t *tmp_ptr = temporary_buffer;
    int total_input_samples = 0;

    for (int i = 0; i < n_frames; i++) {
        long long f = (speed < 0)
            ? (cur_frame - (long long)(n_frames - 1 - i))
            : (cur_frame + (long long)i);

        int got = get_audio_frame_safe(info, el, f, tmp_ptr,
                                       pred_len, frame_bytes, speed);

        total_input_samples += got;
        tmp_ptr += (size_t)got * (size_t)frame_bytes;
    }

    int out = vj_audio_resample_block_s16(
        audio_buf,
        pred_len,
        temporary_buffer,
        total_input_samples,
        (double)speed,
        frame_bytes
    );

    if (fast_turn) {
        vj_audio_declick_apply(p, audio_buf, out, frame_bytes,
                               AUDIO_PATH_FAST, speed, cur_dir,
                               AUDIO_EDGE_DIRECTION, 1);
    } else {
        vj_audio_declick_apply(p, audio_buf, out, frame_bytes,
                               AUDIO_PATH_FAST, speed, cur_dir,
                               pending_edge, direction_flipped);
    }

    slow_motion_update_turn_history(sample_ptr, audio_buf, out, frame_bytes);
    if (sample_ptr->audio_diag_valid &&
        sample_ptr->audio_diag_frame_bytes == frame_bytes) {
        vj_audio_copy_last_frame(sample_ptr->audio_diag_prev_frame,
                                 (int)sizeof(sample_ptr->audio_diag_prev_frame),
                                 sample_ptr->audio_diag_last_frame, 1, frame_bytes);
    } else {
        veejay_memset(sample_ptr->audio_diag_prev_frame, 0,
                      sizeof(sample_ptr->audio_diag_prev_frame));
    }
    vj_audio_copy_last_frame(sample_ptr->audio_diag_last_frame,
                             (int)sizeof(sample_ptr->audio_diag_last_frame),
                             audio_buf, out, frame_bytes);
    sample_ptr->audio_diag_valid = 1;
    sample_ptr->audio_diag_frame_bytes = frame_bytes;

    vj_perform_clear_audio_edges(info, edge, cur_dir);

    sample_ptr->direction_changed = 0;
    sample_ptr->prev_n_samples = out;
    return out;
}

static int slow_motion_turn_history_capacity(int frame_bytes)
{
    if (frame_bytes <= 0)
        return 0;

    int cap = AUDIO_TURN_HISTORY_BYTES / frame_bytes;
    if (cap < 0)
        cap = 0;
    if (cap > 1024)
        cap = 1024;
    return cap;
}

static void slow_motion_clear_turn_history(sample_b_t *posdata)
{
    if (posdata == NULL)
        return;

    posdata->audio_turn_history_samples = 0;
    posdata->audio_turn_history_frame_bytes = 0;
}

static void slow_motion_update_turn_history(sample_b_t *posdata,
                                            const uint8_t *buf,
                                            int samples,
                                            int frame_bytes)
{
    if (posdata == NULL || buf == NULL || samples <= 0 || frame_bytes <= 0)
        return;

    const int cap = slow_motion_turn_history_capacity(frame_bytes);
    if (cap <= 0)
        return;

    if (posdata->audio_turn_history_frame_bytes != frame_bytes) {
        posdata->audio_turn_history_samples = 0;
        posdata->audio_turn_history_frame_bytes = frame_bytes;
    }

    int keep_from_new = samples;
    if (keep_from_new > cap)
        keep_from_new = cap;

    const uint8_t *src = buf + ((size_t)(samples - keep_from_new) * (size_t)frame_bytes);

    if (keep_from_new >= cap) {
        veejay_memcpy(posdata->audio_turn_history, src,
                      (size_t)cap * (size_t)frame_bytes);
        posdata->audio_turn_history_samples = cap;
        return;
    }

    int old_keep = posdata->audio_turn_history_samples;
    if (old_keep < 0)
        old_keep = 0;
    if (old_keep > cap)
        old_keep = cap;

    if (old_keep + keep_from_new > cap)
        old_keep = cap - keep_from_new;

    if (old_keep > 0) {
        memmove(posdata->audio_turn_history,
                posdata->audio_turn_history +
                    ((size_t)(posdata->audio_turn_history_samples - old_keep) * (size_t)frame_bytes),
                (size_t)old_keep * (size_t)frame_bytes);
    }

    veejay_memcpy(posdata->audio_turn_history + ((size_t)old_keep * (size_t)frame_bytes),
                  src,
                  (size_t)keep_from_new * (size_t)frame_bytes);
    posdata->audio_turn_history_samples = old_keep + keep_from_new;
    posdata->audio_turn_history_frame_bytes = frame_bytes;
}

static inline double slow_motion_clampd(double v, double lo, double hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline double slow_motion_exact_samples_per_frame(const editlist *el, int pred_len)
{
    if (el == NULL || el->audio_rate <= 0 || el->video_fps <= 0.0)
        return (double)((pred_len > 0) ? pred_len : 1);

    return (double)el->audio_rate / (double)el->video_fps;
}

static inline double slow_motion_frame_abs_start_exact(const editlist *el,
                                                       long long frame,
                                                       int pred_len)
{
    if (frame <= 0)
        return 0.0;

    const double spf = slow_motion_exact_samples_per_frame(el, pred_len);
    return floor(((double)frame * spf) + 1.0e-9);
}

static inline int slow_motion_frame_len_exact(const editlist *el,
                                              long long frame,
                                              int pred_len)
{
    const double a = slow_motion_frame_abs_start_exact(el, frame, pred_len);
    const double b = slow_motion_frame_abs_start_exact(el, frame + 1, pred_len);
    int n = (int)(b - a);

    if (n <= 0)
        n = (pred_len > 0) ? pred_len : 1;
    return n;
}

static inline long long slow_motion_frame_for_abs_pos_exact(const editlist *el,
                                                            double pos,
                                                            int pred_len)
{
    if (pos <= 0.0)
        return 0;

    const double spf = slow_motion_exact_samples_per_frame(el, pred_len);
    if (spf <= 0.0)
        return (long long)floor(pos / (double)((pred_len > 0) ? pred_len : 1));

    long long f = (long long)floor(pos / spf);
    if (f < 0)
        f = 0;
    return f;
}

static inline int slow_motion_has_valid_frame_bounds(const sample_b_t *posdata)
{
    return (posdata != NULL && posdata->end > posdata->start);
}

static inline int16_t slow_motion_cubic_interp_s16(int p0, int p1, int p2, int p3, double t)
{
    double t2 = t * t;
    double t3 = t2 * t;
    double y = 0.5 * ((2.0 * (double)p1) +
        ((double)(-p0 + p2) * t) +
        ((double)(2 * p0 - 5 * p1 + 4 * p2 - p3) * t2) +
        ((double)(-p0 + 3 * p1 - 3 * p2 + p3) * t3));

    int yi = (int)((y >= 0.0) ? (y + 0.5) : (y - 0.5));
    if (yi > 32767)
        yi = 32767;
    else if (yi < -32768)
        yi = -32768;
    return (int16_t)yi;
}

static void slow_motion_clear_scratch_head(sample_b_t *posdata)
{
    if (posdata == NULL)
        return;

    posdata->scratch_initialized = 0;
    posdata->scratch_pos = 0.0;
    posdata->scratch_vel = 0.0;
    posdata->scratch_target_vel = 0.0;
    posdata->scratch_last_sync_pos = 0.0;
    posdata->scratch_last_sync_error = 0.0;
    posdata->scratch_sync_bias = 0.0;
    posdata->scratch_sync_hold_blocks = 0;
    posdata->scratch_stable_blocks = 0;
    posdata->scratch_last_dir = 0;
    posdata->scratch_last_sfd = 0;
    posdata->scratch_ramp_left = 0;
    posdata->scratch_last_reset = 0;
}

static double slow_motion_sync_abs_pos(const editlist *el,
                                       const sample_b_t *posdata,
                                       long long source_frame,
                                       int pred_len,
                                       int slice_count,
                                       int cur_slice,
                                       int direction)
{
    if (pred_len <= 0)
        return 0.0;

    if (slice_count <= 1)
        slice_count = 1;
    cur_slice = vj_audio_clampi(cur_slice, 0, slice_count - 1);

    const double frame_start = slow_motion_frame_abs_start_exact(el, source_frame, pred_len);
    const int frame_samples = slow_motion_frame_len_exact(el, source_frame, pred_len);
    const double slice_phase = ((double)cur_slice * (double)frame_samples) / (double)slice_count;

    double p = (direction >= 0)
        ? (frame_start + slice_phase)
        : (frame_start + (double)(frame_samples - 1) - slice_phase);

    if (slow_motion_has_valid_frame_bounds(posdata)) {
        const double lo = slow_motion_frame_abs_start_exact(el, posdata->start, pred_len);
        const double hi = slow_motion_frame_abs_start_exact(el, posdata->end + 1, pred_len) - 1.0;
        p = slow_motion_clampd(p, lo, hi);
    }

    return p;
}

static int slow_motion_fetch_scratch_context(veejay_t *info,
                                             editlist *el,
                                             sample_b_t *posdata,
                                             uint8_t *ctx,
                                             slow_scratch_ctx_map_t *map,
                                             int pred_len,
                                             int frame_bytes,
                                             int speed_int,
                                             double pos_a,
                                             double pos_b,
                                             double *ctx_abs_start_out,
                                             int *ctx_samples_out,
                                             long long *ctx_first_frame_out,
                                             long long *ctx_last_frame_out)
{
    if (ctx_abs_start_out != NULL)
        *ctx_abs_start_out = 0.0;
    if (ctx_samples_out != NULL)
        *ctx_samples_out = 0;
    if (ctx_first_frame_out != NULL)
        *ctx_first_frame_out = 0;
    if (ctx_last_frame_out != NULL)
        *ctx_last_frame_out = 0;

    if (map != NULL)
        veejay_memset(map, 0, sizeof(*map));

    if (el == NULL || posdata == NULL || ctx == NULL ||
        pred_len <= 0 || frame_bytes <= 0)
        return 0;

    double minp = (pos_a < pos_b) ? pos_a : pos_b;
    double maxp = (pos_a > pos_b) ? pos_a : pos_b;

    long long first = slow_motion_frame_for_abs_pos_exact(el, minp, pred_len) - 3;
    long long last  = slow_motion_frame_for_abs_pos_exact(el, maxp, pred_len) + 3;

    if (slow_motion_has_valid_frame_bounds(posdata)) {
        if (first < posdata->start)
            first = posdata->start;
        if (last > posdata->end)
            last = posdata->end;
    }

    if (first < 0)
        first = 0;
    if (last < first)
        last = first;

    const int max_frames = SLOW_SCRATCH_MAX_CTX_FRAMES;
    if ((last - first + 1) > max_frames) {
        long long center = slow_motion_frame_for_abs_pos_exact(el, (pos_a + pos_b) * 0.5, pred_len);
        first = center - (max_frames / 2);
        last = first + max_frames - 1;
        if (first < 0) {
            first = 0;
            last = first + max_frames - 1;
        }
        if (slow_motion_has_valid_frame_bounds(posdata)) {
            if (first < posdata->start) {
                first = posdata->start;
                last = first + max_frames - 1;
            }
            if (last > posdata->end) {
                last = posdata->end;
                first = last - max_frames + 1;
                if (first < posdata->start)
                    first = posdata->start;
            }
        }
    }

    const int frames = (int)(last - first + 1);
    if (frames <= 0)
        return 0;

    const int scratch_capacity_samples = (512 * 1024) / frame_bytes;
    const int slot_capacity = pred_len + 64;
    const int context_capacity_samples = frames * slot_capacity;

    if (context_capacity_samples > scratch_capacity_samples) {


        return 0;
    }

    uint8_t *dst = ctx;
    int total_samples = 0;
    int min_got = 0;
    int max_got = 0;
    int over_frames = 0;

    for (int i = 0; i < frames; i++) {
        long long f = first + (long long)i;

        veejay_memset(dst, 0, (size_t)slot_capacity * (size_t)frame_bytes);

        int got = get_audio_frame_safe(info, el, f, dst, pred_len, frame_bytes, speed_int);
        if (got < 0)
            got = 0;

        if (got > slot_capacity) {
            got = slot_capacity;
            over_frames++;
        }

        if (map != NULL && i < SLOW_SCRATCH_MAX_CTX_FRAMES) {
            map->frame_len[i] = got;
            map->frame_off[i] = total_samples;
            map->exact_start[i] = slow_motion_frame_abs_start_exact(el, f, pred_len);
            map->exact_len[i] = (double)slow_motion_frame_len_exact(el, f, pred_len);
            if (map->exact_len[i] <= 0.0)
                map->exact_len[i] = (double)((got > 0) ? got : pred_len);
        }

        if (i == 0 || got < min_got)
            min_got = got;
        if (i == 0 || got > max_got)
            max_got = got;

        dst += (size_t)got * (size_t)frame_bytes;
        total_samples += got;
    }

    const double exact_start = slow_motion_frame_abs_start_exact(el, first, pred_len);

    if (map != NULL) {
        map->valid = 1;
        map->frames = frames;
        map->first_frame = first;
        map->last_frame = last;
    }


    if (ctx_abs_start_out != NULL)
        *ctx_abs_start_out = exact_start;
    if (ctx_samples_out != NULL)
        *ctx_samples_out = total_samples;
    if (ctx_first_frame_out != NULL)
        *ctx_first_frame_out = first;
    if (ctx_last_frame_out != NULL)
        *ctx_last_frame_out = last;

    return total_samples;
}

static double slow_motion_ctx_exact_to_actual_rel(const slow_scratch_ctx_map_t *map,
                                                  double abs_pos,
                                                  int ctx_samples)
{
    if (map == NULL || !map->valid || map->frames <= 0 || ctx_samples <= 0)
        return abs_pos;

    int best = -1;
    for (int i = 0; i < map->frames && i < SLOW_SCRATCH_MAX_CTX_FRAMES; i++) {
        const double a = map->exact_start[i];
        const double b = a + map->exact_len[i];
        if (abs_pos >= a && abs_pos < b) {
            best = i;
            break;
        }
    }

    if (best < 0) {
        if (abs_pos < map->exact_start[0])
            return 0.0;
        best = map->frames - 1;
        if (best >= SLOW_SCRATCH_MAX_CTX_FRAMES)
            best = SLOW_SCRATCH_MAX_CTX_FRAMES - 1;
    }

    const double exact_len = (map->exact_len[best] > 0.0) ? map->exact_len[best] : 1.0;
    double phase = (abs_pos - map->exact_start[best]) / exact_len;
    phase = slow_motion_clampd(phase, 0.0, 0.999999);

    int got = map->frame_len[best];
    if (got <= 0)
        got = 1;

    double rel = (double)map->frame_off[best] + phase * (double)got;
    if (rel < 0.0)
        rel = 0.0;
    else if (rel > (double)(ctx_samples - 1))
        rel = (double)(ctx_samples - 1);
    return rel;
}

static int slow_motion_render_scratch_head_s16(uint8_t *dst,
                                               int dst_samples,
                                               const uint8_t *ctx,
                                               int ctx_samples,
                                               double ctx_abs_start,
                                               const slow_scratch_ctx_map_t *ctx_map,
                                               sample_b_t *posdata,
                                               double target_vel,
                                               double sync_start_pos,
                                               int frame_bytes,
                                               int pred_len,
                                               int edge_transition,
                                               int *step_max_out,
                                               int *step_avg_out,
                                               double *pos_start_out,
                                               double *pos_end_out,
                                               double *vel_start_out,
                                               double *vel_end_out)
{
    if (step_max_out != NULL)
        *step_max_out = 0;
    if (step_avg_out != NULL)
        *step_avg_out = 0;
    if (pos_start_out != NULL)
        *pos_start_out = (posdata != NULL) ? posdata->scratch_pos : 0.0;
    if (pos_end_out != NULL)
        *pos_end_out = (posdata != NULL) ? posdata->scratch_pos : 0.0;
    if (vel_start_out != NULL)
        *vel_start_out = (posdata != NULL) ? posdata->scratch_vel : 0.0;
    if (vel_end_out != NULL)
        *vel_end_out = (posdata != NULL) ? posdata->scratch_vel : 0.0;

    if (dst == NULL || ctx == NULL || posdata == NULL || dst_samples <= 0 ||
        ctx_samples <= 0 || frame_bytes <= 0 || (frame_bytes & 1))
        return 0;

    const int words = frame_bytes / 2;
    const int16_t *in = (const int16_t*)ctx;
    int16_t *out = (int16_t*)dst;
    const int max_index = ctx_samples - 1;

    double head = posdata->scratch_pos;
    double vel = posdata->scratch_vel;
    const double start_head = head;
    const double start_vel = vel;

    const int turn_time = edge_transition ? 1536 : 384;
    const double vel_alpha_edge = 1.0 / (double)turn_time;
    const double vel_alpha_normal = 1.0 / 256.0;

    const double block_sync_error = sync_start_pos - head;
    (void)block_sync_error;

    int step_peak = 0;
    int64_t step_sum = 0;
    int step_n = 0;
    int16_t prev_words[8];
    int prev_valid = 0;
    const int local_words = (words > 8) ? 8 : words;

    for (int i = 0; i < dst_samples; i++) {
        const double wanted = target_vel;
        const double a = (posdata->scratch_ramp_left > 0) ? vel_alpha_edge : vel_alpha_normal;

        vel += (wanted - vel) * a;
        if (posdata->scratch_ramp_left > 0)
            posdata->scratch_ramp_left--;

        double rel = (ctx_map != NULL && ctx_map->valid)
            ? slow_motion_ctx_exact_to_actual_rel(ctx_map, head, ctx_samples)
            : (head - ctx_abs_start);
        if (rel < 0.0)
            rel = 0.0;
        else if (rel > (double)max_index)
            rel = (double)max_index;

        int idx = (int)floor(rel);
        double frac = rel - (double)idx;
        if (idx < 0) {
            idx = 0;
            frac = 0.0;
        } else if (idx > max_index) {
            idx = max_index;
            frac = 0.0;
        }

        int i0 = idx - 1;
        int i1 = idx;
        int i2 = idx + 1;
        int i3 = idx + 2;
        if (i0 < 0) i0 = 0;
        if (i2 > max_index) i2 = max_index;
        if (i3 > max_index) i3 = max_index;

        const int b0 = i0 * words;
        const int b1 = i1 * words;
        const int b2 = i2 * words;
        const int b3 = i3 * words;
        const int bo = i * words;

        int frame_step = 0;
        for (int c = 0; c < words; c++) {
            int16_t s = slow_motion_cubic_interp_s16(
                in[b0 + c], in[b1 + c], in[b2 + c], in[b3 + c], frac);
            out[bo + c] = s;
            if (c < local_words) {
                if (prev_valid) {
                    int d = (int)s - (int)prev_words[c];
                    d = (d < 0) ? -d : d;
                    if (d > frame_step)
                        frame_step = d;
                }
                prev_words[c] = s;
            }
        }
        if (prev_valid) {
            if (frame_step > step_peak)
                step_peak = frame_step;
            step_sum += frame_step;
            step_n++;
        }
        prev_valid = 1;

        head += vel;
    }

    posdata->scratch_pos = head;
    posdata->scratch_vel = vel;
    posdata->scratch_target_vel = target_vel;
    posdata->scratch_last_sync_pos = sync_start_pos + target_vel * (double)dst_samples;
    posdata->scratch_last_sync_error = posdata->scratch_last_sync_pos - head;

    if (step_max_out != NULL)
        *step_max_out = step_peak;
    if (step_avg_out != NULL)
        *step_avg_out = (step_n > 0) ? (int)(step_sum / step_n) : 0;
    if (pos_start_out != NULL)
        *pos_start_out = start_head;
    if (pos_end_out != NULL)
        *pos_end_out = head;
    if (vel_start_out != NULL)
        *vel_start_out = start_vel;
    if (vel_end_out != NULL)
        *vel_end_out = vel;

    return dst_samples;
}

int perform_slow_motion(
    veejay_t *info,
    editlist *el,
    performer_t *p,
    uint8_t *audio_buf,
    uint8_t *downsample_buffer,
    int *sampled_down,
    long long target_frame,
    sample_b_t *posdata
) {
    (void)sampled_down;

    if (el == NULL || p == NULL || audio_buf == NULL || downsample_buffer == NULL ||
        posdata == NULL)
        return 0;

    const int frame_bytes = el->audio_bps;
    const int pred_len = vj_perform_audio_samples_per_frame(el);
    audio_edge_t *edge = p->audio_edge;

    if (frame_bytes <= 0 || pred_len <= 0)
        return 0;

    int cur_dir = (posdata->speed > 0) ? 1 : ((posdata->speed < 0) ? -1 : 0);

    int pending_edge = AUDIO_EDGE_NONE;
    int last_dir = 0;
    int direction_flipped = 0;

    if (edge != NULL) {
        last_dir = atomic_load_int(&edge->last_direction);
        pending_edge = atomic_load_int(&edge->pending_edge);
        direction_flipped = (last_dir != 0 && cur_dir != 0 && cur_dir != last_dir);
    }

    if (pending_edge == AUDIO_EDGE_SILENCE && cur_dir != 0)
        pending_edge = AUDIO_EDGE_JUMP;

    if (cur_dir == 0 || pending_edge == AUDIO_EDGE_SILENCE) {
        veejay_memset(audio_buf, 0, pred_len * frame_bytes);
        vj_audio_declick_apply(p, audio_buf, pred_len, frame_bytes,
                               AUDIO_PATH_SILENCE, 0, 0,
                               pending_edge, direction_flipped);
        vj_perform_clear_audio_edges(info, edge, 0);
        slow_motion_clear_scratch_head(posdata);
        posdata->prev_n_samples = pred_len;
        return pred_len;
    }

    int slice_count = posdata->max_sfd;
    slice_count = (slice_count <= 1) ? 2 : slice_count;
    if (slice_count > MAX_SPEED_AV)
        slice_count = MAX_SPEED_AV;

    int cur_slice = posdata->cur_sfd;
    cur_slice = (cur_slice < 0) ? 0 : cur_slice;
    cur_slice = (cur_slice >= slice_count) ? (slice_count - 1) : cur_slice;

    const int hard_edge = (pending_edge != AUDIO_EDGE_NONE &&
                           pending_edge != AUDIO_EDGE_DIRECTION);
    const int edge_transition = (pending_edge == AUDIO_EDGE_DIRECTION || direction_flipped);

    int speed_mag = abs(posdata->speed);
    if (speed_mag < 1)
        speed_mag = 1;
    if (speed_mag > MAX_SPEED_AV)
        speed_mag = MAX_SPEED_AV;

    const int target_frame_samples = slow_motion_frame_len_exact(el, target_frame, pred_len);
    const double nominal_target_vel = ((double)cur_dir * (double)speed_mag * (double)target_frame_samples) /
                                      ((double)slice_count * (double)pred_len);
    const double sync_pos = slow_motion_sync_abs_pos(el, posdata, target_frame, pred_len,
                                                     slice_count, cur_slice, cur_dir);

    double target_vel = nominal_target_vel;

    int reset_head = 0;
    if (!posdata->scratch_initialized) {
        reset_head = 1;
    }
    if (hard_edge)
        reset_head = 1;


    if (reset_head) {
        posdata->scratch_initialized = 1;
        posdata->scratch_pos = sync_pos;
        posdata->scratch_vel = target_vel;
        posdata->scratch_target_vel = target_vel;
        posdata->scratch_last_dir = cur_dir;
        posdata->scratch_last_sfd = slice_count;
        posdata->scratch_ramp_left = 0;
        posdata->scratch_last_reset = 1;
        posdata->scratch_sync_bias = 0.0;
        posdata->scratch_sync_hold_blocks = 0;
        posdata->scratch_stable_blocks = 0;
        slow_motion_clear_turn_history(posdata);
    } else {
        posdata->scratch_last_reset = 0;
        if (edge_transition || posdata->scratch_last_dir != cur_dir ||
            posdata->scratch_last_sfd != slice_count) {
            posdata->scratch_ramp_left = pred_len;
            if (posdata->scratch_ramp_left < 512)
                posdata->scratch_ramp_left = 512;
            if (posdata->scratch_ramp_left > 2048)
                posdata->scratch_ramp_left = 2048;

            if (edge_transition) {
                posdata->scratch_sync_hold_blocks = (slice_count >= 8) ? 12 : 8;
                posdata->scratch_stable_blocks = 0;
                posdata->scratch_sync_bias = 0.0;
            }
        }
        posdata->scratch_target_vel = target_vel;
        posdata->scratch_last_dir = cur_dir;
        posdata->scratch_last_sfd = slice_count;
    }

    if (!reset_head && !hard_edge) {
        const double sync_err_now = sync_pos - posdata->scratch_pos;
        const double abs_nominal = fabs(nominal_target_vel);
        const int hold_active = (edge_transition || posdata->scratch_sync_hold_blocks > 0);
        const int stable_needed = (slice_count >= 8) ? 10 : 6;

        if (hold_active) {
            if (!edge_transition && posdata->scratch_sync_hold_blocks > 0)
                posdata->scratch_sync_hold_blocks--;

            posdata->scratch_stable_blocks = 0;
            posdata->scratch_sync_bias *= 0.50;
            if (fabs(posdata->scratch_sync_bias) < 0.000001)
                posdata->scratch_sync_bias = 0.0;

            target_vel = nominal_target_vel;
        } else {
            if (posdata->scratch_stable_blocks < 1000000)
                posdata->scratch_stable_blocks++;

            if (posdata->scratch_stable_blocks < stable_needed) {
                posdata->scratch_sync_bias *= 0.75;
                if (fabs(posdata->scratch_sync_bias) < 0.000001)
                    posdata->scratch_sync_bias = 0.0;

                target_vel = nominal_target_vel;
            } else {
                const double abs_err = fabs(sync_err_now);
                double leash_den = (double)pred_len * 640.0;
                double leash_smooth = 0.03125;
                double max_bias = abs_nominal * 0.006;

                if (abs_err > (double)(pred_len * 2)) {
                    leash_den = (double)pred_len * 384.0;
                    leash_smooth = 0.0625;
                    max_bias = abs_nominal * 0.014;
                    if (max_bias < 0.00035)
                        max_bias = 0.00035;
                    if (max_bias > 0.0070)
                        max_bias = 0.0070;
                } else if (abs_err > (double)((pred_len * 3) / 4)) {
                    leash_den = (double)pred_len * 512.0;
                    leash_smooth = 0.046875;
                    max_bias = abs_nominal * 0.010;
                    if (max_bias < 0.00025)
                        max_bias = 0.00025;
                    if (max_bias > 0.0050)
                        max_bias = 0.0050;
                } else {
                    if (max_bias < 0.00015)
                        max_bias = 0.00015;
                    if (max_bias > 0.0030)
                        max_bias = 0.0030;
                }

                const double sync_bias_raw =
                    slow_motion_clampd(sync_err_now / leash_den, -max_bias, max_bias);

                posdata->scratch_sync_bias +=
                    (sync_bias_raw - posdata->scratch_sync_bias) * leash_smooth;
                target_vel = nominal_target_vel + posdata->scratch_sync_bias;
            }
        }
    } else {
        posdata->scratch_sync_bias = 0.0;
        posdata->scratch_sync_hold_blocks = 0;
        posdata->scratch_stable_blocks = 0;
        target_vel = nominal_target_vel;
    }

    const double predicted_end = posdata->scratch_pos +
        (posdata->scratch_vel * (double)pred_len) +
        (target_vel * (double)pred_len);

    double ctx_abs_start = 0.0;
    int ctx_samples = 0;
    long long ctx_first = 0;
    long long ctx_last = 0;
    slow_scratch_ctx_map_t ctx_map;
    veejay_memset(&ctx_map, 0, sizeof(ctx_map));

    int got_ctx = slow_motion_fetch_scratch_context(info, el, posdata,
                                                    downsample_buffer,
                                                    &ctx_map,
                                                    pred_len, frame_bytes,
                                                    posdata->speed,
                                                    posdata->scratch_pos,
                                                    predicted_end,
                                                    &ctx_abs_start,
                                                    &ctx_samples,
                                                    &ctx_first,
                                                    &ctx_last);

    if (got_ctx <= 0) {
        veejay_memset(audio_buf, 0, pred_len * frame_bytes);
        vj_audio_declick_apply(p, audio_buf, pred_len, frame_bytes,
                               AUDIO_PATH_SILENCE, 0, 0,
                               pending_edge, direction_flipped);
        vj_perform_clear_audio_edges(info, edge, cur_dir);
        posdata->prev_n_samples = pred_len;
        return pred_len;
    }

    double pos0 = posdata->scratch_pos;
    double pos1 = posdata->scratch_pos;
    double vel0 = posdata->scratch_vel;
    double vel1 = posdata->scratch_vel;
    int step_max = 0;
    int step_avg = 0;

    int copied = slow_motion_render_scratch_head_s16(audio_buf,
                                                     pred_len,
                                                     downsample_buffer,
                                                     ctx_samples,
                                                     ctx_abs_start,
                                                     &ctx_map,
                                                     posdata,
                                                     target_vel,
                                                     sync_pos,
                                                     frame_bytes,
                                                     pred_len,
                                                     edge_transition,
                                                     &step_max,
                                                     &step_avg,
                                                     &pos0,
                                                     &pos1,
                                                     &vel0,
                                                     &vel1);
    if (copied <= 0) {
        veejay_memset(audio_buf, 0, pred_len * frame_bytes);
        copied = pred_len;
    }


    if (hard_edge) {
        vj_audio_declick_apply(p, audio_buf, copied, frame_bytes,
                               AUDIO_PATH_SLOW, posdata->speed, cur_dir,
                               pending_edge, direction_flipped);
    } else {
        vj_audio_declick_observe(p, audio_buf, copied, frame_bytes,
                                 AUDIO_PATH_SLOW, posdata->speed, cur_dir);


    }

    if (posdata->audio_diag_valid && posdata->audio_diag_frame_bytes == frame_bytes) {
        vj_audio_copy_last_frame(posdata->audio_diag_prev_frame,
                                 (int)sizeof(posdata->audio_diag_prev_frame),
                                 posdata->audio_diag_last_frame, 1, frame_bytes);
    } else {
        veejay_memset(posdata->audio_diag_prev_frame, 0,
                      sizeof(posdata->audio_diag_prev_frame));
    }

    vj_audio_copy_last_frame(posdata->audio_diag_last_frame,
                             (int)sizeof(posdata->audio_diag_last_frame),
                             audio_buf, copied, frame_bytes);
    posdata->audio_diag_valid = 1;
    posdata->audio_diag_frame_bytes = frame_bytes;

    slow_motion_update_turn_history(posdata, audio_buf, copied, frame_bytes);

    posdata->audio_last_stretched_samples = pred_len * slice_count;
    posdata->audio_total_samples = ctx_samples;
    posdata->audio_src_offset = (int)((ctx_map.valid)
        ? slow_motion_ctx_exact_to_actual_rel(&ctx_map, posdata->scratch_pos, ctx_samples)
        : (posdata->scratch_pos - ctx_abs_start));
    posdata->last_resampled_frame = target_frame;
    posdata->last_resampled_dir = cur_dir;
    posdata->consumed_samples = cur_slice * pred_len;

    if (edge != NULL)
        edge->ticks_since_last_flip++;

    vj_perform_clear_audio_edges(info, edge, cur_dir);

    posdata->direction_changed = 0;
    posdata->prev_n_samples = copied;
    return copied;
}

int vj_perform_fill_audio_buffers(
    veejay_t *info,
    editlist *el,
    uint8_t *audio_buf,
    performer_t *p,
    int *sampled_down,
    long long target_frame
) {
    video_playback_setup *settings = info->settings;
    uint8_t *temporary_buffer = p->audio_render_buffer;
    uint8_t *downsample_buffer = p->down_sample_buffer;
    performer_global_t *g = (performer_global_t*) info->performer;

    sample_b_t *sample_ptr = (p == g->A) ? &(g->A->sample_a) : &(g->A->sample_b);

    sample_ptr->audio_last_stretched_samples = settings->audio_last_stretched_samples;
    sample_ptr->direction_changed = atomic_load_int(&settings->audio_direction_changed);
    sample_ptr->max_sfd = atomic_load_int(&settings->audio_slice_len);
    sample_ptr->cur_sfd = atomic_load_int(&settings->audio_slice);
    sample_ptr->speed = atomic_load_int(&settings->current_playback_speed);

    int num_samples = vj_perform_audio_samples_per_frame(el);
    int result = 0;

    if (num_samples <= 0)
        return 0;

    if (sample_ptr->max_sfd > 1) {
        long long slow_audio_frame = atomic_load_long_long(&settings->current_frame_num);
        if (slow_audio_frame < 0)
            slow_audio_frame = target_frame;


        result = perform_slow_motion(info, el, p, audio_buf, downsample_buffer,
                                     sampled_down, slow_audio_frame, sample_ptr);

        settings->audio_last_stretched_samples = sample_ptr->audio_last_stretched_samples;
        atomic_store_int(&settings->audio_direction_changed, 0);

        sample_ptr->prev_n_samples = result;
        return result;
    }

    result = perform_normal_playback(info, el, p, audio_buf, temporary_buffer,
                                     num_samples, el->audio_bps, target_frame,
                                     sample_ptr);

    atomic_store_int(&settings->audio_direction_changed, 0);
    atomic_store_int(&settings->audio_slice, 0);

    sample_ptr->direction_changed = 0;
    sample_ptr->prev_n_samples = result;

    return result;
}

#endif


static int vj_perform_apply_secundary_tag(veejay_t * info, performer_t *p, int sample_id, int type, int chain_entry, VJFrame *src, VJFrame *dst,uint8_t *p0_ref, uint8_t *p1_ref, int subrender, int *dst_alpha_valid )
{
    int ssm = 0;
    ycbcr_frame *cached_frame = NULL;

    (void)subrender;

    if(vj_perform_tag_source_renderable_for_secondary(type))
    {
        cached_frame = vj_perform_cache_get_frame(info, p, sample_id, VJ_PLAYBACK_MODE_TAG);

        if(cached_frame == NULL)
        {
            if(!vj_tag_get_active(sample_id))
                vj_tag_set_active(sample_id, 1);

            int res = vj_perform_tag_get_frame_cached(info,
                                                       p,
                                                       sample_id,
                                                       dst,
                                                       p->audio_buffer[chain_entry],
                                                       p->frame_buffer[chain_entry],
                                                       dst_alpha_valid);
            if(res == 1) {
                p->frame_buffer[chain_entry]->ssm = dst->ssm;
                ssm = dst->ssm;
            }
        }
        else
        {
            ssm = vj_perform_cache_use_frame(cached_frame, dst, dst_alpha_valid);
            p->frame_buffer[chain_entry]->ssm = ssm;
        }
    }
    else if(type == VJ_TAG_TYPE_NONE)
    {
        ssm = vj_perform_sample_get_frame_cached(info,
                                                 p,
                                                 sample_id,
                                                 chain_entry,
                                                 src,
                                                 dst,
                                                 p0_ref,
                                                 p1_ref,
                                                 dst_alpha_valid);
    }

    return ssm;
}

static  int vj_perform_get_feedback_frame(veejay_t *info, VJFrame *src, VJFrame *dst, int check_sample, int s1)
{
    performer_global_t *g = (performer_global_t*) info->performer;
    performer_t *p = g->A;

    if(check_sample && info->settings->feedback == 0) {
        if(info->uc->sample_id == s1 && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE ) {
            int max_sfd = (s1 ? sample_get_framedup( s1 ) : info->sfd );
            int strides[4] = {
                src->len,
                src->uv_len,
                src->uv_len,
                src->stride[3] * src->height
            };

            if( max_sfd <= 1 ) {
                vj_frame_copy(src->data, dst->data, strides);
                vj_copy_frame_holder(src, NULL, dst);
                return 1;
            }

            uint8_t *pri7[4] = {
                p->primary_buffer[4]->Y,
                p->primary_buffer[4]->Cb,
                p->primary_buffer[4]->Cr,
                p->primary_buffer[4]->alpha
            };

            vj_frame_copy(pri7, dst->data, strides);
            vj_copy_frame_holder(src, NULL, dst);

            return 1;
        }
    }

    return 0;
}

static int vj_perform_chain_requires_444(sample_eff_chain **chain)
{
    if(!chain)
        return 0;

    for(int i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
        sample_eff_chain *entry = chain[i];
        if(entry && entry->e_flag && entry->effect_id > 0 &&
           vje_get_subformat(entry->effect_id) == 1)
            return 1;
    }

    return 0;
}

static vj_el_chroma vj_perform_decode_chroma(veejay_t *info, int sample_id)
{
    const char *override = getenv("VEEJAY_NVJPEG_OUTPUT");

    if(override && (strcasecmp(override, "422") == 0 ||
                    strcasecmp(override, "native") == 0))
        return VJ_EL_CHROMA_422;
    if(override && strcasecmp(override, "444") == 0)
        return VJ_EL_CHROMA_444;

    if(info->use_osd > 0 || info->settings->composite)
        return VJ_EL_CHROMA_444;

    if(atomic_load_int(&info->settings->transition.active) &&
       atomic_load_int(&info->settings->transition.global_state))
        return VJ_EL_CHROMA_444;

    if(sample_id > 0 &&
       vj_perform_chain_requires_444(sample_get_effect_chain(sample_id)))
        return VJ_EL_CHROMA_444;

    if(sample_id > 0 && info->global_chain && info->global_chain->enabled &&
       vj_perform_chain_requires_444(info->global_chain->fx_chain))
        return VJ_EL_CHROMA_444;

    if(info->multitrack_chain && info->multitrack_chain->enabled &&
       vj_perform_chain_requires_444(info->multitrack_chain->fx_chain))
        return VJ_EL_CHROMA_444;

    return VJ_EL_CHROMA_422;
}

static void vj_perform_set_decoded_chroma(VJFrame *frame,
                                           vj_el_chroma chroma)
{
    if(chroma == VJ_EL_CHROMA_444)
        vj_perform_set_444(frame);
    else
        vj_perform_set_422(frame);
}

/*
 * Slow motion (frame repeat N): every source pair (p0, p1) is shown as N
 * frames at the phases n/N, n = 0 .. N-1. Phase 0 is p0 itself and the next
 * pair opens with p1, so no source frame is shown twice in a cycle.
 *
 * vj_perform_slow_next_frame  the frame the transport shows after nframe,
 *                             mirroring vj_perform_inc_frame (playing
 *                             sample) and vj_calc_next_sample_offset (mixing
 *                             source); -1 when it cannot be known (random)
 * vj_perform_slow_phase       which pair and which phase this render shows
 * vj_perform_slow_render      fills dst for (pair, phase) per slow mode
 */
static long long vj_perform_slow_next_frame(long long nframe, long long step,
                                            long long start, long long end,
                                            int looptype)
{
    if(looptype == 3)
        return -1;

    long long next = nframe + step;
    if(next > end)
        next = (looptype == 1) ? start : end;
    else if(next < start)
        next = (looptype == 1) ? end : start;
    return next;
}

typedef struct {
    int new_pair;
    int continuous;             /* the new p0 is the previous pair's p1 */
    long long p0_frame;
    long long p1_frame;
    int phase;
} vj_perform_slow_phase_t;

static void vj_perform_slow_phase(veejay_t *info, int s1, editlist *el,
                                  long long nframe, int frames,
                                  int check_sample, vj_perform_slow_t *slow,
                                  vj_perform_slow_phase_t *ph)
{
    int start = 0, end = 0, looptype = 1, speed = 0;
    long long step;
    int phase = 0;
    int clock_phase = -1;

    if(check_sample) {
        /* a mixing source: vj_calc_next_subframe ticked it for this render
           and holds the phase, 0 when it moved on */
        int cur_sfd = 0, max_sfd = 0;
        if(sample_get_long_info(s1, &start, &end, &looptype, &speed, &cur_sfd, &max_sfd) != 0)
            cur_sfd = 0;
        performer_global_t *g = (performer_global_t*) info->performer;
        const int dir = g->A->sample_b.direction;
        step = (long long) abs(speed) * (dir ? dir : (speed < 0 ? -1 : 1));
        phase = cur_sfd < 0 ? 0 : (cur_sfd >= frames ? frames - 1 : cur_sfd);
    }
    else {
        /* the playing sample: the cursor (nframe) moves every N ticks of
           the transport; the phase counts the renders of this pair and
           holds at N-1 when the cursor is late */
        sample_get_short_info(s1, &start, &end, &looptype, &speed);
        step = speed;
        /* the sample clock presents one move per render and knows its
           slice: the pair opens at slice 0 and the phase is the slice */
        clock_phase = vj_perform_sample_clock_dup_phase(s1, nframe, frames);
    }

    const int same = slow && slow->valid && slow->sample_id == s1 &&
                     slow->el == el && slow->frames == frames &&
                     slow->p0_frame == nframe;

    if(check_sample)
        ph->new_pair = !same || phase == 0;
    else if(clock_phase >= 0) {
        ph->new_pair = !same || clock_phase == 0;
        phase = clock_phase;
    }
    else {
        ph->new_pair = !same;
        if(!ph->new_pair && slow->phase + 1 >= frames &&
           slow->p1_frame == slow->p0_frame) {
            /* a held pair that ran its N renders while the cursor stays
               (the repeated frame of a ping pong turn): once the next frame
               differs, start the pair toward it; its phase 0 is the frame
               already on screen */
            long long next = vj_perform_slow_next_frame(nframe, step, start, end, looptype);
            if(next >= 0 && next != nframe)
                ph->new_pair = 1;
        }
        if(!ph->new_pair)
            phase = slow->phase + 1 < frames ? slow->phase + 1 : frames - 1;
    }

    if(ph->new_pair) {
        long long next = vj_perform_slow_next_frame(nframe, step, start, end, looptype);
        ph->p0_frame = nframe;
        ph->p1_frame = next < 0 ? nframe : next;
        ph->continuous = slow && slow->valid && slow->sample_id == s1 &&
                         slow->el == el && slow->p1_frame == nframe;
        if(!check_sample && clock_phase < 0)
            phase = 0;
    }
    else {
        ph->p0_frame = slow->p0_frame;
        ph->p1_frame = slow->p1_frame;
        ph->continuous = 1;
    }
    ph->phase = phase;
}

static vj_slowmo_t *vj_perform_slow_motion_state(vj_perform_slow_t *slow, VJFrame *dst)
{
    if(!slow)
        return NULL;
    if(!slow->motion)
        slow->motion = vj_slowmo_new();
    if(!slow->motion)
        return NULL;
    /* the slow path decodes planar 4:2:2 */
    if(!vj_slowmo_configure(slow->motion, dst->width, dst->height, 1, 0))
        return NULL;
    return slow->motion;
}

static void vj_perform_slow_render(vj_perform_slow_t *slow, int mode,
                                   uint8_t *p0_buffer[4], uint8_t *p1_buffer[4],
                                   VJFrame *dst, int len, int uv_len,
                                   int phase, int frames, int hold)
{
    if(phase == 0 || hold || mode == SAMPLE_SLOW_MODE_HOLD) {
        vj_perform_copy3(p0_buffer, dst->data, len, uv_len, 0);
        return;
    }

    const int T = (256 * phase + frames / 2) / frames;
    vj_slowmo_t *mc = (mode == SAMPLE_SLOW_MODE_MOTION) ?
                      vj_perform_slow_motion_state(slow, dst) : NULL;
    const int estimate = mc && !vj_slowmo_estimated(mc);

#ifdef _OPENMP
    const int n_threads = vje_advise_num_threads(len);
#pragma omp parallel num_threads(n_threads) shared(mc, p0_buffer, p1_buffer, dst)
#endif
    {
        if(mc) {
            if(estimate)
                vj_slowmo_estimate(mc, p0_buffer, p1_buffer);
            vj_slowmo_render(mc, p0_buffer, p1_buffer, dst->data, T);
        }
        else
            vj_slowmo_crossfade(p0_buffer, p1_buffer, dst->data, len, uv_len, T);
    }
}

static  int vj_perform_get_frame_( veejay_t *info, int s1, long long nframe, VJFrame *src, VJFrame *dst, uint8_t *p0_buffer[4], uint8_t *p1_buffer[4], int check_sample, vj_perform_slow_t *slow )
{
    if( vj_perform_get_feedback_frame(info, src,dst, check_sample, s1) )
        return 1;

    int max_sfd = ( s1 ? sample_get_framedup(s1) : info->sfd );
    editlist *el = ( s1 ? sample_get_editlist(s1) : info->edit_list);
    if( el == NULL ) {
        veejay_msg(VEEJAY_MSG_WARNING, "Selected mixing source and ID does not exist, Use / to toggle mixing type" );
        if( info->edit_list == NULL ) {
            veejay_msg(VEEJAY_MSG_WARNING, "No plain source playing");
            return 0;
        } else {
            veejay_msg(VEEJAY_MSG_WARNING, "Fetching frame %d from plain source", nframe );
            el = info->edit_list;
        }
    }

    const int speed = (s1 ? sample_get_speed(s1) :
                       atomic_load_int(&info->settings->current_playback_speed));

    /* no frame repeat, a paused sample, or plain playback (frame repeat
       there only holds each frame) */
    if( max_sfd <= 1 || speed == 0 || s1 == 0 ) {
        vj_el_chroma actual_chroma = VJ_EL_CHROMA_422;
        int res = vj_el_get_video_frame_ex(el,
                                           (long)nframe,
                                           dst->data,
                                           vj_perform_decode_chroma(info, s1),
                                           &actual_chroma);
        if(res)
            vj_perform_set_decoded_chroma(dst, actual_chroma);
        if(slow)
            slow->valid = 0;
        return res;
    }

    /* the slow path decodes planar 4:2:2 into p0 / p1 */
    const int len = dst->width * dst->height;
    const int uv_len = (dst->width / 2) * dst->height;

    const int mode = sample_get_slow_mode(s1);
    vj_perform_slow_phase_t ph;
    vj_perform_slow_phase(info, s1, el, nframe, max_sfd, check_sample, slow, &ph);

    /* Hold never shows p1: it is decoded when a mode needs it */
    const int need_p1 = (ph.p1_frame != ph.p0_frame) &&
                        (mode != SAMPLE_SLOW_MODE_HOLD || !slow);

    if(ph.new_pair) {
        vj_el_get_video_frame( el, ph.p0_frame, p0_buffer );
        if(need_p1)
            vj_el_get_video_frame( el, ph.p1_frame, p1_buffer );

        if(slow) {
            if(slow->motion) {
                if(ph.continuous)
                    vj_slowmo_new_pair(slow->motion);
                else
                    vj_slowmo_reset(slow->motion);
            }
            slow->valid = 1;
            slow->sample_id = s1;
            slow->el = el;
            slow->frames = max_sfd;
            slow->p0_frame = ph.p0_frame;
            slow->p1_frame = ph.p1_frame;
            slow->p1_loaded = need_p1;
        }
    }
    else if(need_p1 && slow && !slow->p1_loaded) {
        vj_el_get_video_frame( el, ph.p1_frame, p1_buffer );
        slow->p1_loaded = 1;
    }
    if(slow)
        slow->phase = ph.phase;

    vj_perform_slow_render(slow, mode, p0_buffer, p1_buffer,
                           dst, len, uv_len, ph.phase, max_sfd,
                           ph.p1_frame == ph.p0_frame);

    vj_perform_set_422(dst);

    return 1;
}

static int vj_perform_get_frame_fx(veejay_t *info, int s1, long long nframe, VJFrame *src, VJFrame *dst, uint8_t *p0plane, uint8_t *p1plane, vj_perform_slow_t *slow)
{
    uint8_t *p0_buffer[4] = {
        p0plane,
        p0plane + dst->len,
        p0plane + dst->len + dst->len,
        p0plane + dst->len + dst->len + dst->len
    };
    uint8_t *p1_buffer[4] = {
        p1plane,
        p1plane + dst->len,
        p1plane + dst->len + dst->len,
        p1plane + dst->len + dst->len + dst->len
    };

    return vj_perform_get_frame_(info, s1, nframe,src,dst,p0_buffer,p1_buffer,1, slow );
}

static int vj_perform_sample_get_frame_cached(veejay_t *info,
                                              performer_t *p,
                                              int sample_id,
                                              int chain_entry,
                                              VJFrame *src,
                                              VJFrame *dst,
                                              uint8_t *p0_ref,
                                              uint8_t *p1_ref,
                                              int *dst_alpha_valid)
{
    performer_global_t *g = (performer_global_t*) info->performer;
    ycbcr_frame *cached_frame = NULL;

    if(vj_perform_sample_source_cache_use(p, sample_id, dst, dst_alpha_valid))
    {
        p->frame_buffer[chain_entry]->ssm = dst->ssm;
        return dst->ssm;
    }

    cached_frame = vj_perform_cache_get_frame(info, p, sample_id, VJ_PLAYBACK_MODE_SAMPLE);
    if(cached_frame != NULL)
    {
        int ssm = vj_perform_cache_use_frame(cached_frame, dst, dst_alpha_valid);
        p->frame_buffer[chain_entry]->ssm = ssm;
        return ssm;
    }

    long long nframe = vj_perform_sample_already_ticked(g, sample_id, chain_entry);
    if(nframe == -1) {
        nframe = vj_calc_next_subframe(info, sample_id);
        if(nframe < 0)
            return 0;
        vj_perform_sample_ticked(g, sample_id, chain_entry, nframe);
    }

    /* chain entries keep their slow motion state with their own buffers;
       the sub-render buffers are shared, they get none */
    vj_perform_slow_t *slow = NULL;
    if(chain_entry >= 0 && chain_entry < SAMPLE_MAX_EFFECTS &&
       p0_ref == p->frame_buffer[chain_entry]->P0)
        slow = &p->slow[1 + chain_entry];

    int len = vj_perform_get_frame_fx(info, sample_id, nframe, src, dst, p0_ref, p1_ref, slow);
    if(len <= 0)
        return 0;

    ycbcr_frame *holder = p->frame_buffer[chain_entry];
    if(dst->data[0] != holder->Y || dst->data[1] != holder->Cb || dst->data[2] != holder->Cr)
        vj_perform_cache_copy_frame_to_holder(dst, dst_alpha_valid ? *dst_alpha_valid : 0, holder);
    else {
        holder->ssm = dst->ssm;
        if(dst_alpha_valid)
            holder->alpha_valid = *dst_alpha_valid;
    }

    vj_perform_cache_put_frame(p, sample_id, VJ_PLAYBACK_MODE_SAMPLE, holder);

    return dst->ssm;
}

static int vj_perform_apply_secundary(veejay_t * info,performer_t *p, int this_sample_id, int sample_id, int type, int chain_entry, VJFrame *src, VJFrame *dst,uint8_t *p0_ref, uint8_t *p1_ref, int subrender, int *dst_alpha_valid)
{
    int ssm = 0;
    ycbcr_frame *cached_frame = NULL;

    (void)this_sample_id;
    (void)subrender;

    if(vj_perform_tag_source_renderable_for_secondary(type))
    {
        cached_frame = vj_perform_cache_get_frame(info, p, sample_id, VJ_PLAYBACK_MODE_TAG);
        if(cached_frame == NULL)
        {
            if(!vj_tag_get_active(sample_id))
                vj_tag_set_active(sample_id, 1);

            int res = vj_perform_tag_get_frame_cached(info,
                                                       p,
                                                       sample_id,
                                                       dst,
                                                       p->audio_buffer[chain_entry],
                                                       p->frame_buffer[chain_entry],
                                                       dst_alpha_valid);
            if(res == 1) {
                p->frame_buffer[chain_entry]->ssm = dst->ssm;
                ssm = dst->ssm;
            }
        }
        else
        {
            ssm = vj_perform_cache_use_frame(cached_frame, dst, dst_alpha_valid);
            p->frame_buffer[chain_entry]->ssm = ssm;
        }
    }
    else if(type == VJ_TAG_TYPE_NONE)
    {
        ssm = vj_perform_sample_get_frame_cached(info,
                                                 p,
                                                 sample_id,
                                                 chain_entry,
                                                 src,
                                                 dst,
                                                 p0_ref,
                                                 p1_ref,
                                                 dst_alpha_valid);
    }

    return ssm;
}

static void vj_perform_tag_render_chain_entry(veejay_t *info,performer_t *p,vjp_kf *setup, int sample_id, int pm, sample_eff_chain *fx_entry,int chain_entry, VJFrame *frames[2], int subrender)
{
    VJFrameInfo *frameinfo;
    video_playback_setup *settings = info->settings;

    frameinfo = info->effect_frame_info;

    frames[1]->data[0] = p->frame_buffer[chain_entry]->Y;
    frames[1]->data[1] = p->frame_buffer[chain_entry]->Cb;
    frames[1]->data[2] = p->frame_buffer[chain_entry]->Cr;
    frames[1]->data[3] = p->frame_buffer[chain_entry]->alpha;
    vj_perform_frame_from_ssm(frames[1], p->frame_buffer[chain_entry]->ssm);

    setup->ref = sample_id;

    int effect_id = fx_entry->effect_id;
    int sub_mode = vje_get_subformat(effect_id);
    int ef = vje_get_extra_frame(effect_id);
    long long trace_frame = atomic_load_long_long(&settings->current_frame_num);

    vj_perform_trace_chain_entry("tag-entry-before",
                                 trace_frame,
                                 sample_id,
                                 pm,
                                 chain_entry,
                                 fx_entry,
                                 sub_mode,
                                 ef,
                                 frames[0],
                                 (ef ? frames[1] : NULL),
                                 fx_entry->source_type,
                                 fx_entry->channel,
                                 subrender);

    vj_perform_supersample(settings,p, frames[0], NULL, sub_mode, chain_entry );

    if(ef)
    {
        frames[1]->ssm = vj_perform_apply_secundary_tag(info,p,fx_entry->channel,fx_entry->source_type,chain_entry,frames[0],frames[1],p->frame_buffer[chain_entry]->P0, p->frame_buffer[chain_entry]->P1, 0, &p->frame_buffer[chain_entry]->alpha_valid);

        if( subrender && settings->fxdepth ) {
            frames[1]->ssm = vj_perform_preprocess_secundary( info,p, fx_entry->channel,fx_entry->source_type,sub_mode,chain_entry, frames, frameinfo );
        }

        vj_perform_promote_extra_pair(settings, p, frames[0], frames[1], sub_mode, chain_entry);
    }

    if( p->pvar_.fade_entry == chain_entry && p->pvar_.fade_method == 1) {
        vj_perform_pre_chain(info, p, frames[0], &p->primary_buffer[0]->alpha_valid);
    }

    vj_perform_apply_first(info,p,setup,frames,fx_entry,effect_id,chain_entry,vj_perform_fx_frame(info, sample_id, pm),fx_entry->fx_instance,pm, &p->primary_buffer[0]->alpha_valid, &p->frame_buffer[chain_entry]->alpha_valid);

    if( p->pvar_.fade_entry == chain_entry && p->pvar_.fade_method == 2) {
        vj_perform_pre_chain(info, p, frames[0], &p->primary_buffer[0]->alpha_valid);
    }

    vj_perform_trace_chain_entry("tag-entry-after",
                                 trace_frame,
                                 sample_id,
                                 pm,
                                 chain_entry,
                                 fx_entry,
                                 sub_mode,
                                 ef,
                                 frames[0],
                                 (ef ? frames[1] : NULL),
                                 fx_entry->source_type,
                                 fx_entry->channel,
                                 subrender);
}

static  int vj_perform_preprocess_secundary( veejay_t *info,performer_t *p, int id, int mode,int parent_sub_format,int chain_entry, VJFrame **F, VJFrameInfo *frameinfo )
{
    video_playback_setup *settings = info->settings;

    if( mode == VJ_PLAYBACK_MODE_SAMPLE &&
        info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE &&
        id == info->uc->sample_id )
    {
        if(parent_sub_format == 1)
            vj_perform_supersample(settings, p, NULL, F[1], 1, chain_entry);
        return F[1]->ssm;
    }

    if( mode == VJ_PLAYBACK_MODE_TAG &&
        info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG &&
        id == info->uc->sample_id )
    {
        if(parent_sub_format == 1)
            vj_perform_supersample(settings, p, NULL, F[1], 1, chain_entry);
        return F[1]->ssm;
    }

    int n  = 0;

    VJFrame top,sub;
    veejay_memcpy(&top, F[1], sizeof(VJFrame));
    top.data[0] = F[1]->data[0];
    top.data[1] = F[1]->data[1];
    top.data[2] = F[1]->data[2];
    top.data[3] = F[1]->data[3];
    top.ssm     = F[1]->ssm;

    veejay_memcpy(&sub, F[0], sizeof(VJFrame));
    sub.data[0] = p->subrender_buffer[0];
    sub.data[1] = p->subrender_buffer[1];
    sub.data[2] = p->subrender_buffer[2];
    sub.data[3] = p->subrender_buffer[3];
    vj_perform_set_422(&sub);

    VJFrame *subframes[2];
    subframes[0] = &top;
    subframes[1] = &sub;
    int sub_alpha_valid = 0;

    if(parent_sub_format == 1) {
        if(vj_perform_ssm_debug_enabled() && top.ssm == 0)
            veejay_msg(VEEJAY_MSG_DEBUG,
                       "[PERF-SSM] subrender inherit-444 entry=%d source=%d mode=%s y=%p uv_len=%d -> 444",
                       chain_entry,
                       id,
                       vj_perform_trace_mode_name(mode),
                       (void *)top.data[0],
                       top.uv_len);
        vj_perform_supersample(settings, p, &top, NULL, 1, chain_entry);
    }

    uint8_t *p0_ref = p->subrender_buffer[0] + ( F[0]->len * 4 );
    uint8_t *p1_ref = p0_ref + (F[0]->len * 4);


    vjp_kf setup;
    veejay_memset(&setup,0,sizeof(vjp_kf));
    setup.ref = id;

    sample_eff_chain **chain = NULL;

    if( p->pvar_.fade_entry == chain_entry && p->pvar_.fade_method == 3 ) {
        vj_perform_pre_chain(info, p, &top, &p->frame_buffer[chain_entry]->alpha_valid);
    }

    switch( mode ) {
        case VJ_PLAYBACK_MODE_SAMPLE:
            chain = sample_get_effect_chain( id );
            for( n=0; n < SAMPLE_MAX_EFFECTS; n ++ ) {
                sample_eff_chain *fx_entry = chain[n];
                if( fx_entry->e_flag == 0 || fx_entry->effect_id <= 0)
                    continue;

                int fx_id = fx_entry->effect_id;
                int sm = vje_get_subformat(fx_id);
                int ef = vje_get_extra_frame(fx_id);

                if(ef) {
                    sub_alpha_valid = p->frame_buffer[n]->alpha_valid;
                    if(sub_alpha_valid)
                        veejay_memcpy(subframes[1]->data[3], p->frame_buffer[n]->alpha, subframes[1]->stride[3] * subframes[1]->height);
                    if(fx_entry->clear) {
                        sub_alpha_valid = 0;
                        p->frame_buffer[n]->alpha_valid = 0;
                        fx_entry->clear = 0;
                    }
                    subframes[1]->ssm = vj_perform_apply_secundary(info,p,id,fx_entry->channel,fx_entry->source_type,n,subframes[0],subframes[1],p0_ref, p1_ref, 1, &sub_alpha_valid);
                }

                if( ef )
                    vj_perform_promote_extra_pair(settings, p, subframes[0], subframes[1], sm, chain_entry);
                else
                    vj_perform_supersample(settings, p, subframes[0], NULL, sm, chain_entry);

                vj_perform_apply_first(info,p,&setup,subframes,fx_entry,fx_id,n,vj_perform_fx_frame(info, id, mode),fx_entry->fx_instance, mode, &p->frame_buffer[chain_entry]->alpha_valid, &sub_alpha_valid);
            }
            break;
        case VJ_PLAYBACK_MODE_TAG:
            chain = vj_tag_get_effect_chain( id );
            for( n=0; n < SAMPLE_MAX_EFFECTS; n ++ ) {
                sample_eff_chain *fx_entry = chain[n];
                if( fx_entry->e_flag == 0 || fx_entry->effect_id <= 0)
                    continue;

                int fx_id = fx_entry->effect_id;
                int sm = vje_get_subformat(fx_id);
                int ef = vje_get_extra_frame(fx_id);

                if(ef) {
                    sub_alpha_valid = p->frame_buffer[n]->alpha_valid;
                    if(sub_alpha_valid)
                        veejay_memcpy(subframes[1]->data[3], p->frame_buffer[n]->alpha, subframes[1]->stride[3] * subframes[1]->height);
                    if(fx_entry->clear) {
                        sub_alpha_valid = 0;
                        p->frame_buffer[n]->alpha_valid = 0;
                        fx_entry->clear = 0;
                    }
                    subframes[1]->ssm = vj_perform_apply_secundary_tag(info,p,fx_entry->channel,fx_entry->source_type,n,subframes[0],subframes[1],p0_ref,p1_ref,1, &sub_alpha_valid);
                }

                if( ef )
                    vj_perform_promote_extra_pair(settings, p, subframes[0], subframes[1], sm, chain_entry);
                else
                    vj_perform_supersample(settings, p, subframes[0], NULL, sm, chain_entry);

                vj_perform_apply_first(info,p,&setup,subframes,fx_entry,fx_id,n,vj_perform_fx_frame(info, id, mode),fx_entry->fx_instance, mode, &p->frame_buffer[chain_entry]->alpha_valid, &sub_alpha_valid);
            }
            break;
    }

    if( p->pvar_.fade_entry == chain_entry && p->pvar_.fade_method == 4 ) {
        vj_perform_pre_chain(info, p, &top, &p->frame_buffer[chain_entry]->alpha_valid);
    }

    vj_copy_frame_holder(&top, NULL, F[1]);
    vj_perform_sync_frame_ssm(p, chain_entry, F[1]);

    return F[1]->ssm;
}

static void vj_perform_render_chain_entry(veejay_t *info,performer_t *p, vjp_kf *setup, int sample_id, int pm, sample_eff_chain *fx_entry,
     int chain_entry, VJFrame *frames[2], int subrender)
{
    VJFrameInfo *frameinfo;
    video_playback_setup *settings = info->settings;

    frameinfo = info->effect_frame_info;

    frames[1]->data[0] = p->frame_buffer[chain_entry]->Y;
    frames[1]->data[1] = p->frame_buffer[chain_entry]->Cb;
    frames[1]->data[2] = p->frame_buffer[chain_entry]->Cr;
    frames[1]->data[3] = p->frame_buffer[chain_entry]->alpha;
    vj_perform_frame_from_ssm(frames[1], p->frame_buffer[chain_entry]->ssm);

    setup->ref = sample_id;

    int effect_id = fx_entry->effect_id;
    int sub_mode = vje_get_subformat(effect_id);
    int ef = vje_get_extra_frame(effect_id);
    long long trace_frame = atomic_load_long_long(&settings->current_frame_num);

    vj_perform_trace_chain_entry("sample-entry-before",
                                 trace_frame,
                                 sample_id,
                                 pm,
                                 chain_entry,
                                 fx_entry,
                                 sub_mode,
                                 ef,
                                 frames[0],
                                 NULL,
                                 fx_entry->source_type,
                                 fx_entry->channel,
                                 subrender);

    vj_perform_supersample(settings,p, frames[0], NULL, sub_mode, chain_entry);

    if(ef)
    {
        frames[1]->ssm = vj_perform_apply_secundary(info,p,sample_id,fx_entry->channel,fx_entry->source_type,chain_entry,frames[0],frames[1],p->frame_buffer[chain_entry]->P0, p->frame_buffer[chain_entry]->P1, 0, &p->frame_buffer[chain_entry]->alpha_valid);

        if( subrender && settings->fxdepth) {
            frames[1]->ssm = vj_perform_preprocess_secundary(info,p,fx_entry->channel,fx_entry->source_type,sub_mode,chain_entry,frames,frameinfo );
        }

        vj_perform_promote_extra_pair(settings, p, frames[0], frames[1], sub_mode, chain_entry);
    }

    if( p->pvar_.fade_entry == chain_entry && p->pvar_.fade_method == 1) {
        vj_perform_pre_chain(info, p, frames[0], &p->primary_buffer[0]->alpha_valid);
    }

    vj_perform_apply_first(info,p,setup,frames,fx_entry,effect_id,chain_entry,
            vj_perform_fx_frame(info, sample_id, pm), fx_entry->fx_instance,pm,
            &p->primary_buffer[0]->alpha_valid, &p->frame_buffer[chain_entry]->alpha_valid);

    if( p->pvar_.fade_entry == chain_entry && p->pvar_.fade_method == 2) {
        vj_perform_pre_chain(info, p, frames[0], &p->primary_buffer[0]->alpha_valid);
    }

    vj_perform_trace_chain_entry("sample-entry-after",
                                 trace_frame,
                                 sample_id,
                                 pm,
                                 chain_entry,
                                 fx_entry,
                                 sub_mode,
                                 ef,
                                 frames[0],
                                 (ef ? frames[1] : NULL),
                                 fx_entry->source_type,
                                 fx_entry->channel,
                                 subrender);
}

void vj_perform_global_chain_reset(veejay_t *info) {
    global_chain_t *g = info->global_chain;
    sample_eff_chain **gfx = g->fx_chain;

    if(gfx == NULL)
        return;

    for(int chain_entry = 0; chain_entry < SAMPLE_MAX_EFFECTS; chain_entry++)
    {
        if(gfx[chain_entry]->kf) {
            vpf(gfx[chain_entry]->kf);
            gfx[chain_entry]->kf = NULL;
            gfx[chain_entry]->kf_type = 0;
            gfx[chain_entry]->kf_status = 0;
            veejay_msg(VEEJAY_MSG_DEBUG, "Global KF reset");
        }
    }
}

static void vj_perform_global_chain_sync(veejay_t *info, global_chain_t *g_chain, int id, int pm) {
    video_playback_setup *settings = info->settings;

    if(!g_chain->enabled)
        return;

    sample_eff_chain **origin = (g_chain->origin_mode == VJ_PLAYBACK_MODE_SAMPLE ? sample_get_effect_chain(g_chain->origin_id) :
                                (g_chain->origin_mode == VJ_PLAYBACK_MODE_TAG ? vj_tag_get_effect_chain(g_chain->origin_id) : NULL ));
    if(origin == NULL) {
        return;
    }

    if(g_chain->origin_id == id && g_chain->origin_mode == pm )
        return;

    sample_eff_chain **gfx = g_chain->fx_chain;

    for(int chain_entry = 0; chain_entry < SAMPLE_MAX_EFFECTS; chain_entry++)
    {
        if(gfx[chain_entry]->effect_id <= 0) {
            continue;
        }

        if(gfx[chain_entry]->kf) {
            continue;
        }

        if(origin[chain_entry]->kf && origin[chain_entry]->kf_status) {
            int frame_len = settings->max_frame_num - settings->min_frame_num;
            void *new_kf = keyframe_port_clone_and_resize( origin[chain_entry]->kf, frame_len);
            if(new_kf) {
                gfx[chain_entry]->kf = new_kf;
                gfx[chain_entry]->kf_status = 1;
                gfx[chain_entry]->kf_type = origin[chain_entry]->kf_type;
                veejay_msg(VEEJAY_MSG_DEBUG, "Resampled KF to new length of %d frames", frame_len);
            }
        }
    }
}


static sample_eff_chain *vj_perform_multitrack_layer_entry(veejay_t *info,
                                                            int layer)
{
    if(!info->multitrack_chain || layer < 0 || layer > 1)
        return NULL;
    return info->multitrack_chain->fx_chain[layer];
}

static int vj_perform_multitrack_opacity_effect_id(video_playback_setup *settings)
{
    int effect_id = settings ?
        atomic_load_int(&settings->multitrack_opacity_effect_id) : -1;

    if(effect_id > 0 && vje_is_valid(effect_id) &&
       vje_get_num_params(effect_id) >= 1)
        return effect_id;

    for(effect_id = 1; effect_id < 4096; effect_id++) {
        const char *description;

        if(!vje_is_valid(effect_id) || vje_get_num_params(effect_id) < 1)
            continue;

        description = vje_get_description(effect_id);
        if(description && strcmp(description, "Normal Overlay") == 0) {
            if(settings)
                atomic_store_int(&settings->multitrack_opacity_effect_id,
                                 effect_id);
            return effect_id;
        }
    }

    return -1;
}

static void vj_perform_multitrack_set_layer(veejay_t *info,
                                             int layer,
                                             int stream_id,
                                             int opacity,
                                             int enabled,
                                             int opacity_effect_id)
{
    sample_eff_chain *entry = vj_perform_multitrack_layer_entry(info, layer);
    video_playback_setup *settings;
    int num_params;

    if(!entry || opacity_effect_id <= 0 ||
       !vje_is_valid(opacity_effect_id))
        return;

    settings = info->settings;
    if(opacity < 0)
        opacity = 0;
    else if(opacity > 255)
        opacity = 255;

    if(entry->effect_id != opacity_effect_id) {
        if(entry->fx_instance)
            vjert_del_fx(entry, 0, layer, 0);
        entry->effect_id = opacity_effect_id;

        num_params = vje_get_num_params(opacity_effect_id);
        if(num_params > SAMPLE_MAX_PARAMETERS)
            num_params = SAMPLE_MAX_PARAMETERS;
        for(int i = 0; i < num_params; i++)
            entry->arg[i] = vje_get_param_default(opacity_effect_id, i);
    }

    entry->arg[0] = opacity;
    entry->beat_param_mask = 0;
    entry->kf_status = 0;
    entry->kf_type = 0;
    entry->e_flag = enabled ? 1 : 0;
    if(enabled) {
        entry->source_type = VJ_TAG_TYPE_NET;
        entry->channel = stream_id;
    }
    else {
        entry->source_type = VJ_TAG_TYPE_NONE;
        entry->channel = 0;
    }

    if(layer == 0) {
        atomic_store_int(&settings->multitrack_layer0_stream_id,
                         enabled ? stream_id : 0);
        atomic_store_int(&settings->multitrack_layer0_opacity, opacity);
    }
    else {
        atomic_store_int(&settings->multitrack_layer1_stream_id,
                         enabled ? stream_id : 0);
        atomic_store_int(&settings->multitrack_layer1_opacity, opacity);
    }
}

static void vj_perform_multitrack_normalize_program(veejay_t *info)
{
    video_playback_setup *settings;
    int program_stream_id;
    int program_layer;
    int opacity_effect_id;

    if(!info->multitrack_chain)
        return;

    settings = info->settings;
    opacity_effect_id = vj_perform_multitrack_opacity_effect_id(settings);
    if(opacity_effect_id <= 0) {
        info->multitrack_chain->enabled = 0;
        return;
    }

    program_stream_id = atomic_load_int(&settings->multitrack_program_stream_id);
    program_layer = atomic_load_int(&settings->multitrack_program_layer);

    if(program_layer == 0 && program_stream_id > 0 &&
       vj_tag_exists(program_stream_id)) {
        vj_perform_multitrack_set_layer(info, 0, program_stream_id, 255, 1,
                                        opacity_effect_id);
        vj_perform_multitrack_set_layer(info, 1, 0, 0, 0,
                                        opacity_effect_id);
        info->multitrack_chain->enabled = 1;
    }
    else if(program_layer == 1 && program_stream_id > 0 &&
            vj_tag_exists(program_stream_id)) {
        vj_perform_multitrack_set_layer(info, 0, 0, 0, 0,
                                        opacity_effect_id);
        vj_perform_multitrack_set_layer(info, 1, program_stream_id, 255, 1,
                                        opacity_effect_id);
        info->multitrack_chain->enabled = 1;
    }
    else {
        vj_perform_multitrack_set_layer(info, 0, 0, 0, 0,
                                        opacity_effect_id);
        vj_perform_multitrack_set_layer(info, 1, 0, 0, 0,
                                        opacity_effect_id);
        atomic_store_int(&settings->multitrack_program_stream_id, 0);
        atomic_store_int(&settings->multitrack_program_layer, -1);
        info->multitrack_chain->enabled = 0;
    }
}

static void vj_perform_multitrack_transition_finish(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    int target_stream_id =
        atomic_load_int(&settings->multitrack_transition_target_stream_id);
    int target_layer =
        atomic_load_int(&settings->multitrack_transition_target_layer);
    int previous_stream_id =
        atomic_load_int(&settings->multitrack_transition_from_stream_id);
    int opacity_effect_id =
        vj_perform_multitrack_opacity_effect_id(settings);

    if(opacity_effect_id <= 0) {
        atomic_store_int(&settings->multitrack_transition_active, 0);
        info->multitrack_chain->enabled = 0;
        return;
    }

    if(target_layer == 0 && target_stream_id > 0 &&
       vj_tag_exists(target_stream_id)) {
        vj_perform_multitrack_set_layer(info, 0, target_stream_id, 255, 1,
                                        opacity_effect_id);
        vj_perform_multitrack_set_layer(info, 1, 0, 0, 0,
                                        opacity_effect_id);
        info->multitrack_chain->enabled = 1;
    }
    else if(target_layer == 1 && target_stream_id > 0 &&
            vj_tag_exists(target_stream_id)) {
        vj_perform_multitrack_set_layer(info, 0, 0, 0, 0,
                                        opacity_effect_id);
        vj_perform_multitrack_set_layer(info, 1, target_stream_id, 255, 1,
                                        opacity_effect_id);
        info->multitrack_chain->enabled = 1;
    }
    else {
        target_stream_id = 0;
        target_layer = -1;
        vj_perform_multitrack_set_layer(info, 0, 0, 0, 0,
                                        opacity_effect_id);
        vj_perform_multitrack_set_layer(info, 1, 0, 0, 0,
                                        opacity_effect_id);
        info->multitrack_chain->enabled = 0;
    }

    if(previous_stream_id > 0 && !vj_tag_exists(previous_stream_id))
        previous_stream_id = 0;

    atomic_store_int(&settings->multitrack_program_stream_id,
                     target_stream_id);
    atomic_store_int(&settings->multitrack_program_layer, target_layer);
    atomic_store_int(&settings->multitrack_preview_stream_id,
                     previous_stream_id);
    atomic_store_int(&settings->multitrack_transition_active, 0);
    atomic_store_int(&settings->multitrack_transition_elapsed, 0);
    atomic_store_int(&settings->multitrack_transition_progress, 255);
    atomic_store_int(&settings->multitrack_transition_layer, -1);
    atomic_store_int(&settings->multitrack_transition_target_layer, -1);
    atomic_store_int(&settings->multitrack_transition_effect_id,
                     opacity_effect_id);
    atomic_store_int(&settings->multitrack_transition_method,
                     VJ_MULTITRACK_TRANSITION_DISSOLVE);
    atomic_store_int(&settings->multitrack_transition_direction, 0);
}

static void vj_perform_multitrack_transition_tick(veejay_t *info)
{
    video_playback_setup *settings;
    sample_eff_chain *entry;
    int layer;
    int target_stream_id;
    int from_stream_id;
    int effect_id;
    int method;
    int duration;
    int elapsed;
    int start_value;
    int target_value;
    int value;
    int value_max;
    int progress;
    long long numerator;

    if(!info->multitrack_chain)
        return;

    settings = info->settings;
    if(!atomic_load_int(&settings->multitrack_transition_active)) {
        int program_stream_id =
            atomic_load_int(&settings->multitrack_program_stream_id);
        int program_layer =
            atomic_load_int(&settings->multitrack_program_layer);

        if(program_stream_id > 0 &&
           (program_layer < 0 || program_layer > 1 ||
            !vj_tag_exists(program_stream_id))) {
            veejay_msg(VEEJAY_MSG_WARNING,
                       "On-air unicast stream %d disappeared; returning to the master output",
                       program_stream_id);
            atomic_store_int(&settings->multitrack_preview_stream_id, 0);
            vj_perform_multitrack_normalize_program(info);
        }
        return;
    }

    layer = atomic_load_int(&settings->multitrack_transition_layer);
    target_stream_id =
        atomic_load_int(&settings->multitrack_transition_target_stream_id);
    from_stream_id =
        atomic_load_int(&settings->multitrack_transition_from_stream_id);
    effect_id = atomic_load_int(&settings->multitrack_transition_effect_id);
    method = atomic_load_int(&settings->multitrack_transition_method);
    if(method != VJ_MULTITRACK_TRANSITION_SHAPE_WIPE)
        method = VJ_MULTITRACK_TRANSITION_DISSOLVE;
    entry = vj_perform_multitrack_layer_entry(info, layer);

    if(target_stream_id > 0 && !vj_tag_exists(target_stream_id)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "Target unicast stream %d disappeared; cancelling the transition",
                   target_stream_id);
        atomic_store_int(&settings->multitrack_transition_active, 0);
        atomic_store_int(&settings->multitrack_transition_progress, 0);
        atomic_store_int(&settings->multitrack_transition_layer, -1);
        atomic_store_int(&settings->multitrack_transition_target_layer, -1);
        atomic_store_int(&settings->multitrack_preview_stream_id, 0);
        vj_perform_multitrack_normalize_program(info);
        return;
    }

    if(from_stream_id > 0 && !vj_tag_exists(from_stream_id)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "On-air unicast stream %d disappeared during TAKE; completing to the target source",
                   from_stream_id);
        vj_perform_multitrack_transition_finish(info);
        return;
    }

    if(layer < 0 || layer > 1 || !entry || effect_id <= 0 ||
       entry->effect_id != effect_id) {
        atomic_store_int(&settings->multitrack_transition_active, 0);
        atomic_store_int(&settings->multitrack_transition_progress, 0);
        atomic_store_int(&settings->multitrack_transition_layer, -1);
        atomic_store_int(&settings->multitrack_transition_target_layer, -1);
        atomic_store_int(&settings->multitrack_preview_stream_id, 0);
        vj_perform_multitrack_normalize_program(info);
        return;
    }

    duration = atomic_load_int(&settings->multitrack_transition_duration);
    elapsed = atomic_load_int(&settings->multitrack_transition_elapsed) + 1;
    start_value =
        atomic_load_int(&settings->multitrack_transition_start_opacity);
    target_value =
        atomic_load_int(&settings->multitrack_transition_target_opacity);
    value_max = method == VJ_MULTITRACK_TRANSITION_SHAPE_WIPE ? 256 : 255;

    if(duration <= 1 || elapsed >= duration) {
        value = target_value;
        progress = 255;
        elapsed = duration > 0 ? duration : 1;
    }
    else {
        numerator = (long long)(target_value - start_value) * elapsed;
        numerator += numerator >= 0 ? duration / 2 : -(duration / 2);
        value = start_value + (int)(numerator / duration);
        progress = (int)(((long long)elapsed * 255 + duration / 2) / duration);
    }

    if(value < 0)
        value = 0;
    else if(value > value_max)
        value = value_max;
    if(progress < 0)
        progress = 0;
    else if(progress > 255)
        progress = 255;

    if(method == VJ_MULTITRACK_TRANSITION_SHAPE_WIPE) {
        entry->arg[1] = value;
    }
    else {
        entry->arg[0] = value;
        if(layer == 0)
            atomic_store_int(&settings->multitrack_layer0_opacity, value);
        else
            atomic_store_int(&settings->multitrack_layer1_opacity, value);
    }

    atomic_store_int(&settings->multitrack_transition_progress, progress);
    atomic_store_int(&settings->multitrack_transition_elapsed, elapsed);

    if(progress >= 255 || value == target_value || elapsed >= duration)
        vj_perform_multitrack_transition_finish(info);
}

static void vj_perform_multitrack_render(veejay_t *info,
                                          performer_t *p,
                                          vjp_kf *effect_info,
                                          int *hint444,
                                          VJFrame *f0,
                                          VJFrame *f1,
                                          int source_id,
                                          int source_mode,
                                          vjp_kf *setup)
{
    VJFrame *frames[2] = { f0, f1 };
    int saved_fade_entry;

    if(!p || !info->multitrack_chain ||
       !info->multitrack_chain->enabled)
        return;

    saved_fade_entry = p->pvar_.fade_entry;
    p->pvar_.fade_entry = -1;
    setup->ref = source_id;
    for(int layer = 0; layer < 2; layer++) {
        sample_eff_chain *entry = info->multitrack_chain->fx_chain[layer];

        if(!entry || !entry->e_flag || entry->effect_id <= 0)
            continue;

        frames[1]->data[0] = p->frame_buffer[layer]->Y;
        frames[1]->data[1] = p->frame_buffer[layer]->Cb;
        frames[1]->data[2] = p->frame_buffer[layer]->Cr;
        frames[1]->data[3] = p->frame_buffer[layer]->alpha;

        if(source_mode == VJ_PLAYBACK_MODE_TAG)
            vj_perform_tag_render_chain_entry(info, p, effect_info,
                                              source_id, source_mode,
                                              entry, layer, frames, 0);
        else
            vj_perform_render_chain_entry(info, p, effect_info,
                                          source_id, source_mode,
                                          entry, layer, frames, 0);
    }

    *hint444 = frames[0]->ssm;
    p->pvar_.fade_entry = saved_fade_entry;
}

static void vj_perform_sample_complete_buffers(veejay_t * info,performer_t *p, vjp_kf *effect_info, int *hint444,
    VJFrame *f0, VJFrame *f1, int sample_id, int pm, vjp_kf *setup, sample_eff_chain **chain, sample_info *si)
{
    int chain_entry;
    VJFrame *frames[2];
    frames[0] = f0;
    frames[1] = f1;
    setup->ref = sample_id;

    if(p->pvar_.fader_active || p->pvar_.fade_value > 0 || p->pvar_.fade_alpha ) {
        if( p->pvar_.fade_entry == -1 ) {
            vj_perform_pre_chain(info, p, frames[0], &p->primary_buffer[0]->alpha_valid);
        }
    }

    for(chain_entry = 0; chain_entry < SAMPLE_MAX_EFFECTS; chain_entry++)
    {
        sample_eff_chain *fx_entry = chain[chain_entry];
        if(fx_entry->e_flag == 0 || fx_entry->effect_id <= 0)
            continue;

        frames[1]->data[0] = p->frame_buffer[chain_entry]->Y;
        frames[1]->data[1] = p->frame_buffer[chain_entry]->Cb;
        frames[1]->data[2] = p->frame_buffer[chain_entry]->Cr;
        frames[1]->data[3] = p->frame_buffer[chain_entry]->alpha;

        vj_perform_render_chain_entry(info,p,effect_info,sample_id,pm,fx_entry,chain_entry,frames,(si->subrender? fx_entry->is_rendering: si->subrender));
    }
    *hint444 = frames[0]->ssm;
}

static void vj_perform_tag_complete_buffers(veejay_t * info, performer_t *p,vjp_kf *effect_info, int *hint444, VJFrame *f0, VJFrame *f1, int sample_id, int pm, vjp_kf *setup, sample_eff_chain **chain, vj_tag *tag  )
{
    int chain_entry;
    VJFrame *frames[2];
    frames[0] = f0;
    frames[1] = f1;
    setup->ref = sample_id;

    if( p->pvar_.fader_active || p->pvar_.fade_value >0 || p->pvar_.fade_alpha) {
        if( p->pvar_.fade_entry == -1 ) {
            vj_perform_pre_chain(info, p, frames[0], &p->primary_buffer[0]->alpha_valid);
        }
    }

    for(chain_entry = 0; chain_entry < SAMPLE_MAX_EFFECTS; chain_entry++)
    {
        sample_eff_chain *fx_entry = chain[chain_entry];
        if(fx_entry->e_flag == 0 || fx_entry->effect_id <= 0)
            continue;
        vj_perform_tag_render_chain_entry(info,p,effect_info,sample_id,pm,fx_entry,chain_entry,frames,(tag->subrender ? fx_entry->is_rendering : tag->subrender));
    }

    *hint444 = frames[0]->ssm;
}

static void vj_perform_plain_fill_buffer(veejay_t * info, performer_t *p,VJFrame *dst, int sample_id, int mode, long frame_num)
{
    performer_global_t *g = (performer_global_t*) info->performer;

    VJFrame frame;

    if(info->settings->feedback && info->settings->feedback_stage > 1 ) {
        vj_copy_frame_holder(dst, NULL, &frame);
        frame.data[0] = g->feedback_frame.data[0];
        frame.data[1] = g->feedback_frame.data[1];
        frame.data[2] = g->feedback_frame.data[2];
        frame.data[3] = g->feedback_frame.data[3];
    } else {
        vj_copy_frame_holder(dst, NULL, &frame);
        frame.data[0] = dst->data[0];
        frame.data[1] = dst->data[1];
        frame.data[2] = dst->data[2];
        frame.data[3] = dst->data[3];
    }

    uint8_t *p0_buffer[PSLOW_B] = {
        p->primary_buffer[PSLOW_B]->Y,
        p->primary_buffer[PSLOW_B]->Cb,
        p->primary_buffer[PSLOW_B]->Cr,
        p->primary_buffer[PSLOW_B]->alpha };

    uint8_t *p1_buffer[4]= {
        p->primary_buffer[PSLOW_A]->Y,
        p->primary_buffer[PSLOW_A]->Cb,
        p->primary_buffer[PSLOW_A]->Cr,
        p->primary_buffer[PSLOW_A]->alpha };

    if(mode == VJ_PLAYBACK_MODE_SAMPLE)
    {
        vj_perform_get_frame_(info, sample_id, frame_num,&frame,&frame, p0_buffer,p1_buffer,0,
                              &p->slow[VJ_PERFORM_SLOW_PRIMARY] );
    }
    else if ( mode == VJ_PLAYBACK_MODE_PLAIN ) {
        vj_perform_get_frame_(info, 0, frame_num,&frame,&frame, p0_buffer, p1_buffer,0,
                              &p->slow[VJ_PERFORM_SLOW_PRIMARY] );
    }

    vj_copy_frame_holder(&frame, NULL, dst);
    p->primary_buffer[0]->ssm = dst->ssm;
}


static void vj_perform_record_video_release(vj_record_video_frame_t *rv)
{
    int i;

    for(i = 0; i < 4; i++) {
        if(rv->planes[i]) {
            free(rv->planes[i]);
            rv->planes[i] = NULL;
        }
        rv->plane_size[i] = 0;
        rv->frame.data[i] = NULL;
    }

    atomic_store_int(&rv->valid, 0);
}

static int vj_perform_record_video_prepare(vj_record_video_frame_t *rv, VJFrame *src)
{
    int sizes[4] = { src->len, src->uv_len, src->uv_len, 0 };
    int i;
    int realloc_needed = 0;

    for(i = 0; i < 3; i++) {
        if(sizes[i] <= 0 || !src->data[i])
            return 0;
        if(!rv->planes[i] || rv->plane_size[i] != sizes[i])
            realloc_needed = 1;
    }

    if(realloc_needed) {
        vj_perform_record_video_release(rv);

        for(i = 0; i < 3; i++) {
            rv->planes[i] = (uint8_t*) vj_malloc((size_t)sizes[i]);
            if(!rv->planes[i]) {
                vj_perform_record_video_release(rv);
                return 0;
            }
            rv->plane_size[i] = sizes[i];
        }
    }

    rv->frame = *src;
    for(i = 0; i < 3; i++)
        rv->frame.data[i] = rv->planes[i];
    rv->frame.data[3] = NULL;

    return 1;
}

static int vj_perform_record_presented_video_frame(veejay_t *info, VJFrame *src)
{
    performer_global_t *g;
    performer_t *p;
    video_recording_setup *rec;
    vj_record_video_frame_t *rv;
    int sizes[4];

    if(!info->recording || !src)
        return 0;

    g = (performer_global_t*) info->performer;
    p = g ? g->A : NULL;
    if(!p || !p->pvar_.enc_active)
        return 0;

    rec = info->recording;
    rv = &rec->video;

    if(!vj_perform_record_video_prepare(rv, src)) {
        veejay_msg(VEEJAY_MSG_ERROR, "[REC] Failed to allocate presented-frame recorder tap");
        return 0;
    }

    sizes[0] = src->len;
    sizes[1] = src->uv_len;
    sizes[2] = src->uv_len;
    sizes[3] = 0;

    vj_frame_copy(src->data, rv->frame.data, sizes);

    rv->pix_fmt = info->pixel_format;
    rv->width = src->width;
    rv->height = src->height;
    atomic_store_long_long(&rv->display_seq, atomic_load_long_long(&info->settings->display_frame.seq));
    atomic_store_long_long(&rv->source_frame, atomic_load_long_long(&info->settings->current_frame_num));
    atomic_store_int(&rv->sample_id, info->uc ? info->uc->sample_id : 0);
    atomic_store_int(&rv->playback_mode, info->uc ? info->uc->playback_mode : 0);
    atomic_store_int(&rv->playback_speed,
                     atomic_load_int(&info->settings->current_playback_speed));
    __sync_synchronize();
    atomic_store_int(&rv->valid, 1);
    atomic_add_and_fetch_long_long(&rec->video_writes, 1);

    return 1;
}

static int vj_perform_record_latest_video_frame_for(veejay_t *info, int id, int mode, uint8_t *frame[4])
{
    vj_record_video_frame_t *rv;

    if(!info->recording)
        return 0;

    rv = &info->recording->video;
    if(!atomic_load_int(&rv->valid))
        return 0;

    if(id > 0 && atomic_load_int(&rv->sample_id) != id)
        return 0;

    if(mode >= 0 && atomic_load_int(&rv->playback_mode) != mode)
        return 0;

    frame[0] = rv->frame.data[0];
    frame[1] = rv->frame.data[1];
    frame[2] = rv->frame.data[2];
    frame[3] = NULL;

    return frame[0] && frame[1] && frame[2];
}


static editlist *vj_perform_record_audio_editlist(veejay_t *info)
{
    editlist *el = info->current_edit_list;

    if(!el)
        el = info->edit_list;

    return el;
}

static void vj_perform_record_audio_clock_reset(performer_t *p)
{
    if(!p)
        return;

    p->audio_rec_frame_index = 0;
    p->audio_rec_rate_key = 0;
    p->audio_rec_fps_key = 0.0;
}

static double vj_perform_record_audio_record_fps(veejay_t *info, editlist *el)
{
    double fps = 0.0;

    if(info && info->effect_frame1 && info->effect_frame1->fps > 0.0f)
        fps = info->effect_frame1->fps;
    else if(info && info->recording && atomic_load_int(&info->recording->video.valid) &&
            info->recording->video.frame.fps > 0.0f)
        fps = info->recording->video.frame.fps;
    else if(info && info->settings && info->settings->output_fps > 0.0f)
        fps = info->settings->output_fps;
    else if(el && el->video_fps > 0.0)
        fps = el->video_fps;

    return fps;
}

#ifdef HAVE_JACK
static int vj_perform_record_external_policy_uses_monitor_tap(int policy, int sync_enabled, int sync_source, int sync_mode)
{
    return policy == VJ_RECORD_AUDIO_SOURCE_EXTERNAL &&
           sync_enabled &&
           vj_audio_sync_source_is_external_provider(sync_source) &&
           vj_audio_sync_mode_uses_external_playback(sync_mode);
}

static const char *vj_perform_record_external_tap_source_name(int sync_source, int sync_mode)
{
    if(sync_source == VJ_AUDIO_SYNC_SOURCE_WAV_FILE) {
        switch(sync_mode) {
            case VJ_AUDIO_SYNC_MODE_MONITOR:           return "monitor-wav";
            case VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY: return "monitor-trickplay-wav";
            case VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE:      return "tempo-bridge-wav";
            case VJ_AUDIO_SYNC_MODE_TRACK_ALIGN:       return "track-align-wav";
            default:                                   return "external-playback-wav";
        }
    }

    if(sync_source == VJ_AUDIO_SYNC_SOURCE_PUSH) {
        switch(sync_mode) {
            case VJ_AUDIO_SYNC_MODE_MONITOR:           return "monitor-push";
            case VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY: return "monitor-trickplay-push";
            case VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE:      return "tempo-bridge-push";
            case VJ_AUDIO_SYNC_MODE_TRACK_ALIGN:       return "track-align-push";
            default:                                   return "external-playback-push";
        }
    }

    switch(sync_mode) {
        case VJ_AUDIO_SYNC_MODE_MONITOR:           return "monitor-jack";
        case VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY: return "monitor-trickplay-jack";
        case VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE:      return "tempo-bridge-jack";
        case VJ_AUDIO_SYNC_MODE_TRACK_ALIGN:       return "track-align-jack";
        default:                                   return "external-playback-jack";
    }
}

#endif

static int vj_perform_record_audio_expected_frames(veejay_t *info, editlist *el, performer_t *p)
{
    double start;
    double end;
    double rec_fps;
    long long a;
    long long b;

    if(!el || !p || el->audio_rate <= 0)
        return 0;

    rec_fps = vj_perform_record_audio_record_fps(info, el);
    if(rec_fps <= 0.0)
        return 0;

    if(p->audio_rec_rate_key != el->audio_rate || p->audio_rec_fps_key <= 0.0 ||
       fabs(p->audio_rec_fps_key - rec_fps) > 1e-6)
    {
        p->audio_rec_frame_index = 0;
        p->audio_rec_rate_key = el->audio_rate;
        p->audio_rec_fps_key = rec_fps;
    }

    start = ((double)p->audio_rec_frame_index * (double)el->audio_rate) / p->audio_rec_fps_key;
    end = ((double)(p->audio_rec_frame_index + 1) * (double)el->audio_rate) / p->audio_rec_fps_key;

    a = (long long)floor(start);
    b = (long long)floor(end);

    p->audio_rec_frame_index++;

    if(b <= a)
        return 1;

    return (int)(b - a);
}

const char *vj_perform_record_effective_audio_source_name(veejay_t *info)
{
#ifndef HAVE_JACK
    (void)info;
    return "none";
#else
    video_playback_setup *settings;
    int policy;
    int sync_enabled;
    int sync_source;
    int sync_mode;

    settings = info->settings;
    policy = atomic_load_int(&settings->record_audio_source);
    sync_enabled = vj_audio_sync_is_enabled(&settings->audio_sync);
    sync_source = atomic_load_int(&settings->audio_sync.source);
    sync_mode = atomic_load_int(&settings->audio_sync.mode);

    if(policy == VJ_RECORD_AUDIO_SOURCE_SILENCE)
        return "silence";

    if(sync_enabled && sync_source == VJ_AUDIO_SYNC_SOURCE_NONE)
        return "silence";

    if(vj_perform_record_external_policy_uses_monitor_tap(policy,
                                                       sync_enabled,
                                                       sync_source,
                                                       sync_mode))
        return vj_perform_record_external_tap_source_name(sync_source, sync_mode);

    if(policy == VJ_RECORD_AUDIO_SOURCE_EXTERNAL) {
        switch(sync_source) {
            case VJ_AUDIO_SYNC_SOURCE_JACK:     return "sync-jack";
            case VJ_AUDIO_SYNC_SOURCE_WAV_FILE: return "sync-wav";
            case VJ_AUDIO_SYNC_SOURCE_PUSH:     return "sync-push";
            case VJ_AUDIO_SYNC_SOURCE_NONE:     return "silence";
            default:                            return "sync-source";
        }
    }

    if(vj_audio_playback_is_silent_stream(info))
        return "silence";

    if(policy == VJ_RECORD_AUDIO_SOURCE_ORIGINAL)
        return "original";

    if(sync_enabled &&
       sync_source == VJ_AUDIO_SYNC_SOURCE_JACK &&
       vj_audio_sync_mode_is_clean_monitor(sync_mode))
        return "monitor-jack";

    return "output-tap";
#endif
}

static int vj_perform_record_audio_frame(
    veejay_t *info,
    performer_t *p
) {
    editlist *el = vj_perform_record_audio_editlist(info);
    int wanted_frames = vj_perform_record_audio_expected_frames(info, el, p);
    int frame_bytes = el ? el->audio_bps : 0;

    if(wanted_frames <= 0 || frame_bytes <= 0)
        return 0;

#ifdef HAVE_JACK
    video_playback_setup *settings = info->settings;
    int policy = atomic_load_int(&settings->record_audio_source);
    int sync_enabled = vj_audio_sync_is_enabled(&settings->audio_sync);
    int sync_source = atomic_load_int(&settings->audio_sync.source);
    int sync_mode = atomic_load_int(&settings->audio_sync.mode);
    int frames;

    if(policy == VJ_RECORD_AUDIO_SOURCE_SILENCE ||
       (sync_enabled && sync_source == VJ_AUDIO_SYNC_SOURCE_NONE))
    {
        veejay_memset(p->audio_rec_buffer, 0, (size_t)wanted_frames * (size_t)frame_bytes);
        if(info->recording)
            atomic_add_and_fetch_long_long(&info->recording->audio_silence_records, 1);
        return wanted_frames;
    }

    if(vj_perform_record_external_policy_uses_monitor_tap(policy,
                                                       sync_enabled,
                                                       sync_source,
                                                       sync_mode))
    {
        frames = vj_perform_record_sync_audio_tap_pop(
            info,
            p->audio_rec_buffer,
            wanted_frames,
            frame_bytes
        );

        static volatile int monitor_log_tick = 0;
        int tick = __sync_add_and_fetch(&monitor_log_tick, 1);
        if((tick & 63) == 1 && info->recording) {
            veejay_msg(VEEJAY_MSG_INFO,
                       "[AUDIO-REC] frame source=%s wanted_frames=%d got_frames=%d lav_samps=%d bytes=%d tap_source=%d tap_mode=%d under=%lld rate=%d rec_fps=%.3f",
                       vj_perform_record_external_tap_source_name(sync_source, sync_mode),
                       wanted_frames,
                       frames,
                       frames,
                       frames * frame_bytes,
                       atomic_load_int(&info->recording->sync_audio.last_source),
                       atomic_load_int(&info->recording->sync_audio.last_mode),
                       atomic_load_long_long(&info->recording->sync_audio.underruns),
                       el->audio_rate,
                       vj_perform_record_audio_record_fps(info, el));
        }

        if(info->recording)
            atomic_add_and_fetch_long_long(&info->recording->audio_records, 1);
        return frames;
    }

    if(policy == VJ_RECORD_AUDIO_SOURCE_EXTERNAL)
    {
        frames = vj_audio_sync_copy_record_audio(
            &settings->audio_sync,
            p->audio_rec_buffer,
            wanted_frames,
            frame_bytes,
            el->audio_chans,
            el->audio_rate
        );

        if(frames < wanted_frames) {
            veejay_memset(p->audio_rec_buffer + ((size_t)frames * (size_t)frame_bytes),
                          0,
                          (size_t)(wanted_frames - frames) * (size_t)frame_bytes);
            if(info->recording)
                atomic_add_and_fetch_long_long(&info->recording->audio_silence_records, 1);
        }

        if(info->recording)
            atomic_add_and_fetch_long_long(&info->recording->audio_records, 1);

        return wanted_frames;
    }

    if(sync_enabled &&
       sync_source == VJ_AUDIO_SYNC_SOURCE_JACK &&
       vj_audio_sync_mode_is_clean_monitor(sync_mode))
    {
        frames = vj_perform_record_sync_audio_tap_pop(
            info,
            p->audio_rec_buffer,
            wanted_frames,
            frame_bytes
        );

        static volatile int sync_log_tick = 0;
        int tick = __sync_add_and_fetch(&sync_log_tick, 1);
        if((tick & 63) == 1 && info->recording) {
            veejay_msg(VEEJAY_MSG_INFO,
                       "[AUDIO-REC] frame source=passthrough-monitor wanted_frames=%d got_frames=%d lav_samps=%d bytes=%d source=%d mode=%d under=%lld rate=%d fps=%.3f",
                       wanted_frames,
                       frames,
                       frames,
                       frames * frame_bytes,
                       atomic_load_int(&info->recording->sync_audio.last_source),
                       atomic_load_int(&info->recording->sync_audio.last_mode),
                       atomic_load_long_long(&info->recording->sync_audio.underruns),
                       el->audio_rate,
                       el->video_fps);
        }

        if(info->recording)
            atomic_add_and_fetch_long_long(&info->recording->audio_records, 1);
        return frames;
    }

    if(vj_audio_playback_is_silent_stream(info))
    {
        veejay_memset(p->audio_rec_buffer, 0, (size_t)wanted_frames * (size_t)frame_bytes);
        if(info->recording)
            atomic_add_and_fetch_long_long(&info->recording->audio_silence_records, 1);
        return wanted_frames;
    }

    frames = vj_perform_record_output_audio_tap_pop(
        info,
        p->audio_rec_buffer,
        wanted_frames,
        frame_bytes
    );

    if(info->recording)
        atomic_add_and_fetch_long_long(&info->recording->audio_records, 1);

    return frames;
#else
    (void)p;
    return 0;
#endif
}

/* Is the audio of the recorder's next frame complete? The audio thread fills
   the taps a block at a time, not in step with the frames, and can be a
   little late; the other sources are read at once. */
static int vj_perform_record_audio_frame_ready(veejay_t *info, performer_t *p, long long display_seq)
{
#ifdef HAVE_JACK
    editlist *el = vj_perform_record_audio_editlist(info);
    const long long index = p->audio_rec_frame_index;
    const int rate_key = p->audio_rec_rate_key;
    const double fps_key = p->audio_rec_fps_key;
    int wanted_frames = vj_perform_record_audio_expected_frames(info, el, p);
    int frame_bytes = el ? el->audio_bps : 0;
    video_playback_setup *settings = info->settings;
    int policy = atomic_load_int(&settings->record_audio_source);
    int sync_enabled = vj_audio_sync_is_enabled(&settings->audio_sync);
    int sync_source = atomic_load_int(&settings->audio_sync.source);
    int sync_mode = atomic_load_int(&settings->audio_sync.mode);

    /* a look ahead: the frame is counted when it is taken */
    p->audio_rec_frame_index = index;
    p->audio_rec_rate_key = rate_key;
    p->audio_rec_fps_key = fps_key;

    if(!info->recording || wanted_frames <= 0 || frame_bytes <= 0)
        return 1;
    if(policy == VJ_RECORD_AUDIO_SOURCE_SILENCE ||
       (sync_enabled && sync_source == VJ_AUDIO_SYNC_SOURCE_NONE))
        return 1;
    if(vj_perform_record_external_policy_uses_monitor_tap(policy, sync_enabled, sync_source, sync_mode))
        return vj_audio_record_tap_ready(&info->recording->sync_audio, wanted_frames, frame_bytes, display_seq);
    if(policy == VJ_RECORD_AUDIO_SOURCE_EXTERNAL)
        return 1;
    if(sync_enabled && sync_source == VJ_AUDIO_SYNC_SOURCE_JACK &&
       vj_audio_sync_mode_is_clean_monitor(sync_mode))
        return vj_audio_record_tap_ready(&info->recording->sync_audio, wanted_frames, frame_bytes, display_seq);
    if(vj_audio_playback_is_silent_stream(info))
        return 1;
    return vj_audio_record_tap_ready(&info->recording->output_audio, wanted_frames, frame_bytes, display_seq);
#else
    (void)info;
    (void)p;
    return 1;
#endif
}

/* The recorder's frames wait here for their audio: a frame is written once
   the audio of that frame is complete, or when VJ_RECORD_QUEUE_FRAMES newer
   frames wait behind it, and then the part of its audio still missing is
   silence. The picture is copied, the recording runs that many frames
   later, the live output does not. */
#define VJ_RECORD_QUEUE_FRAMES 3

static struct
{
    uint8_t *buf;
    size_t len;
    size_t uv_len;
    long long seq[VJ_RECORD_QUEUE_FRAMES + 1];   /* display seq of each frame */
    int head;
    int count;
    int owner;          /* the recording the frames are of: id, negative for a stream */
} vj_record_queue;

static void vj_perform_record_queue_clear(void)
{
    vj_record_queue.head = 0;
    vj_record_queue.count = 0;
}

static int vj_perform_record_queue_push(veejay_t *info, int owner, uint8_t *frame[4])
{
    const int slots = VJ_RECORD_QUEUE_FRAMES + 1;
    size_t len, uv_len;
    uint8_t *dst;

    if(vj_record_queue.owner != owner) {
        vj_perform_record_queue_clear();
        vj_record_queue.owner = owner;
    }

    if(!info->effect_frame1 || info->effect_frame1->len <= 0)
        return 0;
    len = (size_t)info->effect_frame1->len;
    uv_len = (size_t)info->effect_frame1->uv_len;

    if(!vj_record_queue.buf || vj_record_queue.len != len || vj_record_queue.uv_len != uv_len) {
        free(vj_record_queue.buf);
        vj_record_queue.buf = (uint8_t*)vj_malloc((len + uv_len * 2) * (size_t)slots);
        vj_record_queue.len = len;
        vj_record_queue.uv_len = uv_len;
        vj_perform_record_queue_clear();
        if(!vj_record_queue.buf)
            return 0;
    }
    if(vj_record_queue.count >= slots)
        return 0;

    dst = vj_record_queue.buf +
          (size_t)((vj_record_queue.head + vj_record_queue.count) % slots) * (len + uv_len * 2);
    veejay_memcpy(dst, frame[0], len);
    veejay_memcpy(dst + len, frame[1], uv_len);
    veejay_memcpy(dst + len + uv_len, frame[2], uv_len);
    vj_record_queue.seq[(vj_record_queue.head + vj_record_queue.count) % slots] =
        info->recording ? atomic_load_long_long(&info->recording->video.display_seq) : -1;
    vj_record_queue.count++;
    return 1;
}

/* the oldest frame that waits, if it is to be written now */
static int vj_perform_record_queue_next(veejay_t *info, performer_t *p, int with_audio, uint8_t *frame[4])
{
    const size_t stride = vj_record_queue.len + vj_record_queue.uv_len * 2;
    uint8_t *src;

    if(vj_record_queue.count <= 0)
        return 0;
    if(with_audio && vj_record_queue.count <= VJ_RECORD_QUEUE_FRAMES &&
       !vj_perform_record_audio_frame_ready(info, p, vj_record_queue.seq[vj_record_queue.head]))
        return 0;

    src = vj_record_queue.buf + (size_t)vj_record_queue.head * stride;
    frame[0] = src;
    frame[1] = src + vj_record_queue.len;
    frame[2] = src + vj_record_queue.len + vj_record_queue.uv_len;
    frame[3] = NULL;
    return 1;
}

static void vj_perform_record_queue_pop(void)
{
    if(vj_record_queue.count <= 0)
        return;
    vj_record_queue.head = (vj_record_queue.head + 1) % (VJ_RECORD_QUEUE_FRAMES + 1);
    vj_record_queue.count--;
}

void vj_perform_record_audio_source_reset(veejay_t *info)
{
    performer_global_t *g = (performer_global_t*)info->performer;

    vj_perform_record_queue_clear();

    if(g) {
        vj_perform_record_audio_clock_reset(g->A);
        vj_perform_record_audio_clock_reset(g->B);
    }

#ifdef HAVE_JACK
    vj_perform_record_output_audio_tap_reset(info);
    vj_perform_record_sync_audio_tap_reset(info);
    vj_audio_sync_reset_record_reader(&info->settings->audio_sync);
#endif
}

static int vj_perform_render_sample_frame(
    veejay_t *info,
    performer_t *p,
    uint8_t *frame[4],
    int sample,
    int type
) {
    int audio_len = 0;

    if(type == 0 && info->audio == AUDIO_PLAY) {
        audio_len = vj_perform_record_audio_frame(info, p);
    }

    return sample_record_frame(
        sample,
        frame,
        p->audio_rec_buffer,
        audio_len,
        info->pixel_format
    );
}

static int vj_perform_render_offline_tag_frame(veejay_t *info)
{
    performer_global_t *g = (performer_global_t*) info->performer;
    int stream_id = info->settings->offline_tag_id;
    uint8_t *frame[4];

    if(info->uc &&
       info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG &&
       info->uc->sample_id == stream_id &&
       vj_perform_record_latest_video_frame_for(info, stream_id, VJ_PLAYBACK_MODE_TAG, frame))
    {
        return vj_tag_record_frame(stream_id,
                                   frame,
                                   NULL,
                                   0,
                                   info->pixel_format);
    }

    if(vj_tag_get_active(stream_id) == 0)
        vj_tag_enable(stream_id);

    if(vj_perform_tag_get_frame_cached(info, g->A, stream_id, g->offline_frame, NULL, NULL, NULL) <= 0)
        return -1;

    return vj_tag_record_frame(stream_id,
                               g->offline_frame->data,
                               NULL,
                               0,
                               info->pixel_format);
}

static int vj_perform_render_tag_frame(veejay_t *info, uint8_t *frame[4])
{
    performer_global_t *g = (performer_global_t*) info->performer;
    performer_t *p = g->A;
    int audio_len = 0;

    if(info->audio == AUDIO_PLAY)
        audio_len = vj_perform_record_audio_frame(info, p);

    return vj_tag_record_frame(info->uc->sample_id,
                               frame,
                               audio_len > 0 ? p->audio_rec_buffer : NULL,
                               audio_len,
                               info->pixel_format);
}

int vj_perform_commit_offline_recording(veejay_t *info, int id, char *recording)
{
    sample_info *sample = NULL;
    if( id > 0 ) {
        sample = sample_get(id);
        if(!sample) {
            veejay_msg(VEEJAY_MSG_ERROR, "Sample %d no longer exists, creating new sample for recording", id);
            id = 0;
        }
    }

    int new_id = -1;

    if( id > 0 && sample != NULL ) {
        long end_pos = sample->last_frame;
        const int had_marker = (sample->marker_end > 0 && sample->marker_start >= 0);
        const int marker_start = sample->marker_start;
        const int marker_end = sample->marker_end;

        new_id = veejay_edit_addmovie_sample( info, recording, id );
        if(new_id != -1) {
            if(end_pos < sample->last_frame) {
                if(!had_marker) {
                    sample_set_startframe(id, end_pos);
                }
                else {
                    veejay_msg(VEEJAY_MSG_DEBUG,
                               "Sample %d marker preserved while appending recording (%d - %d)",
                               id, marker_start, marker_end);
                }
            }
            veejay_msg(VEEJAY_MSG_DEBUG, "Sample position set to %d - %d to loop newly recorded video %s",
                    sample_get_startFrame(id), sample_get_endFrame(id), recording );
        }
        else {
            veejay_msg(VEEJAY_MSG_ERROR,"Failed to add recording %s to EditList", recording);
        }
    }

    if( id == 0 ) {
        new_id = veejay_edit_addmovie_sample(info, recording, 0 );
        if(new_id != -1) {
            veejay_msg(VEEJAY_MSG_DEBUG, "Added recording %s to new sample", recording);
        }
        else {
            veejay_msg(VEEJAY_MSG_ERROR, "Failed to add recording %s to EditList", recording );
        }
    }

    return new_id;
}

static int vj_perform_record_offline_commit_single(veejay_t *info)
{
    char filename[2048];
    int stream_id = info->settings->offline_tag_id;
    int n_id = 0;
    if(vj_tag_get_encoded_file(stream_id, filename))
    {
        int df = vj_event_get_video_format();
        int id = 0;

        if(info->settings->offline_linked_sample_id == -1 ) {
            id = 0;
            veejay_msg(VEEJAY_MSG_INFO, "Adding recorded video file %s to a new sample", filename);
        }
        else {
            id = info->settings->offline_linked_sample_id;
            veejay_msg(VEEJAY_MSG_INFO, "Appending recorded video file %s to sample %d", filename, id );
        }

        if( df == ENCODER_YUV4MPEG || df == ENCODER_YUV4MPEG420 ) {
            if(info->settings->offline_linked_sample_id > 0) {
                veejay_msg(VEEJAY_MSG_WARNING, "Cannot append to a yuv4mpeg stream (change recording format)");
            }
            n_id = veejay_create_tag( info, VJ_TAG_TYPE_YUV4MPEG,filename,info->nstreams,0,0 );
        } else {

            n_id = vj_perform_commit_offline_recording( info, id, filename );
            if(n_id > 0 && info->settings->offline_linked_sample_id == -1) {
                char title[64];
                snprintf(title, sizeof(title), "Stream %d rec", stream_id);
                sample_set_description(n_id, title);
            }
            veejay_msg(VEEJAY_MSG_INFO, "Sample %d has new video data", n_id );
        }

        return n_id;
    }

    return 0;
}

static int vj_perform_record_commit_single(veejay_t *info)
{
    char filename[1024];

    if( info->seq->active && info->seq->rec_id ) {
            int id = 0;
            if( sample_get_encoded_file( info->seq->rec_id, filename ) ) {
                int df = vj_event_get_video_format();
                if ( df == ENCODER_YUV4MPEG || df == ENCODER_YUV4MPEG420 ) {
                    id = veejay_create_tag( info, VJ_TAG_TYPE_YUV4MPEG,filename,info->nstreams,0,0 );
                }
                else {
                    id = veejay_edit_addmovie_sample(info,filename,0);
                }

                if( id <= 0 ) {
                    veejay_msg(VEEJAY_MSG_ERROR, "Error trying to add %s as a sample", filename);
                }

            }
            return id;
    }
    else {
        if(info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        {
            if(sample_get_encoded_file(info->uc->sample_id, filename))
            {
                int df = vj_event_get_video_format();
                int id = 0;
                if ( df == ENCODER_YUV4MPEG || df == ENCODER_YUV4MPEG420 ) {
                    id = veejay_create_tag( info, VJ_TAG_TYPE_YUV4MPEG,filename,info->nstreams,0,0 );
                }
                else
                {
                    id = veejay_edit_addmovie_sample(info,filename, 0 );
                }
                if(id <= 0)
                {
                    veejay_msg(VEEJAY_MSG_ERROR, "Error trying to add %s as sample or stream", filename);
                    return 0;
                }
                return id;
            }
        }

        if(info->uc->playback_mode==VJ_PLAYBACK_MODE_TAG)
        {
            int stream_id = info->uc->sample_id;
            if(vj_tag_get_encoded_file(stream_id, filename))
            {
                int df = vj_event_get_video_format();
                int id = 0;
                if( df == ENCODER_YUV4MPEG || df == ENCODER_YUV4MPEG420 ) {
                    id = veejay_create_tag( info, VJ_TAG_TYPE_YUV4MPEG,filename,info->nstreams,0,0 );
                } else {
                    id = veejay_edit_addmovie_sample(info, filename, 0);
                }
                if( id <= 0 )
                {
                    veejay_msg(VEEJAY_MSG_ERROR, "Adding file %s to new sample", filename);
                    return 0;
                }
                return id;
            }
        }
    }
    return 0;
}

void vj_perform_start_offline_recorder(veejay_t *v, int rec_format, int stream_id, int duration, int autoplay, int sample_id)
{
    char tmp[2048];
    char prefix[40];

    if(rec_format==-1)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "No video recording format selected");
        return;
    }

    snprintf(prefix,sizeof(prefix),"stream-%02d", stream_id);

    if(!veejay_create_temp_file(prefix, tmp ))
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Error creating temporary file %s. Unable to start offline recorder", tmp);
        return;
    }

    veejay_msg(VEEJAY_MSG_DEBUG, "Created temporary file %s", tmp );

    if( vj_tag_init_encoder(stream_id, tmp, rec_format,duration) )
    {
        video_playback_setup *s = v->settings;
        s->offline_record = 1;
        s->offline_tag_id = stream_id;
        s->offline_created_sample = autoplay;
        s->offline_linked_sample_id = ( sample_exists(sample_id) ? sample_id: -1 );

        veejay_msg(VEEJAY_MSG_INFO,
                   "[OFFLINE-REC] start stream=%d frames=%d format=%s video-only linked-sample=%d autoplay=%d",
                   stream_id,
                   duration,
                   vj_avcodec_get_encoder_name(rec_format),
                   s->offline_linked_sample_id,
                   autoplay);

        if(v->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE && s->offline_linked_sample_id > 0 ) {
            sample_set_offline_recorder( v->uc->sample_id, duration, stream_id, rec_format );
        }
    }
    else
    {
       veejay_msg(VEEJAY_MSG_ERROR, "Error starting offline recorder stream %d",stream_id);
    }
}

void vj_perform_record_offline_disarm(veejay_t *info);

void vj_perform_record_offline_stop(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    int df = vj_event_get_video_format();

    int stream_id = settings->offline_tag_id;
    int play = settings->offline_created_sample;

    vj_tag_reset_encoder(stream_id);
    vj_tag_reset_autosplit(stream_id);

    if( play ) {
        if(df != ENCODER_YUV4MPEG && df != ENCODER_YUV4MPEG420)
        {
            info->uc->playback_mode = VJ_PLAYBACK_MODE_SAMPLE;
            int id = sample_highest_valid_id();
            veejay_set_sample(info, id );
            if( id > 0 ) {
                veejay_msg(VEEJAY_MSG_INFO, "Autoplaying new sample %d",id);
            }
        }
        else {

            veejay_msg(VEEJAY_MSG_INFO, "Completed offline recording");
        }
    }

    vj_perform_record_buffer_free(info->performer);

    if( settings->offline_linked_sample_id > 0 ) {
        int n_frames = 0;
        int linked_id = 0;
        int rec_format = 0;
        sample_get_offline_recorder( settings->offline_linked_sample_id, &n_frames, &linked_id, &rec_format );
        vj_perform_start_offline_recorder(info, rec_format, linked_id, n_frames, 0, settings->offline_linked_sample_id );
    }
    else {
        vj_perform_record_offline_disarm(info);
    }

}

void vj_perform_record_offline_disarm(veejay_t *info)
{
    video_playback_setup *settings;
    int stream_id;

    settings = info->settings;
    stream_id = settings->offline_tag_id;

    if(stream_id > 0) {
        vj_tag_reset_encoder(stream_id);
        vj_tag_reset_autosplit(stream_id);
    }

    vj_perform_record_buffer_free(info->performer);

    settings->offline_record = 0;
    settings->offline_created_sample = 0;
    settings->offline_tag_id = 0;
    settings->offline_linked_sample_id = -1;
}

void vj_perform_record_stop(veejay_t *info)
{
 video_playback_setup *settings = info->settings;
 int df = vj_event_get_video_format();

 if(info->recording)
     atomic_store_int(&info->recording->video.valid, 0);
 vj_perform_record_queue_clear();

 if(info->uc->playback_mode==VJ_PLAYBACK_MODE_SAMPLE || ( info->seq->active && info->seq->rec_id > 0 ))
 {
     int rec_sample = (info->seq->rec_id > 0 ? info->seq->rec_id : info->uc->sample_id);
     sample_reset_encoder(rec_sample);
     sample_reset_autosplit(rec_sample);
     if( settings->sample_record && settings->sample_record_switch)
     {
        settings->sample_record_switch = 0;
        if( df != ENCODER_YUV4MPEG && df != ENCODER_YUV4MPEG420 ) {
            int id = sample_highest_valid_id();
            veejay_set_sample( info,id);
            if(id > 0 ) {
                veejay_msg(VEEJAY_MSG_INFO, "Autoplaying new sample %d",id);
            }
        } else {
            veejay_msg(VEEJAY_MSG_WARNING, "Not autoplaying new streams");
        }
     }
     settings->sample_record = 0;
     settings->sample_record_switch =0;
     settings->render_list = 0;

     info->seq->rec_id = 0;

 }
 else if(info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG)
 {
    int stream_id = info->uc->sample_id;
    int play = settings->tag_record_switch;
    vj_tag_reset_encoder(stream_id);
    vj_tag_reset_autosplit(stream_id);

    settings->tag_record = 0;
    settings->tag_record_switch = 0;

    if(play)
    {
        if(df != ENCODER_YUV4MPEG && df != ENCODER_YUV4MPEG420)
        {
            info->uc->playback_mode = VJ_PLAYBACK_MODE_SAMPLE;
            int id = sample_highest_valid_id();
            if( id > 0 ) {
                veejay_set_sample(info, id );
                veejay_msg(VEEJAY_MSG_INFO, "Autoplaying new sample %d",id);
            }
        }
        else {

            veejay_msg(VEEJAY_MSG_WARNING, "Not autoplaying new streams");
        }
    }
  }
}

/* what a written frame tells the sample recorder: 1 while it records on */
static int vj_perform_record_sample_result(veejay_t *info, int sample, int res)
{
    if( res == 2 )
    {
        int df = vj_event_get_video_format();
        long frames_left = sample_get_frames_left(sample);

        sample_stop_encoder(sample);
        vj_audio_mux_record_committed(info, sample, vj_perform_record_commit_single(info));
        sample_reset_encoder(sample);

        if(frames_left > 0) {
            if(sample_init_encoder(sample, NULL, df, info->effect_frame1, info->current_edit_list, frames_left) != 1) {
                veejay_msg(VEEJAY_MSG_WARNING, "Error while auto splitting sample recorder");
                vj_perform_record_stop(info);
                return 0;
            }
        }
        else {
            sample_reset_autosplit(sample);
            vj_perform_record_stop(info);
            return 0;
        }
        return 1;
     }

    if( res == 1)
    {
        sample_stop_encoder( sample );

        vj_audio_mux_record_committed(info, sample, vj_perform_record_commit_single( info ));
        vj_perform_record_stop(info);
        return 0;
     }

     if( res == -1)
     {
        sample_stop_encoder(sample);
        vj_perform_record_stop(info);
        return 0;
     }
     return 1;
}

void vj_perform_record_sample_frame(veejay_t *info, int sample, int type) {
    uint8_t *frame[4];
    performer_global_t *g = (performer_global_t*) info->performer;
    performer_t *p = g->A;
    const int with_audio = (type == 0 && info->audio == AUDIO_PLAY);

    if(!vj_perform_record_latest_video_frame_for(info, sample, VJ_PLAYBACK_MODE_SAMPLE, frame)) {
        frame[0] = p->primary_buffer[0]->Y;
        frame[1] = p->primary_buffer[0]->Cb;
        frame[2] = p->primary_buffer[0]->Cr;
        frame[3] = NULL;
    }

    vj_audio_mux_record_frame(info, sample);
    if(info->recording)
        atomic_add_and_fetch_long_long(&info->recording->video_records, 1);

    if(!vj_perform_record_queue_push(info, sample, frame)) {
        /* no room to wait: written at once */
        vj_perform_record_queue_clear();
        vj_perform_record_sample_result(info, sample, vj_perform_render_sample_frame(info, p, frame, sample, type));
        return;
    }

    while(vj_perform_record_queue_next(info, p, with_audio, frame)) {
        int res = vj_perform_render_sample_frame(info, p, frame, sample, type);
        vj_perform_record_queue_pop();
        if(!vj_perform_record_sample_result(info, sample, res)) {
            vj_perform_record_queue_clear();
            break;
        }
    }
}

void vj_perform_record_offline_tag_frame(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    int res = 1;
    int stream_id = settings->offline_tag_id;
    performer_global_t *g = (performer_global_t*) info->performer;

    if( g->offline_frame == NULL ) {
        if(vj_perform_record_buffer_init(info) == 0) {
            veejay_msg(VEEJAY_MSG_ERROR, "Failed to allocate buffer for recorder");
            vj_tag_stop_encoder(stream_id);
            return;
        }
    }

    res = vj_perform_render_offline_tag_frame(info);

    if( res == 2)
    {
        int df = vj_event_get_video_format();
        long frames_left = vj_tag_get_frames_left(stream_id) ;

        vj_tag_stop_encoder( stream_id );
        int n = vj_perform_record_offline_commit_single( info );
        vj_tag_reset_encoder( stream_id );

        if(frames_left > 0 )
        {
            if( vj_tag_init_encoder( stream_id, NULL,
                df, frames_left)==-1)
            {
                veejay_msg(VEEJAY_MSG_WARNING,"Error while auto splitting");
            }
        }
        else
        {
            long len = vj_tag_get_total_frames(stream_id);

            veejay_msg(VEEJAY_MSG_DEBUG, "Added new sample %d of %ld frames",n,len);
            vj_tag_reset_encoder( stream_id );
            vj_tag_reset_autosplit( stream_id );
        }
     }

     if( res == 1)
     {
        vj_tag_stop_encoder(stream_id);
        vj_perform_record_offline_commit_single( info );
        vj_perform_record_offline_stop(info);
     }

     if( res == -1)
     {
        vj_tag_stop_encoder(stream_id);
        vj_perform_record_offline_stop(info);
     }
}

static int vj_perform_record_tag_result(veejay_t *info, int stream_id, int res)
{
    if( res == 2)
    {
        int df = vj_event_get_video_format();
        long frames_left = vj_tag_get_frames_left(stream_id) ;
        vj_tag_stop_encoder( stream_id );
        int n = vj_perform_record_commit_single( info );
        vj_tag_reset_encoder( stream_id );
        if(frames_left > 0 )
        {
            if( vj_tag_init_encoder( stream_id, NULL, df, frames_left)==-1)
            {
                veejay_msg(VEEJAY_MSG_WARNING,
                    "Error while auto splitting");
            }
        }
        else
        {
            long len = vj_tag_get_total_frames(stream_id);

            veejay_msg(VEEJAY_MSG_DEBUG, "Added new sample %d of %ld frames",n,len);
            vj_tag_reset_encoder( stream_id );
            vj_tag_reset_autosplit( stream_id );
        }
        return 1;
     }

     if( res == 1)
     {
        vj_tag_stop_encoder(stream_id);
        vj_perform_record_commit_single( info );
        vj_perform_record_stop(info);
        return 0;
     }

     if( res == -1)
     {
        vj_tag_stop_encoder(stream_id);
        vj_perform_record_stop(info);
        return 0;
     }
     return 1;
}

void vj_perform_record_tag_frame(veejay_t *info) {
    uint8_t *frame[4];
    int stream_id = info->uc->sample_id;
    performer_global_t *g = (performer_global_t*) info->performer;
    performer_t *p = g->A;
    const int with_audio = (info->audio == AUDIO_PLAY);

    if(!vj_perform_record_latest_video_frame_for(info, stream_id, VJ_PLAYBACK_MODE_TAG, frame)) {
        frame[0] = p->primary_buffer[0]->Y;
        frame[1] = p->primary_buffer[0]->Cb;
        frame[2] = p->primary_buffer[0]->Cr;
        frame[3] = NULL;
    }

    if(info->recording)
        atomic_add_and_fetch_long_long(&info->recording->video_records, 1);

    if(!vj_perform_record_queue_push(info, -stream_id, frame)) {
        vj_perform_record_queue_clear();
        vj_perform_record_tag_result(info, stream_id, vj_perform_render_tag_frame(info, frame));
        return;
    }

    while(vj_perform_record_queue_next(info, p, with_audio, frame)) {
        int res = vj_perform_render_tag_frame(info, frame);
        vj_perform_record_queue_pop();
        if(!vj_perform_record_tag_result(info, stream_id, res)) {
            vj_perform_record_queue_clear();
            break;
        }
    }
}

static void vj_perform_tag_fill_buffer(veejay_t *info, performer_t *p, VJFrame *dst, int sample_id)
{
    int error = 1;
    performer_global_t *g = (performer_global_t*) info->performer;
    int active = p->pvar_.active;
    video_playback_setup *settings = info->settings;

    if(info->settings->feedback && info->settings->feedback_stage > 1) {
        dst->data[0] = g->feedback_frame.data[0];
        dst->data[1] = g->feedback_frame.data[1];
        dst->data[2] = g->feedback_frame.data[2];
        dst->data[3] = g->feedback_frame.data[3];
        dst->ssm = g->feedback_frame.ssm;
    } else {
        dst->data[0] = p->primary_buffer[0]->Y;
        dst->data[1] = p->primary_buffer[0]->Cb;
        dst->data[2] = p->primary_buffer[0]->Cr;
        dst->data[3] = p->primary_buffer[0]->alpha;
    }

    if(settings && atomic_load_int(&settings->current_playback_speed) == 0) {
        p->primary_buffer[0]->ssm = dst->ssm;
        return;
    }

    if(!active)
        vj_tag_enable(sample_id);

    if(vj_perform_tag_get_frame_cached(info, p, sample_id, dst, NULL, p->stream_source_cache, &p->primary_buffer[0]->alpha_valid) > 0)
        error = 0;

    if(error == 1) {
        dummy_apply(dst, VJ_EFFECT_COLOR_BLACK);
        vj_perform_set_422(dst);
    }

    p->primary_buffer[0]->ssm = dst->ssm;
}

static void vj_perform_pre_chain(veejay_t *info, performer_t *p, VJFrame *frame, int *alpha_valid)
{
    int alpha_len = 0;

    p->temp_alpha_valid = 0;

    if(p->pvar_.fade_alpha &&
       vj_perform_alpha_prepare_a(info->settings, frame, alpha_valid))
    {
        alpha_len = frame->stride[3] * frame->height;
        p->temp_alpha_valid = 1;
    }

    vj_perform_copy3(frame->data, p->temp_buffer, frame->len,
                     frame->ssm ? frame->len : frame->uv_len, alpha_len);

    veejay_memcpy(&(p->temp_frame), frame, sizeof(VJFrame));
}

static  inline  void    vj_perform_supersample_chain( performer_t *p, subsample_mode_t sample_mode, VJFrame *frame )
{
    if( frame->ssm == p->temp_frame.ssm ) {
        return;
    }

    if( p->temp_frame.ssm == 0 && frame->ssm == 1 ) {
        chroma_supersample(sample_mode,&(p->temp_frame), p->temp_buffer );
        p->temp_frame.ssm = 1;
    }

    if( p->temp_frame.ssm == 1 && frame->ssm == 0 ) {
        chroma_subsample(sample_mode,&(p->temp_frame),p->temp_frame.data);
        p->temp_frame.ssm = 0;
    }
}

void    vj_perform_follow_fade(veejay_t *info, int status) {
    performer_global_t *g = (performer_global_t*) info->performer;
    performer_t *p = g->A;

    p->pvar_.follow_fade = status;
}

static int vj_perform_clamp255(int v)
{
    if(v < 0) return 0;
    if(v > 255) return 255;
    return v;
}

static int vj_perform_chain_fade_audio_signal(video_playback_setup *settings, int source)
{
#ifdef HAVE_JACK
    int q = 0;

    if(!settings || !vj_audio_beat_is_enabled(&settings->audio_beat))
        return 0;

    switch(source) {
        case VJ_CHAIN_FADE_AUDIO_ENVELOPE:
            q = atomic_load_int(&settings->audio_beat.envelope_q15);
            break;
        case VJ_CHAIN_FADE_AUDIO_TRANSIENT:
            return vj_perform_clamp255(atomic_load_int(&settings->audio_beat.transient_q8));
        case VJ_CHAIN_FADE_AUDIO_FLUX:
            q = atomic_load_int(&settings->audio_beat.flux_q15);
            break;
        case VJ_CHAIN_FADE_AUDIO_PULSE:
        case VJ_CHAIN_FADE_AUDIO_GATE_SRC:
            q = atomic_load_int(&settings->audio_beat.beat_toggle_q15);
            break;
        case VJ_CHAIN_FADE_AUDIO_LEVEL:
        default:
            q = atomic_load_int(&settings->audio_beat.level_q15);
            break;
    }

    if(q < 0) q = 0;
    if(q > 32767) q = 32767;
    return (q * 255 + 16383) / 32767;
#else
    (void)settings;
    (void)source;
    return 0;
#endif
}

static int vj_perform_chain_fade_audio_modulate(veejay_t *info, int sample_id, int source_type, int opacity)
{
    int mode = VJ_CHAIN_FADE_AUDIO_OFF;
    int source = VJ_CHAIN_FADE_AUDIO_LEVEL;
    int amount = 0;
    int sig = 0;

    if(source_type == VJ_PLAYBACK_MODE_SAMPLE)
        sample_chain_fade_audio_get(sample_id, &mode, &source, &amount);
    else if(source_type == VJ_PLAYBACK_MODE_TAG)
        vj_tag_chain_fade_audio_get(sample_id, &mode, &source, &amount);

    if(mode == VJ_CHAIN_FADE_AUDIO_OFF || amount <= 0)
        return vj_perform_clamp255(opacity);

    sig = vj_perform_chain_fade_audio_signal(info ? info->settings : NULL, source);
    amount = vj_perform_clamp255(amount);

    switch(mode) {
        case VJ_CHAIN_FADE_AUDIO_ADD:
            opacity += ((sig - 128) * amount) / 255;
            break;
        case VJ_CHAIN_FADE_AUDIO_DUCK:
            opacity -= (sig * amount) / 255;
            break;
        case VJ_CHAIN_FADE_AUDIO_MULTIPLY:
            opacity = (opacity * ((255 - amount) + ((sig * amount) / 255))) / 255;
            break;
        case VJ_CHAIN_FADE_AUDIO_GATE:
            if(sig < 128)
                opacity = (opacity * (255 - amount)) / 255;
            break;
        default:
            break;
    }

    return vj_perform_clamp255(opacity);
}

static int vj_perform_post_chain_sample(veejay_t *info,performer_t *p, VJFrame *frame, int sample_id)
{
    int opacity;
    int mode   = p->pvar_.fader_active;
    int follow = 0;
    int fade_alpha_method = p->pvar_.fade_alpha;

    if(mode == SAMPLE_FADER_MANUAL)
        opacity = (int) sample_get_fader_val(sample_id);
    else if(mode == SAMPLE_FADER_CURVE) {
        int kf_opacity = 0;
        long long n_frame = vj_perform_fx_frame(info, sample_id, VJ_PLAYBACK_MODE_SAMPLE);
        if(sample_chain_fade_get_value(sample_id, n_frame, &kf_opacity))
            opacity = kf_opacity;
        else
            opacity = (int) sample_get_fader_val(sample_id);
        opacity = vj_perform_chain_fade_audio_modulate(info, sample_id, VJ_PLAYBACK_MODE_SAMPLE, opacity);
        sample_set_fader_val(sample_id, (float)opacity);
    }
    else if(mode)
        opacity = (int) sample_apply_fader_inc(sample_id);
    else
        opacity = 0;

    opacity = vj_perform_clamp255(opacity);
    p->pvar_.fade_value = opacity;

    switch( fade_alpha_method ) {
        case 0:
            if( opacity > 0 ) {
                vj_perform_supersample_chain(p, info->settings->sample_mode,frame );
                opacity_blend_apply( frame->data ,p->temp_buffer,frame->len,(frame->ssm ? frame->len: frame->uv_len), opacity );
            }
            break;
        default:
            vj_perform_supersample_chain(p, info->settings->sample_mode, frame);
            if(p->temp_alpha_valid)
                alpha_transition_apply(frame, p->temp_buffer, 0xff - opacity);
            else if(opacity > 0)
                opacity_blend_apply(frame->data, p->temp_buffer, frame->len,
                                    frame->ssm ? frame->len : frame->uv_len,
                                    opacity);
            break;
    }

    if(mode != SAMPLE_FADER_MANUAL && mode != SAMPLE_FADER_CURVE)
    {
        int dir =sample_get_fader_direction(sample_id);
        if((dir<0) &&(opacity == 0))
        {
            int fade_method = sample_get_fade_method(sample_id );
            if( fade_method == 0 )
                sample_set_effect_status(sample_id, 1);
            sample_reset_fader(sample_id);
            if( p->pvar_.follow_fade ) {
              follow = 1;
            }
        }
        if((dir>0) && (opacity==255))
        {
            sample_reset_fader(sample_id);
            if( p->pvar_.follow_fade ) {
              follow = 1;
            }
        }
        } else if(mode == SAMPLE_FADER_MANUAL) {
            if( p->pvar_.follow_fade ) {
              follow = 1;
        }
    }

    if( follow ) {
        if( p->pvar_.fade_entry == -1 ) {

            int i,k;
            int tmp = 0;
            for( i = 0; i < SAMPLE_MAX_EFFECTS; i ++) {
                k = sample_get_chain_channel(sample_id, i );
                tmp = sample_get_chain_source(sample_id, i );
                if( (tmp == 0 && sample_exists(k)) || (tmp > 0 && vj_tag_exists(k) )) {
                    p->pvar_.follow_now[1] = tmp;
                    p->pvar_.follow_now[0] = k;
                    break;
                }
            }
        }
        else {

            int tmp = 0;
            int k = sample_get_chain_channel(sample_id, p->pvar_.fade_entry );
            tmp = sample_get_chain_source(sample_id, p->pvar_.fade_entry );
            if( (tmp == 0 && sample_exists(k)) || (tmp > 0 && vj_tag_exists(k))) {
                p->pvar_.follow_now[1] = tmp;
                p->pvar_.follow_now[0] = k;
            }
        }
    }

    return follow;
}

static int vj_perform_post_chain_tag(veejay_t *info,performer_t *p, VJFrame *frame, int sample_id)
{
    int opacity = 0;
    int mode = p->pvar_.fader_active;
    int follow = 0;
    int fade_alpha_method = p->pvar_.fade_alpha;

    if(mode == SAMPLE_FADER_MANUAL)
        opacity = (int) vj_tag_get_fader_val(sample_id);
    else if(mode == SAMPLE_FADER_CURVE) {
        int kf_opacity = 0;
        long long n_frame = vj_perform_fx_frame(info, sample_id, VJ_PLAYBACK_MODE_TAG);
        if(vj_tag_chain_fade_get_value(sample_id, n_frame, &kf_opacity))
            opacity = kf_opacity;
        else
            opacity = (int) vj_tag_get_fader_val(sample_id);
        opacity = vj_perform_chain_fade_audio_modulate(info, sample_id, VJ_PLAYBACK_MODE_TAG, opacity);
        vj_tag_set_fader_val(sample_id, (float)opacity);
    }
    else if( mode )
        opacity = (int) vj_tag_apply_fader_inc(sample_id);

    opacity = vj_perform_clamp255(opacity);
    p->pvar_.fade_value = opacity;

    if( opacity == 0 ) {
        if( p->pvar_.follow_fade ) {
           follow = 1;
        }
    }

    switch( fade_alpha_method ) {
        case 0:
            if( opacity > 0 ) {
                vj_perform_supersample_chain( p, info->settings->sample_mode, frame );
                opacity_blend_apply( frame->data ,p->temp_buffer,frame->len, (frame->ssm ? frame->len : frame->uv_len), opacity );
            }
            break;
        default:
            vj_perform_supersample_chain(p, info->settings->sample_mode, frame);
            if(p->temp_alpha_valid)
                alpha_transition_apply(frame, p->temp_buffer, 0xff - opacity);
            else if(opacity > 0)
                opacity_blend_apply(frame->data, p->temp_buffer, frame->len,
                                    frame->ssm ? frame->len : frame->uv_len,
                                    opacity);
            break;
    }

    if(mode != SAMPLE_FADER_MANUAL && mode != SAMPLE_FADER_CURVE)
    {
        int dir = vj_tag_get_fader_direction(sample_id);

        if((dir < 0) && (opacity == 0))
        {
            int fade_method = vj_tag_get_fade_method(sample_id);
            if( fade_method == 0 )
                vj_tag_set_effect_status(sample_id,1);
            vj_tag_reset_fader(sample_id);
            if( p->pvar_.follow_fade ) {
               follow = 1;
            }
        }
        if((dir > 0) && (opacity == 255))
        {
            vj_tag_reset_fader(sample_id);
            if( p->pvar_.follow_fade ) {
               follow = 1;
            }
        }
        } else if(mode == SAMPLE_FADER_MANUAL){
            if( p->pvar_.follow_fade ) {
             follow = 1;
        }
    }

    if( follow ) {
        int i;
        int tmp=0,k;
        for( i = 0; i < SAMPLE_MAX_EFFECTS - 1; i ++ ) {
            k = vj_tag_get_chain_channel(sample_id, i );
            tmp = vj_tag_get_chain_source(sample_id, i );
            if( (tmp == 0 && sample_exists(k)) || (tmp > 0 && vj_tag_exists(k)) ) {
                p->pvar_.follow_now[1] = tmp;
                p->pvar_.follow_now[0] = k;
                break;
            }
        }
    }
    return follow;
}

#ifdef HAVE_JACK
#ifndef VJ_TRACK_ALIGN_CANDIDATE_NONE
#define VJ_TRACK_ALIGN_CANDIDATE_NONE 0
#endif
#ifndef VJ_TRACK_ALIGN_CANDIDATE_WIDE
#define VJ_TRACK_ALIGN_CANDIDATE_WIDE 1
#endif
#ifndef VJ_TRACK_ALIGN_CANDIDATE_LIVE
#define VJ_TRACK_ALIGN_CANDIDATE_LIVE 2
#endif
#ifndef VJ_TRACK_ALIGN_LIVE_SNAP_TICK_INTERVAL_MS
#define VJ_TRACK_ALIGN_LIVE_SNAP_TICK_INTERVAL_MS 500L
#endif


#ifndef VJ_TRACK_ALIGN_REACQUIRE_TRIM_WINDOW_MS
#define VJ_TRACK_ALIGN_REACQUIRE_TRIM_WINDOW_MS 6000L
#endif
#ifndef VJ_TRACK_ALIGN_REACQUIRE_TRIM_MIN_OFFSET_MS
#define VJ_TRACK_ALIGN_REACQUIRE_TRIM_MIN_OFFSET_MS 45
#endif
#ifndef VJ_TRACK_ALIGN_REACQUIRE_TRIM_MAX_OFFSET_MS
#define VJ_TRACK_ALIGN_REACQUIRE_TRIM_MAX_OFFSET_MS 700
#endif
#ifndef VJ_TRACK_ALIGN_REACQUIRE_TRIM_MIN_CONF
#define VJ_TRACK_ALIGN_REACQUIRE_TRIM_MIN_CONF 70
#endif
#ifndef VJ_TRACK_ALIGN_REACQUIRE_TRIM_STABLE_COUNT
#define VJ_TRACK_ALIGN_REACQUIRE_TRIM_STABLE_COUNT 2
#endif
#ifndef VJ_TRACK_ALIGN_REACQUIRE_SETTLED_MAX_OFFSET_MS
#define VJ_TRACK_ALIGN_REACQUIRE_SETTLED_MAX_OFFSET_MS 35
#endif
#ifndef VJ_TRACK_ALIGN_REACQUIRE_SETTLED_MIN_CONF
#define VJ_TRACK_ALIGN_REACQUIRE_SETTLED_MIN_CONF 72
#endif


#ifndef VJ_TRACK_ALIGN_SETTLED_SERVO_MIN_OFFSET_MS
#define VJ_TRACK_ALIGN_SETTLED_SERVO_MIN_OFFSET_MS 55
#endif
#ifndef VJ_TRACK_ALIGN_SETTLED_SERVO_MAX_OFFSET_MS
#define VJ_TRACK_ALIGN_SETTLED_SERVO_MAX_OFFSET_MS 900
#endif
#ifndef VJ_TRACK_ALIGN_SETTLED_SERVO_MIN_CONF
#define VJ_TRACK_ALIGN_SETTLED_SERVO_MIN_CONF 58
#endif
#ifndef VJ_TRACK_ALIGN_SETTLED_SERVO_STABLE_COUNT
#define VJ_TRACK_ALIGN_SETTLED_SERVO_STABLE_COUNT 3
#endif
#ifndef VJ_TRACK_ALIGN_SETTLED_SERVO_INTERVAL_MS
#define VJ_TRACK_ALIGN_SETTLED_SERVO_INTERVAL_MS 650L
#endif
#ifndef VJ_TRACK_ALIGN_SETTLED_SERVO_CANDIDATE_TTL_MS
#define VJ_TRACK_ALIGN_SETTLED_SERVO_CANDIDATE_TTL_MS 2200L
#endif
#ifndef VJ_TRACK_ALIGN_WEAK_HINT_BLOCK_STRONG1_CONF
#define VJ_TRACK_ALIGN_WEAK_HINT_BLOCK_STRONG1_CONF 12
#endif
#ifndef VJ_TRACK_ALIGN_WEAK_HINT_BLOCK_STRONG1_OFFSET_MS
#define VJ_TRACK_ALIGN_WEAK_HINT_BLOCK_STRONG1_OFFSET_MS 250
#endif
#ifndef VJ_TRACK_ALIGN_WEAK_HINT_BLOCK_STRONG1_DIFF_MS
#define VJ_TRACK_ALIGN_WEAK_HINT_BLOCK_STRONG1_DIFF_MS 150
#endif

static double vj_perform_runtime_audio_rate(veejay_t *info, editlist *el);
static int vj_perform_runtime_sfd(veejay_t *info);
static double vj_perform_runtime_effective_audio_rate(veejay_t *info, editlist *el);
static void vj_audio_pad_exact_tail(uint8_t *dst, int produced, int expected, int frame_bytes);
static int vj_audio_retime_slow_cubic_s16(uint8_t *dst, int dst_samples, const uint8_t *src, int src_samples, int frame_bytes, double rate);
static int vj_perform_retime_audio_chunk(veejay_t *info, performer_t *p, editlist *el, uint8_t *dst, int dst_samples, const uint8_t *src, int src_samples, int frame_bytes);
static int vj_perform_runtime_slow_audio_chunk(veejay_t *info, performer_t *p, editlist *el, uint8_t *dst, int dst_samples, long long target_frame, int frame_bytes, double rate);
static void vj_external_audio_history_reset(performer_t *p, int frame_bytes);
static void vj_external_audio_history_append(performer_t *p, const uint8_t *src, int frames, int frame_bytes);
static int vj_external_audio_history_read_latest(performer_t *p, uint8_t *dst, int wanted_frames, int frame_bytes);
static int vj_external_audio_output_latest_or_silence(performer_t *p, uint8_t *dst, int wanted_frames, int frame_bytes);
static int vj_external_audio_history_ready(performer_t *p, int needed_frames, int frame_bytes);
static int vj_external_audio_min_ready_frames(int dst_frames, double transport_rate, int sample_rate);
static void vj_external_audio_store_tail(performer_t *p, const uint8_t *buf, int frames, int frame_bytes);
static void vj_external_audio_smooth_block_start(performer_t *p, uint8_t *buf, int frames, int frame_bytes, int force_edge);
static int vj_external_audio_render_transport(performer_t *p, uint8_t *dst, int dst_frames, int frame_bytes, double transport_rate, int sample_rate);
static int vj_external_audio_render_tape_deck(performer_t *p, uint8_t *dst, int dst_frames, int frame_bytes, double deck_rate, int reverse, int sample_rate);
static int vj_external_audio_render_reverse_deck(performer_t *p, uint8_t *dst, int dst_frames, int frame_bytes, double deck_rate, int sample_rate, int latency_ms, int min_history_ms, int *edge_reset);
static int vj_external_audio_render_live_reverse_deck(performer_t *p, uint8_t *dst, int dst_frames, int frame_bytes, double deck_rate, int sample_rate, int latency_ms, int min_history_ms, int *edge_reset);
static void vj_perform_feed_beat_analysis(veejay_t *info, const uint8_t *buf, int frames, int frame_bytes, editlist *el);
static double vj_perform_track_align_transport_fps(veejay_t *info, editlist *el)
{
    double fps = 0.0;

    if(info && info->settings)
        fps = (double)info->settings->output_fps;

    if(fps <= 0.0 && el && el->video_fps > 0.0)
        fps = (double)el->video_fps;

    if(fps < 1.0)
        fps = 25.0;
    else if(fps > 240.0)
        fps = 240.0;

    return fps;
}

static double vj_perform_track_align_source_fps(editlist *el)
{
    double fps = 0.0;

    if(el && el->video_fps > 0.0)
        fps = (double)el->video_fps;

    if(fps < 1.0)
        fps = 25.0;
    else if(fps > 240.0)
        fps = 240.0;

    return fps;
}

#ifndef VJ_TRACK_ALIGN_NORMAL_FPS_ABS_TOL
#define VJ_TRACK_ALIGN_NORMAL_FPS_ABS_TOL 0.075
#endif
#ifndef VJ_TRACK_ALIGN_NORMAL_FPS_REL_TOL
#define VJ_TRACK_ALIGN_NORMAL_FPS_REL_TOL 0.035
#endif
#ifndef VJ_TRACK_ALIGN_NORMAL_FPS_MAX_TOL
#define VJ_TRACK_ALIGN_NORMAL_FPS_MAX_TOL 1.25
#endif

static int vj_perform_track_align_fps_close(double fps, double source_fps)
{
    double tol;
    double diff;

    if(source_fps <= 0.0)
        source_fps = 25.0;
    if(fps <= 0.0)
        return 0;

    diff = fabs(fps - source_fps);
    tol = source_fps * VJ_TRACK_ALIGN_NORMAL_FPS_REL_TOL;
    if(tol < VJ_TRACK_ALIGN_NORMAL_FPS_ABS_TOL)
        tol = VJ_TRACK_ALIGN_NORMAL_FPS_ABS_TOL;
    if(tol > VJ_TRACK_ALIGN_NORMAL_FPS_MAX_TOL)
        tol = VJ_TRACK_ALIGN_NORMAL_FPS_MAX_TOL;

    return diff <= tol;
}

static int vj_perform_track_align_current_sfd(veejay_t *info)
{
    int sfd = 1;

    if(info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
        int id = info->uc->sample_id;
        if(id >= 0)
            sfd = sample_get_framedup(id);
    }
    else {
        sfd = info->settings->sfd > 0 ? info->settings->sfd : info->sfd;
    }

    if(sfd <= 0)
        sfd = 1;

    return sfd;
}

static int vj_perform_track_align_normal_transport(veejay_t *info, editlist *el)
{
    double fps;
    double source_fps;

    if(!el)
        return 0;

    if(atomic_load_int(&info->settings->current_playback_speed) != 1)
        return 0;

    if(vj_perform_track_align_current_sfd(info) > 1)
        return 0;

    fps = vj_perform_track_align_transport_fps(info, el);
    source_fps = vj_perform_track_align_source_fps(el);

    return vj_perform_track_align_fps_close(fps, source_fps);
}

static void vj_perform_track_align_observe_sync_epoch(veejay_t *info,
                                                        performer_t *p,
                                                        const char *where)
{
    int sync_mode;
    int target_mode;
    int reset_seq;

    if(!p)
        return;

    sync_mode = atomic_load_int(&info->settings->audio_sync.mode);
    target_mode = vj_audio_sync_get_target_mode(&info->settings->audio_sync);
    reset_seq = atomic_load_int(&info->settings->audio_sync.reset_seq);

    if(p->track_align_last_sync_mode == sync_mode &&
       p->track_align_last_sync_target_mode == target_mode &&
       p->track_align_last_sync_reset_seq == reset_seq)
        return;

    p->track_align_last_sync_mode = sync_mode;
    p->track_align_last_sync_target_mode = target_mode;
    p->track_align_last_sync_reset_seq = reset_seq;

    {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        p->track_align_last_reacquire_ms = ((long)ts.tv_sec * 1000L) + ((long)ts.tv_nsec / 1000000L);
    }

    p->track_align_last_wide_search_ms = 0;
    p->track_align_last_wide_snap_ms = 0;
    p->track_align_last_wide_snap_delta = 0;
    p->track_align_last_servo_offer_ms = 0;
    p->track_align_servo_candidate_ms = 0;
    p->track_align_servo_sign = 0;
    p->track_align_servo_count = 0;
    p->track_align_servo_min_conf = 0;
    p->clip_target_last_frame = -1;
    p->clip_target_last_mode = -1;
    p->clip_target_last_id = -1;
    vj_perform_track_align_clear_candidate(p);
    vj_perform_track_align_clear_wide_buckets(p);
}

static int vj_perform_track_align_try_live_snap(veejay_t *info, performer_t *p, editlist *el, const vj_audio_sync_snapshot_t *snap, long now_ms, double fps, const char *reason);

static void vj_perform_track_align_observe_reacquire_seq(veejay_t *info,
                                                         performer_t *p,
                                                         const char *where)
{
    int seq;

    if(!p)
        return;

    seq = atomic_load_int(&info->settings->track_align_reacquire_seq);
    if(p->track_align_seen_reacquire_seq == seq)
        return;


    p->track_align_seen_reacquire_seq = seq;
    {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        p->track_align_last_reacquire_ms = ((long)ts.tv_sec * 1000L) + ((long)ts.tv_nsec / 1000000L);
    }
    p->clip_target_last_frame = -1;
    p->clip_target_last_mode = -1;
    p->clip_target_last_id = -1;
    p->track_align_last_wide_search_ms = 0;
    p->track_align_last_wide_snap_ms = 0;
    p->track_align_last_wide_snap_delta = 0;
    p->track_align_last_servo_offer_ms = 0;
    p->track_align_servo_candidate_ms = 0;
    p->track_align_servo_sign = 0;
    p->track_align_servo_count = 0;
    p->track_align_servo_min_conf = 0;
    vj_perform_track_align_clear_candidate(p);
    vj_perform_track_align_clear_wide_buckets(p);
}


static inline int vj_perform_wav_plain_lock_bypasses_target(veejay_t *info)
{
    if(!info->uc)
        return 0;

    if(info->uc->playback_mode != VJ_PLAYBACK_MODE_PLAIN)
        return 0;

    if(atomic_load_int(&info->settings->audio_sync.source) != VJ_AUDIO_SYNC_SOURCE_WAV_FILE)
        return 0;

    return vj_audio_sync_wav_plain_lock_valid(&info->settings->audio_sync);
}

static void vj_perform_feed_clip_target_clock(veejay_t *info, performer_t *p, editlist *el, long long target_frame, int dst_frames, int frame_bytes);
static void vj_perform_enqueue_output_target_clock(veejay_t *info, performer_t *p, editlist *el, long long target_frame, const uint8_t *buf, int frames, int frame_bytes);
static void vj_perform_track_align_observe_reacquire_seq(veejay_t *info, performer_t *p, const char *where);
static void vj_perform_track_align_wide_search(veejay_t *info, performer_t *p, editlist *el, long long target_frame, int frame_bytes);
int vj_perform_queue_audio_frame(veejay_t *info, void *ptr, uint8_t *a_buf, int speed, long long target_frame,int sample_id);

static void vj_perform_feed_beat_analysis(veejay_t *info,
                                           const uint8_t *buf,
                                           int frames,
                                           int frame_bytes,
                                           editlist *el)
{
    if(!buf || frames <= 0 ||
       frame_bytes <= 0 || !el)
        return;

    video_playback_setup *settings = info->settings;

    if(!vj_audio_beat_is_enabled(&settings->audio_beat))
        return;

    if(!vj_audio_sync_is_enabled(&settings->audio_sync))
        return;

    if(atomic_load_int(&settings->audio_sync.source) != VJ_AUDIO_SYNC_SOURCE_PUSH)
        return;

    vj_audio_sync_push_audio(&settings->audio_sync,
                             buf,
                             frames,
                             frame_bytes,
                             el->audio_chans,
                             el->audio_rate);
}

static void vj_perform_feed_clip_target_clock(veejay_t *info,
                                               performer_t *p,
                                               editlist *el,
                                               long long target_frame,
                                               int dst_frames,
                                               int frame_bytes)
{
    int got;
    int wanted_frames;
    uint8_t *tmp;
    int cur_mode;
    int cur_id;

    if(!p || !el ||
       target_frame < 0 || dst_frames <= 0 || frame_bytes <= 0)
        return;

    if(!vj_audio_sync_is_enabled(&info->settings->audio_sync))
        return;

    if(!el->has_audio || !vj_perform_audio_params_valid(el)) {
        if(vj_audio_sync_get_target_mode(&info->settings->audio_sync) ==
           VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP)
        {
            vj_audio_sync_reset_target_clock(&info->settings->audio_sync);
            p->clip_target_last_frame = -1;
            p->clip_target_last_mode = -1;
            p->clip_target_last_id = -1;
        }
        return;
    }

    if(vj_audio_sync_get_target_mode(&info->settings->audio_sync) !=
       VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP)
        return;

    {
        int sync_mode = atomic_load_int(&info->settings->audio_sync.mode);
        if(sync_mode != VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE &&
           sync_mode != VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW &&
           sync_mode != VJ_AUDIO_SYNC_MODE_TRACK_ALIGN)
            return;
    }

    if(vj_perform_wav_plain_lock_bypasses_target(info))
        return;

    cur_mode = info->uc ? info->uc->playback_mode : -1;
    cur_id   = info->uc ? info->uc->sample_id : -1;


    if((p->clip_target_last_mode != -1 || p->clip_target_last_id != -1) &&
       (p->clip_target_last_mode != cur_mode ||
        p->clip_target_last_id   != cur_id))
    {
        vj_audio_sync_reset_target_clock(&info->settings->audio_sync);
        p->clip_target_last_frame = -1;
        p->clip_target_last_mode = -1;
        p->clip_target_last_id = -1;
    }


    if(p->clip_target_last_frame == target_frame &&
       p->clip_target_last_mode == cur_mode &&
       p->clip_target_last_id == cur_id)
    {
        return;
    }

    wanted_frames = dst_frames;
    if(el->audio_rate > 0 && el->video_fps > 0.0) {
        int media_frames = (int)ceil((double)el->audio_rate /
                                     (double)el->video_fps);
        if(media_frames > wanted_frames)
            wanted_frames = media_frames;
    }

    if(wanted_frames < dst_frames + 64)
        wanted_frames = dst_frames + 64;

    if(!p->audio_render_buffer || p->audio_render_buffer_capacity <
       (size_t)wanted_frames * (size_t)frame_bytes)
        return;

    tmp = p->audio_render_buffer;
    got = vj_el_get_audio_frame(el, target_frame, tmp);
    if(got <= 0)
        return;

    if(got > wanted_frames)
        got = wanted_frames;

    if(vj_audio_sync_push_target_audio(&info->settings->audio_sync,
                                       tmp,
                                       got,
                                       frame_bytes,
                                       el->audio_chans,
                                       el->audio_rate) > 0)
    {
        p->clip_target_last_frame = target_frame;
        p->clip_target_last_mode = cur_mode;
        p->clip_target_last_id = cur_id;

        if(atomic_load_int(&info->settings->audio_sync.mode) ==
           VJ_AUDIO_SYNC_MODE_TRACK_ALIGN)
        {
            double fps = vj_perform_track_align_source_fps(el);
            vj_audio_sync_set_track_align_video_fps(&info->settings->audio_sync, fps);
        }
    }
}


static void vj_perform_enqueue_output_target_clock(veejay_t *info,
                                                   performer_t *p,
                                                   editlist *el,
                                                   long long target_frame,
                                                   const uint8_t *buf,
                                                   int frames,
                                                   int frame_bytes)
{
    int cur_mode;
    int cur_id;
    int sync_mode;

    if(!p || !el || !el->has_audio ||
       !buf || frames <= 0 || frame_bytes <= 0 || target_frame < 0)
        return;

    if(!vj_audio_sync_is_enabled(&info->settings->audio_sync))
        return;

    sync_mode = atomic_load_int(&info->settings->audio_sync.mode);
    if(sync_mode != VJ_AUDIO_SYNC_MODE_TRACK_ALIGN)
        return;

    if(vj_audio_sync_get_target_mode(&info->settings->audio_sync) !=
       VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP)
        return;

    if(vj_perform_wav_plain_lock_bypasses_target(info))
        return;

    vj_perform_track_align_observe_sync_epoch(info, p, "target-clock");

    if(!vj_perform_track_align_normal_transport(info, el)) {
        return;
    }

    vj_perform_track_align_observe_reacquire_seq(info, p, "enqueue");

    cur_mode = info->uc ? info->uc->playback_mode : -1;
    cur_id   = info->uc ? info->uc->sample_id : -1;

    if((p->clip_target_last_mode != -1 || p->clip_target_last_id != -1) &&
       (p->clip_target_last_mode != cur_mode ||
        p->clip_target_last_id   != cur_id))
    {
        vj_audio_sync_reset_target_clock(&info->settings->audio_sync);
        p->clip_target_last_frame = -1;
        p->clip_target_last_mode = -1;
        p->clip_target_last_id = -1;
    }

    if(p->clip_target_last_frame == target_frame &&
       p->clip_target_last_mode == cur_mode &&
       p->clip_target_last_id == cur_id)
    {
        return;
    }

    vj_audio_sync_set_track_align_video_fps(
        &info->settings->audio_sync,
        vj_perform_track_align_source_fps(el)
    );

    if(vj_audio_sync_push_target_audio(&info->settings->audio_sync,
                                       buf,
                                       frames,
                                       frame_bytes,
                                       el->audio_chans,
                                       el->audio_rate) > 0)
    {
        p->clip_target_last_frame = target_frame;
        p->clip_target_last_mode = cur_mode;
        p->clip_target_last_id = cur_id;


        vj_perform_track_align_wide_search(info,
                                           p,
                                           el,
                                           target_frame,
                                           frame_bytes);
    }
}


#ifndef VJ_EXTERNAL_JACK_NEUTRAL_RATE_LOW
#define VJ_EXTERNAL_JACK_NEUTRAL_RATE_LOW 0.995
#endif

#ifndef VJ_EXTERNAL_JACK_NEUTRAL_RATE_HIGH
#define VJ_EXTERNAL_JACK_NEUTRAL_RATE_HIGH 1.005
#endif

static inline int vj_perform_external_jack_rate_is_neutral(double rate)
{
    return rate >= VJ_EXTERNAL_JACK_NEUTRAL_RATE_LOW &&
           rate <= VJ_EXTERNAL_JACK_NEUTRAL_RATE_HIGH;
}



#ifdef HAVE_JACK
static inline int32_t vj_audio_mix_sat(int64_t v, int bps)
{
    switch(bps) {
        case 1:
            if(v > 127) return 127;
            if(v < -128) return -128;
            return (int32_t)v;
        case 2:
            if(v > 32767) return 32767;
            if(v < -32768) return -32768;
            return (int32_t)v;
        case 3:
            if(v > 8388607) return 8388607;
            if(v < -8388608) return -8388608;
            return (int32_t)v;
        case 4:
        default:
            if(v > 2147483647LL) return 2147483647;
            if(v < (-2147483647LL - 1LL)) return (int32_t)(-2147483647LL - 1LL);
            return (int32_t)v;
    }
}

static void vj_audio_pad_external_mix_short(uint8_t *dst,
                                            int produced,
                                            int expected,
                                            int frame_bytes,
                                            int real_mix)
{
    if(!dst || expected <= 0 || frame_bytes <= 0)
        return;

    if(produced >= expected)
        return;

    if(!real_mix) {
        vj_audio_pad_exact_tail(dst, produced, expected, frame_bytes);
        return;
    }

    if(produced < 0)
        produced = 0;

    veejay_memset(dst + ((size_t)produced * (size_t)frame_bytes),
                  0,
                  ((size_t)(expected - produced) * (size_t)frame_bytes));
}

static void vj_audio_mix_apply_external_entry_ramp(performer_t *p,
                                                   uint8_t *buf,
                                                   int frames,
                                                   int frame_bytes)
{
    if(!p || !buf || frames <= 0 || frame_bytes <= 0)
        return;

    int left = p->audio_mix_external_entry_ramp_left;
    if(left <= 0)
        return;

    const int total = VJ_AUDIO_MIX_EXTERNAL_ENTRY_RAMP_FRAMES;
    int n = (left < frames) ? left : frames;
    int start = total - left;

    if(start < 0)
        start = 0;

    if(!(frame_bytes & 1)) {
        const int samples_per_frame = frame_bytes / 2;
        int16_t *s16 = (int16_t*)buf;

        for(int i = 0; i < n; i++) {
            int32_t gain = ((start + i + 1) * 32767) / total;
            int base = i * samples_per_frame;
            for(int c = 0; c < samples_per_frame; c++)
                s16[base + c] = (int16_t)(((int32_t)s16[base + c] * gain) >> 15);
        }
    } else {
        for(int i = 0; i < n; i++) {
            int32_t gain = ((start + i + 1) * 255) / total;
            uint8_t *row = buf + ((size_t)i * (size_t)frame_bytes);
            for(int c = 0; c < frame_bytes; c++)
                row[c] = (uint8_t)(((int32_t)row[c] * gain) / 255);
        }
    }

    p->audio_mix_external_entry_ramp_left = left - n;
}


static void vj_audio_mix_crossfade_original_to_external(performer_t *p,
                                                        uint8_t *external,
                                                        const uint8_t *original,
                                                        int frames,
                                                        int frame_bytes)
{
    if(!p || !external || !original || frames <= 0 || frame_bytes <= 0)
        return;

    int left = p->audio_mix_external_entry_ramp_left;
    if(left <= 0)
        return;

    const int total = VJ_AUDIO_MIX_EXTERNAL_ENTRY_RAMP_FRAMES;
    int n = (left < frames) ? left : frames;
    int start = total - left;

    if(start < 0)
        start = 0;

    if(!(frame_bytes & 1)) {
        const int samples_per_frame = frame_bytes / 2;
        int16_t *ext = (int16_t*)external;
        const int16_t *orig = (const int16_t*)original;

        for(int i = 0; i < n; i++) {
            int32_t eg = ((start + i + 1) * 32767) / total;
            int32_t og = 32767 - eg;
            int base = i * samples_per_frame;

            for(int c = 0; c < samples_per_frame; c++) {
                int32_t mixed = (((int32_t)orig[base + c] * og) +
                                 ((int32_t)ext[base + c] * eg)) >> 15;
                if(mixed > 32767) mixed = 32767;
                else if(mixed < -32768) mixed = -32768;
                ext[base + c] = (int16_t)mixed;
            }
        }
    } else {
        for(int i = 0; i < n; i++) {
            int32_t eg = ((start + i + 1) * 255) / total;
            int32_t og = 255 - eg;
            uint8_t *ext = external + ((size_t)i * (size_t)frame_bytes);
            const uint8_t *orig = original + ((size_t)i * (size_t)frame_bytes);

            for(int c = 0; c < frame_bytes; c++) {
                int32_t o = (int32_t)orig[c] - 128;
                int32_t e = (int32_t)ext[c] - 128;
                int32_t mixed = ((o * og) + (e * eg)) / 255 + 128;
                if(mixed < 0) mixed = 0;
                else if(mixed > 255) mixed = 255;
                ext[c] = (uint8_t)mixed;
            }
        }
    }

    p->audio_mix_external_entry_ramp_left = left - n;
}

static int vj_perform_render_original_audio_bus(veejay_t *info,
                                                performer_t *p,
                                                editlist *el,
                                                uint8_t *dst,
                                                int dst_frames,
                                                long long target_frame,
                                                int frame_bytes,
                                                double rate,
                                                double effective_rate,
                                                int speed,
                                                int speed_abs)
{
    if(!p || !el || !dst || dst_frames <= 0 || frame_bytes <= 0) {
        return 0;
    }

    if(!p->top_audio_buffer) {
        veejay_memset(dst, 0, (size_t)dst_frames * (size_t)frame_bytes);
        return dst_frames;
    }

    if(speed_abs == 1 &&
       rate > 0.9995 && rate < 1.0005 &&
       effective_rate > 0.9995 && effective_rate < 1.0005)
    {
        int got = vj_perform_queue_audio_frame(info,
                                               (void*)p,
                                               p->top_audio_buffer,
                                               speed,
                                               target_frame,
                                               info->uc->sample_id);
        if(got <= 0) {
            veejay_memset(dst, 0, (size_t)dst_frames * (size_t)frame_bytes);
            return dst_frames;
        }

        vj_audio_consume_chain(info, p->top_audio_buffer, got);

        if(got == dst_frames) {
            veejay_memcpy(dst, p->top_audio_buffer,
                          (size_t)dst_frames * (size_t)frame_bytes);
            return dst_frames;
        }

        if(!(frame_bytes & 1)) {
            int out = vj_audio_retime_slow_cubic_s16(dst,
                                                     dst_frames,
                                                     p->top_audio_buffer,
                                                     got,
                                                     frame_bytes,
                                                     1.0);
            return (out > 0) ? out : dst_frames;
        }

        int n = (got < dst_frames) ? got : dst_frames;
        if(n > 0)
            veejay_memcpy(dst, p->top_audio_buffer, (size_t)n * (size_t)frame_bytes);
        vj_audio_pad_exact_tail(dst, n, dst_frames, frame_bytes);
        return dst_frames;
    }

    if(effective_rate < 0.9995 && frame_bytes > 0 && !(frame_bytes & 1)) {
        int out = vj_perform_runtime_slow_audio_chunk(info,
                                                      p,
                                                      el,
                                                      dst,
                                                      dst_frames,
                                                      target_frame,
                                                      frame_bytes,
                                                      effective_rate);
        if(out <= 0)
            veejay_memset(dst, 0, (size_t)dst_frames * (size_t)frame_bytes);
        return (out > 0) ? out : dst_frames;
    }

    int num_samples = vj_perform_queue_audio_frame(info,
                                                   (void*)p,
                                                   p->top_audio_buffer,
                                                   speed,
                                                   target_frame,
                                                   info->uc->sample_id);
    if(num_samples > 0)
        vj_audio_consume_chain(info, p->top_audio_buffer, num_samples);

    int out = vj_perform_retime_audio_chunk(info,
                                            p,
                                            el,
                                            dst,
                                            dst_frames,
                                            p->top_audio_buffer,
                                            num_samples,
                                            frame_bytes);
    if(out <= 0)
        veejay_memset(dst, 0, (size_t)dst_frames * (size_t)frame_bytes);

    return (out > 0) ? out : dst_frames;
}

static void vj_audio_master_mix_original_external(veejay_t *info,
                                                  uint8_t *dst_external,
                                                  const uint8_t *src_original,
                                                  int frames,
                                                  int frame_bytes,
                                                  int channels)
{
    static const int16_t gain_original_q15[101] = { 32767, 32763, 32751, 32731, 32702, 32666, 32622, 32569, 32509, 32440, 32364, 32279, 32187, 32086, 31978, 31862, 31738, 31606, 31466, 31318, 31163, 31000, 30830, 30652, 30466, 30273, 30072, 29864, 29648, 29426, 29196, 28958, 28714, 28462, 28204, 27938, 27666, 27387, 27101, 26808, 26509, 26203, 25891, 25572, 25247, 24916, 24579, 24235, 23886, 23531, 23170, 22803, 22431, 22053, 21669, 21280, 20886, 20487, 20083, 19674, 19260, 18841, 18418, 17990, 17557, 17121, 16680, 16235, 15786, 15333, 14876, 14415, 13952, 13484, 13013, 12539, 12062, 11582, 11099, 10614, 10126, 9635, 9142, 8646, 8149, 7649, 7148, 6645, 6140, 5634, 5126, 4617, 4107, 3596, 3084, 2571, 2057, 1544, 1029, 515, 0 };
    static const int16_t gain_external_q15[101] = { 0, 515, 1029, 1544, 2057, 2571, 3084, 3596, 4107, 4617, 5126, 5634, 6140, 6645, 7148, 7649, 8149, 8646, 9142, 9635, 10126, 10614, 11099, 11582, 12062, 12539, 13013, 13484, 13952, 14415, 14876, 15333, 15786, 16235, 16680, 17121, 17557, 17990, 18418, 18841, 19260, 19674, 20083, 20487, 20886, 21280, 21669, 22053, 22431, 22803, 23170, 23531, 23886, 24235, 24579, 24916, 25247, 25572, 25891, 26203, 26509, 26808, 27101, 27387, 27666, 27938, 28204, 28462, 28714, 28958, 29196, 29426, 29648, 29864, 30072, 30273, 30466, 30652, 30830, 31000, 31163, 31318, 31466, 31606, 31738, 31862, 31978, 32086, 32187, 32279, 32364, 32440, 32509, 32569, 32622, 32666, 32702, 32731, 32751, 32763, 32767 };

    if(!dst_external || !src_original || frames <= 0 || frame_bytes <= 0)
        return;

    if(channels <= 0)
        channels = 1;

    const int bps = frame_bytes / channels;
    if(bps <= 0 || bps > 4 || bps * channels != frame_bytes)
        return;

    const int crossfade = vj_perform_get_audio_mix_crossfade(info);
    const int32_t go = gain_original_q15[crossfade];
    const int32_t ge = gain_external_q15[crossfade];
    const int32_t mix_trim_q15 = (crossfade > 0 && crossfade < 100) ? VJ_AUDIO_MIX_HEADROOM_Q15 : 32767;
    const size_t elements = (size_t)frames * (size_t)channels;
    uint8_t *d = dst_external;
    const uint8_t *o = src_original;

    switch(bps) {
        case 1:
            for(size_t i = 0; i < elements; i++) {
                const int32_t a = (int8_t)o[i];
                const int32_t b = (int8_t)d[i];
                const int64_t mixed = (((int64_t)a * go + (int64_t)b * ge) >> 15);
                const int32_t v = vj_audio_mix_sat((mixed * mix_trim_q15) >> 15, bps);
                d[i] = (uint8_t)(int8_t)v;
            }
            break;
        case 2:
            for(size_t i = 0; i < elements; i++, d += 2, o += 2) {
                const int32_t a = (int16_t)((uint16_t)o[0] | ((uint16_t)o[1] << 8));
                const int32_t b = (int16_t)((uint16_t)d[0] | ((uint16_t)d[1] << 8));
                const int64_t mixed = (((int64_t)a * go + (int64_t)b * ge) >> 15);
                const int32_t v = vj_audio_mix_sat((mixed * mix_trim_q15) >> 15, bps);
                d[0] = (uint8_t)v;
                d[1] = (uint8_t)(v >> 8);
            }
            break;
        case 3:
            for(size_t i = 0; i < elements; i++, d += 3, o += 3) {
                int32_t a = (int32_t)((uint32_t)o[0] | ((uint32_t)o[1] << 8) | ((uint32_t)o[2] << 16));
                int32_t b = (int32_t)((uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16));
                if(a & 0x800000) a |= ~0xffffff;
                if(b & 0x800000) b |= ~0xffffff;
                const int64_t mixed = (((int64_t)a * go + (int64_t)b * ge) >> 15);
                const int32_t v = vj_audio_mix_sat((mixed * mix_trim_q15) >> 15, bps);
                d[0] = (uint8_t)v;
                d[1] = (uint8_t)(v >> 8);
                d[2] = (uint8_t)(v >> 16);
            }
            break;
        case 4:
            for(size_t i = 0; i < elements; i++, d += 4, o += 4) {
                const int32_t a = (int32_t)((uint32_t)o[0] | ((uint32_t)o[1] << 8) |
                                            ((uint32_t)o[2] << 16) | ((uint32_t)o[3] << 24));
                const int32_t b = (int32_t)((uint32_t)d[0] | ((uint32_t)d[1] << 8) |
                                            ((uint32_t)d[2] << 16) | ((uint32_t)d[3] << 24));
                const int64_t mixed = (((int64_t)a * go + (int64_t)b * ge) >> 15);
                const int32_t v = vj_audio_mix_sat((mixed * mix_trim_q15) >> 15, bps);
                d[0] = (uint8_t)v;
                d[1] = (uint8_t)(v >> 8);
                d[2] = (uint8_t)(v >> 16);
                d[3] = (uint8_t)(v >> 24);
            }
            break;
    }
}

static const char *vj_perform_sample_audio_source_name(int source)
{
    switch(source) {
        case SAMPLE_AUDIO_SYNC_SOURCE_WAV:     return "wav";
        case SAMPLE_AUDIO_SYNC_SOURCE_JACK:    return "jack";
        case SAMPLE_AUDIO_SYNC_SOURCE_SILENCE: return "silence";
        case SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL:
        default:                               return "original";
    }
}

static inline int vj_perform_sample_audio_sync_start_reached(veejay_t *info,
                                                                  editlist *el,
                                                                  int mode,
                                                                  long video_anchor,
                                                                  long wav_anchor_ms,
                                                                  int delta_frames,
                                                                  int confidence,
                                                                  long long target_frame)
{
    (void)info;
    (void)el;
    (void)mode;
    (void)wav_anchor_ms;
    (void)delta_frames;
    (void)confidence;

    return target_frame >= (long long)video_anchor;
}

static inline int vj_perform_current_sample_external_audio_binding_at(veejay_t *info,
                                                                      editlist *el,
                                                                      long long target_frame,
                                                                      int *source_out,
                                                                      int *profile_out,
                                                                      int *mode_out)
{
    int source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int profile = 0;
    int mode = SAMPLE_AUDIO_SYNC_OFF;
    long video_anchor = 0;
    long wav_anchor_ms = 0;
    int delta_frames = 0;
    int confidence = 0;

    if(source_out)
        *source_out = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    if(profile_out)
        *profile_out = 0;
    if(mode_out)
        *mode_out = SAMPLE_AUDIO_SYNC_OFF;

    if(!info->uc || info->uc->playback_mode != VJ_PLAYBACK_MODE_SAMPLE)
        return 0;

    if(info->uc->sample_id <= 0)
        return 0;

    /* audio sync was switched off while this sample plays: its own audio */
    if(veejay_audio_sync_route_suspended(info, info->uc->sample_id))
        return 0;

    if(!sample_get_audio_sync_profile(info->uc->sample_id,
                                      &source,
                                      &profile,
                                      &mode,
                                      &video_anchor,
                                      &wav_anchor_ms,
                                      &delta_frames,
                                      &confidence))
        return 0;

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL || mode == SAMPLE_AUDIO_SYNC_OFF)
        return 0;

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_WAV && profile <= 0)
        return 0;

    if(source != SAMPLE_AUDIO_SYNC_SOURCE_WAV &&
       source != SAMPLE_AUDIO_SYNC_SOURCE_JACK &&
       source != SAMPLE_AUDIO_SYNC_SOURCE_SILENCE)
        return 0;

    if(!vj_perform_sample_audio_sync_start_reached(info,
                                                   el,
                                                   mode,
                                                   video_anchor,
                                                   wav_anchor_ms,
                                                   delta_frames,
                                                   confidence,
                                                   target_frame))
        return 0;

    if(source_out)
        *source_out = source;
    if(profile_out)
        *profile_out = profile;
    if(mode_out)
        *mode_out = mode;

    return 1;
}

static inline int vj_perform_current_sample_external_audio_configured(veejay_t *info,
                                                                              int *source_out,
                                                                              int *profile_out,
                                                                              int *mode_out,
                                                                              long *video_anchor_out,
                                                                              long *wav_anchor_ms_out)
{
    int source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int profile = 0;
    int mode = SAMPLE_AUDIO_SYNC_OFF;
    long video_anchor = 0;
    long wav_anchor_ms = 0;
    int delta_frames = 0;
    int confidence = 0;

    if(source_out)
        *source_out = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    if(profile_out)
        *profile_out = 0;
    if(mode_out)
        *mode_out = SAMPLE_AUDIO_SYNC_OFF;
    if(video_anchor_out)
        *video_anchor_out = 0;
    if(wav_anchor_ms_out)
        *wav_anchor_ms_out = 0;

    if(!info->uc || info->uc->playback_mode != VJ_PLAYBACK_MODE_SAMPLE)
        return 0;

    if(info->uc->sample_id <= 0)
        return 0;

    /* audio sync was switched off while this sample plays: its own audio */
    if(veejay_audio_sync_route_suspended(info, info->uc->sample_id))
        return 0;

    if(!sample_get_audio_sync_profile(info->uc->sample_id,
                                      &source,
                                      &profile,
                                      &mode,
                                      &video_anchor,
                                      &wav_anchor_ms,
                                      &delta_frames,
                                      &confidence))
        return 0;

    if(mode == SAMPLE_AUDIO_SYNC_OFF)
        return 0;

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL) {
        profile = 0;
        wav_anchor_ms = 0;
    } else {
        if(source == SAMPLE_AUDIO_SYNC_SOURCE_WAV && profile <= 0)
            return 0;

        if(source != SAMPLE_AUDIO_SYNC_SOURCE_WAV &&
           source != SAMPLE_AUDIO_SYNC_SOURCE_JACK &&
           source != SAMPLE_AUDIO_SYNC_SOURCE_SILENCE)
            return 0;
    }

    if(source_out)
        *source_out = source;
    if(profile_out)
        *profile_out = profile;
    if(mode_out)
        *mode_out = mode;
    if(video_anchor_out)
        *video_anchor_out = video_anchor;
    if(wav_anchor_ms_out)
        *wav_anchor_ms_out = wav_anchor_ms;

    return 1;
}

static inline int vj_perform_sample_bound_external_audio_active(veejay_t *info)
{
    video_playback_setup *settings = info ? info->settings : NULL;
    editlist *el = vj_perform_audio_editlist(info);
    long long target_frame = settings ? atomic_load_long_long(&settings->current_frame_num) : 0;

    return vj_perform_current_sample_external_audio_binding_at(info, el, target_frame, NULL, NULL, NULL);
}

static int vj_audio_mixer_finish_external(veejay_t *info,
                                          const uint8_t *original_bus,
                                          int original_ready,
                                          uint8_t *external_and_out,
                                          int frames,
                                          int frame_bytes,
                                          int channels,
                                          int sync_source,
                                          int sync_mode,
                                          int effective_mix)
{
    performer_global_t *g = info ? (performer_global_t*)info->performer : NULL;
    performer_t *p = g ? g->A : NULL;

    if(effective_mix < 0) {
        effective_mix = vj_perform_get_audio_mix_effective_mode(info);
        if(effective_mix == VJ_AUDIO_MIX_FOLLOW_ROUTE &&
           vj_perform_sample_bound_external_audio_active(info))
            effective_mix = VJ_AUDIO_MIX_EXTERNAL_ONLY;
    }

    if(effective_mix == VJ_AUDIO_MIX_ORIGINAL_EXTERNAL)
        vj_audio_mix_apply_external_entry_ramp(p, external_and_out, frames, frame_bytes);
    else if(effective_mix == VJ_AUDIO_MIX_EXTERNAL_ONLY && p &&
            p->audio_mix_external_entry_ramp_left > 0)
    {
        if(original_ready && original_bus)
            vj_audio_mix_crossfade_original_to_external(p,
                                                        external_and_out,
                                                        original_bus,
                                                        frames,
                                                        frame_bytes);
        else
            vj_audio_mix_apply_external_entry_ramp(p, external_and_out, frames, frame_bytes);
    }

    vj_perform_record_sync_audio_tap_write(info,
                                           external_and_out,
                                           frames,
                                           sync_source,
                                           sync_mode);

    if(effective_mix == VJ_AUDIO_MIX_ORIGINAL_EXTERNAL &&
       original_ready && original_bus)
    {
        vj_audio_master_mix_original_external(info,
                                              external_and_out,
                                              original_bus,
                                              frames,
                                              frame_bytes,
                                              channels);
    }

    return frames;
}
#endif

static void vj_external_audio_declick_apply(performer_t *p, uint8_t *buf, int samples, int frame_bytes,
                                            int path, int speed, int dir, int edge_type, int direction_flipped)
{
    if(p && p->external_audio_declick_state)
        vj_audio_declick_apply_state(p->external_audio_declick_state, buf, samples, frame_bytes,
                                     path, speed, dir, edge_type, direction_flipped);
    else
        vj_audio_declick_apply(p, buf, samples, frame_bytes, path, speed, dir, edge_type, direction_flipped);
}

static void vj_external_audio_declick_observe(performer_t *p, const uint8_t *buf, int samples, int frame_bytes,
                                              int path, int speed, int dir)
{
    if(p && p->external_audio_declick_state)
        vj_audio_declick_observe_state(p->external_audio_declick_state, buf, samples, frame_bytes, path, speed, dir);
    else
        vj_audio_declick_observe(p, buf, samples, frame_bytes, path, speed, dir);
}

/*
 * The transport stage of an external route (trick-play monitor, track
 * align, tempo bridge): fresh is the route's 1x stream for this block, which
 * the caller has appended to the history; the block in audio_payload_chunk
 * follows the transport (pitched slow motion, tape deck, reverse deck) or
 * is the 1x stream. Shared by live playback and the offline renderer of the
 * automatic mux (vj_perform_wav_transport_block).
 */
/* where the block's frame lies in the route's WAV (ms, -1 when the route
   plays no WAV there), and which WAV */
static void vj_external_audio_wav_rev_set(performer_t *p, long ms, const char *path, int loop)
{
    if(!p)
        return;
    if(!path || !path[0])
        ms = -1;
    else if(strcmp(path, p->wav_rev_path) != 0 || loop != p->wav_rev_loop) {
        vj_audio_mux_wav_reader_close(p->wav_rev_reader);
        p->wav_rev_reader = NULL;
        p->wav_rev_failed = 0;
        p->wav_rev_active = 0;
        snprintf(p->wav_rev_path, sizeof(p->wav_rev_path), "%s", path);
        p->wav_rev_loop = loop;
    }
    p->wav_rev_target_ms = ms;
}

/* Reverse on a WAV route: the WAV itself, backwards, from where the
   picture is. A block is a frame of audio at speed 1, and the block of
   frame F plays the part of the WAV that frame F plays forward,
   [E(F), E(F) + a frame), from its end, interpolated as the monitor
   interpolates. The cursor runs on from block to block; where it is more
   than a frame and a half away from the picture it is re-seated (edge). */
static int vj_external_audio_render_wav_reverse(performer_t *p,
                                                uint8_t *dst,
                                                int frames,
                                                int frame_bytes,
                                                double rate_abs,
                                                int client_rate,
                                                int *edge_reset)
{
    const int words = frame_bytes / 2;
    int16_t *out = (int16_t*)dst;
    int wav_rate = 0;
    int wav_chans = 0;

    *edge_reset = 0;
    if(!p || p->wav_rev_target_ms < 0 || !p->wav_rev_path[0] || frames <= 0 ||
       client_rate <= 0 || frame_bytes <= 0 || (frame_bytes & 1))
        return 0;

    if(!p->wav_rev_reader) {
        if(p->wav_rev_failed)
            return 0;
        p->wav_rev_reader = vj_audio_mux_wav_reader_open(p->wav_rev_path, p->wav_rev_loop);
        if(!p->wav_rev_reader) {
            p->wav_rev_failed = 1;
            return 0;
        }
    }
    if(!vj_audio_mux_wav_reader_format(p->wav_rev_reader, &wav_rate, &wav_chans) ||
       wav_rate <= 0 || wav_chans <= 0)
        return 0;

    {
        const double scale = (double)wav_rate / (double)client_rate;
        const double step = rate_abs * scale;
        const double frame_len = (double)frames * scale;
        const double target = (double)p->wav_rev_target_ms * (double)wav_rate / 1000.0 + frame_len;

        if(!p->wav_rev_active || fabs(p->wav_rev_pos - target) > frame_len * 1.5) {
            if(p->wav_rev_active || p->external_audio_transport_active)
                *edge_reset = 1;
            p->wav_rev_pos = target;
        }
        p->wav_rev_active = 1;

        for(int i = 0; i < frames; i++) {
            const double pos = p->wav_rev_pos - step * (double)i;
            const long long base = (long long)floor(pos);
            const double frac = pos - (double)base;
            const int16_t *f = vj_audio_mux_wav_reader_frame(p->wav_rev_reader, base);
            int a[16];

            /* the next frame may slide the reader's window under f */
            for(int c = 0; c < wav_chans && c < 16; c++)
                a[c] = f ? f[c] : 0;
            f = (frac > 0.0) ? vj_audio_mux_wav_reader_frame(p->wav_rev_reader, base + 1) : NULL;

            for(int c = 0; c < words; c++) {
                const int sc = (c < wav_chans && c < 16) ? c : ((wav_chans < 16 ? wav_chans : 16) - 1);
                out[i * words + c] = (int16_t)((frac > 0.0) ?
                    vj_audio_sync_lerp_s16(a[sc], f ? f[sc] : 0, frac) : a[sc]);
            }
        }
        p->wav_rev_pos -= step * (double)frames;
    }
    return frames;
}

static void vj_external_audio_transport_stage(performer_t *p,
                                              uint8_t *audio_payload_chunk,
                                              uint8_t *fresh,
                                              int client_frames_to_write,
                                              int frame_bytes,
                                              size_t out_bytes,
                                              int speed,
                                              int speed_abs,
                                              double effective_rate,
                                              int sync_mode,
                                              int transport_driven_external_playback,
                                              int direct_jack_passthrough,
                                              int external_transport_requested,
                                              int client_rate)
{
    const double speed_dir = (speed < 0) ? -1.0 : ((speed > 0) ? 1.0 : 0.0);
    const int speed_mag = (speed_abs < 1) ? 1 : speed_abs;
    double transport_rate = speed_dir * (double)speed_mag * effective_rate;

    const int wants_transport =
        (transport_driven_external_playback && !direct_jack_passthrough)
            ? external_transport_requested
            : 0;

    if(p && (speed >= 0 || !wants_transport))
        p->wav_rev_active = 0;

    if (!wants_transport || !p) {
        const int was_transporting = (p && p->external_audio_transport_active);


        if (fresh != audio_payload_chunk)
            veejay_memcpy(audio_payload_chunk, fresh, out_bytes);

        if(p)
            p->external_audio_transport_active = 0;

        if(was_transporting) {
            vj_external_audio_declick_apply(p,
                                   audio_payload_chunk,
                                   client_frames_to_write,
                                   frame_bytes,
                                   AUDIO_PATH_DIRECT,
                                   speed,
                                   (speed < 0) ? -1 : 1,
                                   AUDIO_EDGE_JUMP,
                                   1);
            vj_external_audio_smooth_block_start(p,
                                                 audio_payload_chunk,
                                                 client_frames_to_write,
                                                 frame_bytes,
                                                 1);
        } else {
            vj_external_audio_store_tail(p,
                                         audio_payload_chunk,
                                         client_frames_to_write,
                                         frame_bytes);
        }

        return;
    }


    if (speed == 0 || fabs(transport_rate) < 0.0001) {
        veejay_memset(audio_payload_chunk, 0, out_bytes);
        vj_external_audio_smooth_block_start(p,
                                             audio_payload_chunk,
                                             client_frames_to_write,
                                             frame_bytes,
                                             1);
        p->external_audio_transport_active = 0;
        return;
    }


    const double transport_rate_abs = fabs(transport_rate);

    if(speed < 0 && p->wav_rev_target_ms >= 0) {
        int edge_reset = 0;
        int rendered = vj_external_audio_render_wav_reverse(p,
                                                            audio_payload_chunk,
                                                            client_frames_to_write,
                                                            frame_bytes,
                                                            transport_rate_abs,
                                                            client_rate,
                                                            &edge_reset);
        if(rendered > 0) {
            p->external_audio_transport_active = 1;
            vj_external_audio_smooth_block_start(p,
                                                 audio_payload_chunk,
                                                 client_frames_to_write,
                                                 frame_bytes,
                                                 edge_reset);
            vj_external_audio_declick_observe(p,
                                     audio_payload_chunk,
                                     client_frames_to_write,
                                     frame_bytes,
                                     AUDIO_PATH_DIRECT,
                                     speed,
                                     -1);
            return;
        }
    }
    p->wav_rev_active = 0;

    if(speed < 0) {
        const int use_reverse_deck =
            (sync_mode != VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY) ||
            (transport_rate_abs > 1.0005);

        if(use_reverse_deck) {
            double reverse_rate = transport_rate_abs;
            int rendered = 0;
            int edge_reset = 0;

            if(reverse_rate < 1.0)
                reverse_rate = 1.0;
            if(reverse_rate > (double)MAX_SPEED)
                reverse_rate = (double)MAX_SPEED;

            if(sync_mode == VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY) {
                rendered = vj_external_audio_render_live_reverse_deck(
                    p,
                    audio_payload_chunk,
                    client_frames_to_write,
                    frame_bytes,
                    reverse_rate,
                    client_rate,
                    VJ_EXTERNAL_AUDIO_LIVE_REVERSE_LATENCY_MS,
                    VJ_EXTERNAL_AUDIO_LIVE_REVERSE_PREROLL_MS,
                    &edge_reset
                );
            } else {
                p->external_audio_live_reverse_valid = 0;
                rendered = vj_external_audio_render_reverse_deck(
                    p,
                    audio_payload_chunk,
                    client_frames_to_write,
                    frame_bytes,
                    reverse_rate,
                    client_rate,
                    VJ_EXTERNAL_AUDIO_REVERSE_LATENCY_MS,
                    0,
                    &edge_reset
                );
            }

            if(rendered > 0) {
                vj_external_audio_smooth_block_start(p,
                                                     audio_payload_chunk,
                                                     client_frames_to_write,
                                                     frame_bytes,
                                                     edge_reset);
                vj_external_audio_declick_observe(p,
                                         audio_payload_chunk,
                                         client_frames_to_write,
                                         frame_bytes,
                                         AUDIO_PATH_DIRECT,
                                         speed,
                                         -1);
                return;
            }
        }
    }

    const int external_pitch_route =
        (transport_rate_abs > 1.0005) &&
        (speed > 0 || sync_mode != VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE);

    if (external_pitch_route) {
        double pitch_rate = transport_rate_abs;
        int pitch_ready;
        int rendered;

        if (pitch_rate < 1.0)
            pitch_rate = 1.0;
        if (pitch_rate > (double)MAX_SPEED)
            pitch_rate = (double)MAX_SPEED;

        pitch_ready = (int)ceil((double)client_frames_to_write * pitch_rate) + 8;

        if (vj_external_audio_history_ready(p, pitch_ready, frame_bytes)) {


            rendered = vj_external_audio_render_tape_deck(p,
                                                       audio_payload_chunk,
                                                       client_frames_to_write,
                                                       frame_bytes,
                                                       pitch_rate,
                                                       (speed < 0),
                                                       client_rate);
            if (rendered > 0) {


                p->external_audio_transport_active = 1;
                vj_external_audio_smooth_block_start(p,
                                                     audio_payload_chunk,
                                                     client_frames_to_write,
                                                     frame_bytes,
                                                     0);
                vj_external_audio_declick_observe(p,
                                         audio_payload_chunk,
                                         client_frames_to_write,
                                         frame_bytes,
                                         AUDIO_PATH_DIRECT,
                                         speed,
                                         (speed < 0) ? -1 : 1);
                return;
            }
        }
    }

    int min_ready = vj_external_audio_min_ready_frames(
        client_frames_to_write,
        transport_rate,
        client_rate
    );

    if (!vj_external_audio_history_ready(p, min_ready, frame_bytes)) {
        const int was_transporting = p->external_audio_transport_active;

        if (fresh != audio_payload_chunk)
            veejay_memcpy(audio_payload_chunk, fresh, out_bytes);

        p->external_audio_transport_active = 0;

        if(was_transporting) {
            vj_external_audio_declick_apply(p,
                                   audio_payload_chunk,
                                   client_frames_to_write,
                                   frame_bytes,
                                   AUDIO_PATH_DIRECT,
                                   speed,
                                   (speed < 0) ? -1 : 1,
                                   AUDIO_EDGE_JUMP,
                                   1);
            vj_external_audio_smooth_block_start(p,
                                                 audio_payload_chunk,
                                                 client_frames_to_write,
                                                 frame_bytes,
                                                 1);
        } else {
            vj_external_audio_store_tail(p,
                                         audio_payload_chunk,
                                         client_frames_to_write,
                                         frame_bytes);
        }

        return;
    }

    int rendered = vj_external_audio_render_transport(p,
                                                      audio_payload_chunk,
                                                      client_frames_to_write,
                                                      frame_bytes,
                                                      transport_rate,
                                                      client_rate);
    if (rendered > 0) {
        vj_external_audio_smooth_block_start(p,
                                             audio_payload_chunk,
                                             client_frames_to_write,
                                             frame_bytes,
                                             0);
        vj_external_audio_declick_observe(p,
                                 audio_payload_chunk,
                                 client_frames_to_write,
                                 frame_bytes,
                                 AUDIO_PATH_DIRECT,
                                 speed,
                                 (speed < 0) ? -1 : 1);
        return;
    }

    if (fresh != audio_payload_chunk)
        veejay_memcpy(audio_payload_chunk, fresh, out_bytes);


    vj_external_audio_declick_apply(p,
                           audio_payload_chunk,
                           client_frames_to_write,
                           frame_bytes,
                           AUDIO_PATH_DIRECT,
                           speed,
                           (speed < 0) ? -1 : 1,
                           AUDIO_EDGE_JUMP,
                           1);
    vj_external_audio_smooth_block_start(p,
                                         audio_payload_chunk,
                                         client_frames_to_write,
                                         frame_bytes,
                                         1);
    p->external_audio_transport_active = 0;
    return;
}

/*
 * Offline renderer of the transport stage for the automatic mux: a
 * performer of its own (history, decks, declick state) that takes the
 * route's 1x stream block by block, as the audio thread does, and gives
 * the block live playback produced from it.
 *
 * It starts from the state the playing performer had when the recording
 * began. That state is taken in two steps: the audio thread, at its next
 * block of a WAV route, copies the small part (cursors, deck state, the
 * resampler and the frames it reads next) into a seed made beforehand
 * (vj_perform_wav_seed_*); the mux worker later copies the history the
 * cursors read from the playing ring, which keeps those frames until it
 * comes round (about four minutes), checked before and after the copy.
 */
#define VJ_WAV_SEED_MIN_SECONDS     8.0     /* history copied at least */
#define VJ_WAV_SEED_SCRATCH_FRAMES  16384   /* resampler frames copied at most */

typedef struct
{
    volatile int seeded;
    long seed_frame;            /* the recorded frame the state was taken at */
    long long block;            /* the audio block it was taken at */
    double wav_pos;             /* WAV frame that block starts at, -1 unknown */
    int client_rate;
    int frame_bytes;
    int sync_key;
    int gen;
    performer_t *live;
    long long abs_write;
    long long oldest;
    long long need;             /* the oldest frame a cursor reads */
    double back_seconds;        /* further history a reverse cursor reads */
    /* the transport fields of performer_t */
    double read_pos;
    double read_vel;
    long long tape_feed_abs;
    int tape_feed_valid;
    int live_reverse_valid;
    long long live_reverse_start;
    long long live_reverse_end;
    int transport_active;
    int last_speed;
    int last_rate_key;
    uint8_t prev_frame[64];
    int prev_valid;
    int prev_frame_bytes;
    void *scratch;              /* vj_scratch_snapshot_* */
} wav_seed_t;

typedef struct
{
    performer_t *p;
    int rate;
    int frame_bytes;
} wav_transport_t;

/* the mode tape deck keys its state with (vj_external_audio_render_tape_deck):
   its read position is in its context buffer, the history position is the feed */
#define VJ_TAPE_DECK_MODE_KEY 2

static volatile uintptr_t wav_seed_pending = 0;
static volatile int wav_seed_busy = 0;

/* the blocks the audio thread appended to the history of a WAV route, and
   the last re-seat it served: the block it starts and the WAV ms it seeks
   to, published under an odd/even sequence (vj_perform_wav_note_seat) */
static volatile long long wav_live_blocks = 0;
static volatile int wav_seat_seq = 0;
static volatile long long wav_seat_block = 0;
static volatile int wav_seat_ms = 0;

/* the inputs the audio thread shaped its blocks with, from the block they
   last changed at (vj_perform_wav_last_xport), published the same way */
static volatile int wav_xport_seq = 0;
static volatile long long wav_xport_block = 0;
static volatile int wav_xport_vals[4] = { 1, 1, 0, 0 };    /* speed, sfd, mode, reset */
static volatile float wav_xport_rate = 1.0f;

/* held while a renderer copies from the playing history, and while that
   history is freed */
static pthread_mutex_t wav_live_lock = PTHREAD_MUTEX_INITIALIZER;

static void vj_perform_wav_live_lock(int lock)
{
    if(lock)
        pthread_mutex_lock(&wav_live_lock);
    else
        pthread_mutex_unlock(&wav_live_lock);
}

void *vj_perform_wav_seed_new(int channels)
{
    wav_seed_t *s = (wav_seed_t*) vj_calloc(sizeof(wav_seed_t));

    if(!s)
        return NULL;
    s->scratch = vj_scratch_snapshot_new(channels, VJ_WAV_SEED_SCRATCH_FRAMES);
    if(!s->scratch) {
        free(s);
        return NULL;
    }
    return s;
}

/* ask the audio thread to take its transport state at its next block of a
   WAV route */
void vj_perform_wav_seed_request(void *ptr)
{
    wav_seed_t *s = (wav_seed_t*)ptr;

    if(!s)
        return;
    atomic_store_int(&s->seeded, 0);
    (void) atomic_exchange_ptr(&wav_seed_pending, (uintptr_t)s);
}

/* withdraw a request; once it returns the audio thread no longer touches
   the seed. Returns 1 when the state was taken. */
int vj_perform_wav_seed_withdraw(void *ptr)
{
    wav_seed_t *s = (wav_seed_t*)ptr;
    uintptr_t expected = (uintptr_t)s;

    if(!s)
        return 0;
    __atomic_compare_exchange_n(&wav_seed_pending, &expected, (uintptr_t)0, 0,
                                __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    while(atomic_load_int(&wav_seed_busy))
        sched_yield();
    return atomic_load_int(&s->seeded);
}

void vj_perform_wav_seed_free(void *ptr)
{
    wav_seed_t *s = (wav_seed_t*)ptr;

    if(!s)
        return;
    vj_perform_wav_seed_withdraw(s);
    vj_scratch_snapshot_free(s->scratch);
    free(s);
}

/* the recorded frame the state was taken at, -1 when it was not taken */
long vj_perform_wav_seed_frame(void *ptr)
{
    wav_seed_t *s = (wav_seed_t*)ptr;
    return (s && atomic_load_int(&s->seeded)) ? s->seed_frame : -1;
}

/* the audio block the state was taken at and the WAV frame that block
   starts at (-1 unknown); 0 when it was not taken */
int vj_perform_wav_seed_block(void *ptr, long long *block, double *wav_pos)
{
    wav_seed_t *s = (wav_seed_t*)ptr;

    if(!s || !atomic_load_int(&s->seeded))
        return 0;
    *block = s->block;
    *wav_pos = s->wav_pos;
    return 1;
}

/* audio thread, the route tick: the WAV is re-seated at ms from the next
   block on */
/* the route tick, on the audio thread before each block: the WAV time of
   the frame the block is for, -1 when no WAV route plays there */
static long wav_route_target_ms = -1;
static int wav_route_loop = 0;
static char wav_route_path[4096];

void vj_perform_wav_note_target(long ms, const char *path, int loop)
{
    wav_route_target_ms = (path && path[0]) ? ms : -1;
    if(path && path[0] && strcmp(path, wav_route_path) != 0)
        snprintf(wav_route_path, sizeof(wav_route_path), "%s", path);
    wav_route_loop = loop;
}

void vj_perform_wav_note_seat(long ms)
{
    const int seq = atomic_load_int(&wav_seat_seq);

    atomic_store_int(&wav_seat_seq, seq + 1);
    __sync_synchronize();
    atomic_store_long_long(&wav_seat_block, atomic_load_long_long(&wav_live_blocks));
    atomic_store_int(&wav_seat_ms, (int)ms);
    __sync_synchronize();
    atomic_store_int(&wav_seat_seq, seq + 2);
}

#ifdef HAVE_JACK
/* audio thread, each block appended to the history: the inputs it is
   shaped with, published when they change */
static void vj_perform_wav_note_xport(int speed, int sfd, int mode, int reset, double rate)
{
    static int valid = 0;
    static int last[4];
    static float last_rate;
    const int v[4] = { speed, sfd, mode, reset };
    const float r = (float)rate;
    const int seq = atomic_load_int(&wav_xport_seq);

    if(valid && v[0] == last[0] && v[1] == last[1] && v[2] == last[2] && v[3] == last[3] && r == last_rate)
        return;
    valid = 1;
    memcpy(last, v, sizeof(last));
    last_rate = r;

    atomic_store_int(&wav_xport_seq, seq + 1);
    __sync_synchronize();
    atomic_store_long_long(&wav_xport_block, atomic_load_long_long(&wav_live_blocks));
    for(int i = 0; i < 4; i++)
        atomic_store_int(&wav_xport_vals[i], v[i]);
    wav_xport_rate = r;
    __sync_synchronize();
    atomic_store_int(&wav_xport_seq, seq + 2);
}
#endif

/* the inputs in force from audio block *block on: returns a sequence
   number that changes with them */
int vj_perform_wav_last_xport(long long *block, int *speed, int *sfd, int *mode, int *reset, float *rate)
{
    for(;;) {
        const int seq = atomic_load_int(&wav_xport_seq);
        if(seq & 1) {
            sched_yield();
            continue;
        }
        __sync_synchronize();
        *block = atomic_load_long_long(&wav_xport_block);
        *speed = atomic_load_int(&wav_xport_vals[0]);
        *sfd = atomic_load_int(&wav_xport_vals[1]);
        *mode = atomic_load_int(&wav_xport_vals[2]);
        *reset = atomic_load_int(&wav_xport_vals[3]);
        *rate = wav_xport_rate;
        __sync_synchronize();
        if(atomic_load_int(&wav_xport_seq) == seq)
            return seq;
    }
}

/* the last re-seat the audio thread served: returns its sequence number
   (it changes with every re-seat) */
int vj_perform_wav_last_seat(long long *block, int *ms)
{
    for(;;) {
        const int seq = atomic_load_int(&wav_seat_seq);
        if(seq & 1) {
            sched_yield();
            continue;
        }
        __sync_synchronize();
        *block = atomic_load_long_long(&wav_seat_block);
        *ms = atomic_load_int(&wav_seat_ms);
        __sync_synchronize();
        if(atomic_load_int(&wav_seat_seq) == seq)
            return seq;
    }
}

/* a cursor that runs backwards reads this much further back */
void vj_perform_wav_seed_reach_back(void *ptr, double seconds)
{
    wav_seed_t *s = (wav_seed_t*)ptr;
    if(s && seconds > 0.0)
        s->back_seconds = seconds;
}

#ifdef HAVE_JACK
/* on the audio thread, before the block's history append: only the small
   state, the history stays where it is */
static void vj_perform_wav_seed_serve(performer_t *live, int frame_bytes, int client_rate, int sync_source,
                                      double wav_pos)
{
    wav_seed_t *s;

    if(__atomic_load_n(&wav_seed_pending, __ATOMIC_ACQUIRE) == 0)
        return;
    if(sync_source != VJ_AUDIO_SYNC_SOURCE_WAV_FILE || !live || !live->external_audio_history ||
       live->external_audio_history_frame_bytes != frame_bytes || client_rate <= 0)
        return;

    atomic_store_int(&wav_seed_busy, 1);
    s = (wav_seed_t*) atomic_exchange_ptr(&wav_seed_pending, 0);
    if(s) {
        const long long abs_write = live->external_audio_history_abs_write;
        const long long avail = (long long)(live->external_audio_history_filled / (size_t)frame_bytes);
        long long need = abs_write;

        if(live->external_audio_transport_active) {
            if(live->external_audio_last_speed == VJ_TAPE_DECK_MODE_KEY) {
                if(live->external_audio_tape_feed_valid)
                    need = live->external_audio_tape_feed_abs;
            }
            else if(live->external_audio_read_pos < (double)need)
                need = (long long)floor(live->external_audio_read_pos);
        }
        if(live->external_audio_live_reverse_valid && live->external_audio_live_reverse_start < need)
            need = live->external_audio_live_reverse_start;

        /* the recorded frame on screen: the last one captured */
        s->seed_frame = vj_audio_mux_captured_frames() - 1;
        if(s->seed_frame < 0)
            s->seed_frame = 0;
        s->block = atomic_load_long_long(&wav_live_blocks);
        s->wav_pos = wav_pos;
        s->client_rate = client_rate;
        s->frame_bytes = frame_bytes;
        s->sync_key = live->external_audio_last_sync_key;
        s->gen = __atomic_load_n(&live->external_audio_history_gen, __ATOMIC_ACQUIRE);
        s->live = live;
        s->abs_write = abs_write;
        s->oldest = abs_write - avail;
        s->need = need;
        s->read_pos = live->external_audio_read_pos;
        s->read_vel = live->external_audio_read_vel;
        s->tape_feed_abs = live->external_audio_tape_feed_abs;
        s->tape_feed_valid = live->external_audio_tape_feed_valid;
        s->live_reverse_valid = live->external_audio_live_reverse_valid;
        s->live_reverse_start = live->external_audio_live_reverse_start;
        s->live_reverse_end = live->external_audio_live_reverse_end;
        s->transport_active = live->external_audio_transport_active;
        s->last_speed = live->external_audio_last_speed;
        s->last_rate_key = live->external_audio_last_rate_key;
        veejay_memcpy(s->prev_frame, live->external_audio_prev_frame, sizeof(s->prev_frame));
        s->prev_valid = live->external_audio_prev_valid;
        s->prev_frame_bytes = live->external_audio_prev_frame_bytes;
        if(live->audio_scratcher)
            vj_scratch_snapshot_take(s->scratch, live->audio_scratcher);
        atomic_store_int(&s->seeded, 1);
    }
    atomic_store_int(&wav_seed_busy, 0);
}
#endif

/* on the renderer's thread: the history the seed's cursors read, from the
   playing ring. Returns 0 when that history is gone (reset, or overwritten
   since). */
static int vj_perform_wav_seed_copy_history(wav_transport_t *t, wav_seed_t *s,
                                            double *lag_seconds, int *cut)
{
    performer_t *p = t->p;
    performer_t *live = s->live;
    const int fb = t->frame_bytes;
    const long long cap = (long long)(p->external_audio_history_capacity / (size_t)fb);
    long long live_cap, abs_now, lo, guard;
    int ok = 0;

    pthread_mutex_lock(&wav_live_lock);
    if(!live || !live->external_audio_history ||
       __atomic_load_n(&live->external_audio_history_gen, __ATOMIC_ACQUIRE) != s->gen)
        goto out;

    live_cap = (long long)(live->external_audio_history_capacity / (size_t)fb);
    /* frames the audio thread may write before it sees a newer abs_write */
    guard = (long long)(live->external_audio_context_capacity / (size_t)fb) + t->rate;

    lo = s->need - t->rate;
    if(lo > s->abs_write - (long long)(VJ_WAV_SEED_MIN_SECONDS * t->rate))
        lo = s->abs_write - (long long)(VJ_WAV_SEED_MIN_SECONDS * t->rate);
    lo -= (long long)(s->back_seconds * (double)t->rate);
    if(lo < s->oldest)
        lo = s->oldest;
    if(s->abs_write - lo > cap)
        lo = s->abs_write - cap;

    abs_now = __atomic_load_n(&live->external_audio_history_abs_write, __ATOMIC_ACQUIRE);
    if(lo < abs_now - live_cap + guard) {
        lo = abs_now - live_cap + guard;
        *cut = 1;
    }
    /* the frames the cursors read next must be there */
    if(lo > s->need || lo >= s->abs_write)
        goto out;

    for(long long a = lo; a < s->abs_write; ) {
        const long long si = a % live_cap;
        const long long di = a % cap;
        long long run = s->abs_write - a;
        if(run > live_cap - si)
            run = live_cap - si;
        if(run > cap - di)
            run = cap - di;
        veejay_memcpy(p->external_audio_history + di * fb,
                      live->external_audio_history + si * fb,
                      (size_t)run * (size_t)fb);
        a += run;
    }

    /* good only if the ring did not come round, or was reset, meanwhile */
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    abs_now = __atomic_load_n(&live->external_audio_history_abs_write, __ATOMIC_ACQUIRE);
    if(__atomic_load_n(&live->external_audio_history_gen, __ATOMIC_ACQUIRE) != s->gen ||
       lo < abs_now - live_cap + (long long)(live->external_audio_context_capacity / (size_t)fb))
        goto out;

    p->external_audio_history_abs_write = s->abs_write;
    p->external_audio_history_write = (size_t)((s->abs_write % cap) * fb);
    p->external_audio_history_filled = (size_t)(s->abs_write - lo) * (size_t)fb;
    p->external_audio_history_frame_bytes = fb;
    *lag_seconds = (double)(s->abs_write - s->need) / (double)t->rate;
    ok = 1;
out:
    pthread_mutex_unlock(&wav_live_lock);
    return ok;
}

static void vj_perform_wav_seed_apply(wav_transport_t *t, wav_seed_t *s)
{
    performer_t *p = t->p;

    p->external_audio_read_pos = s->read_pos;
    p->external_audio_read_vel = s->read_vel;
    p->external_audio_tape_feed_abs = s->tape_feed_abs;
    p->external_audio_tape_feed_valid = s->tape_feed_valid;
    p->external_audio_live_reverse_valid = s->live_reverse_valid;
    p->external_audio_live_reverse_start = s->live_reverse_start;
    p->external_audio_live_reverse_end = s->live_reverse_end;
    p->external_audio_transport_active = s->transport_active;
    p->external_audio_last_speed = s->last_speed;
    p->external_audio_last_rate_key = s->last_rate_key;
    /* the renderer's key keeps 12 bits of the reset counter */
    p->external_audio_last_sync_key = (((s->sync_key >> 16) & 0xfff) << 16) | (s->sync_key & 0xffff);
    veejay_memcpy(p->external_audio_prev_frame, s->prev_frame, sizeof(p->external_audio_prev_frame));
    p->external_audio_prev_valid = s->prev_valid;
    p->external_audio_prev_frame_bytes = s->prev_frame_bytes;
    if(p->audio_scratcher)
        vj_scratch_snapshot_apply(p->audio_scratcher, s->scratch);
}

/*
 * A renderer at audio_rate; seed, when taken at this rate and frame size,
 * gives it the playing state (*seeded 1, with how far behind the newest
 * audio its cursor read and whether its oldest history was gone; -1 the
 * state was taken at another rate or frame size, -2 the history it read
 * was cleared or overwritten since).
 */
void *vj_perform_wav_transport_new(int audio_rate, int audio_chans, int audio_bps, double video_fps,
                                   void *seed, int *seeded, double *lag_seconds, int *cut,
                                   const char *wav_path, int wav_loop)
{
    wav_transport_t *t;
    performer_t *p;
    wav_seed_t *s = (wav_seed_t*)seed;
    double history_seconds = VJ_EXTERNAL_AUDIO_HISTORY_SECONDS;
    uint32_t runtime_audio_len, top_audio_len, history_len;

    *seeded = 0;
    *lag_seconds = 0.0;
    *cut = 0;

    if(audio_rate <= 0 || audio_chans <= 0 || audio_bps <= 0 || video_fps <= 0.0)
        return NULL;

    t = (wav_transport_t*) vj_calloc(sizeof(wav_transport_t));
    p = (performer_t*) vj_calloc(sizeof(performer_t));
    if(!t || !p) {
        free(t);
        free(p);
        return NULL;
    }
    t->p = p;
    p->wav_rev_target_ms = -1;
    if(wav_path && wav_path[0]) {
        snprintf(p->wav_rev_path, sizeof(p->wav_rev_path), "%s", wav_path);
        p->wav_rev_loop = wav_loop;
    }
    t->rate = audio_rate;
    t->frame_bytes = audio_bps;

    /* the sizes vj_perform_init_audio gives the playing performer */
    runtime_audio_len = (uint32_t)(ceil((double)audio_rate * 2.0) * audio_bps) + 4096;
    top_audio_len = (runtime_audio_len > (8 * PERFORM_AUDIO_SIZE)) ? runtime_audio_len : (8 * PERFORM_AUDIO_SIZE);
    if(history_seconds < 8.0)
        history_seconds = 8.0;
    else if(history_seconds > VJ_EXTERNAL_AUDIO_HISTORY_MAX_SECONDS)
        history_seconds = VJ_EXTERNAL_AUDIO_HISTORY_MAX_SECONDS;
    history_len = (uint32_t)(ceil((double)audio_rate * history_seconds) * audio_bps) + top_audio_len;

    p->external_audio_history = (uint8_t*) vj_calloc(sizeof(uint8_t) * history_len);
    p->external_audio_history_capacity = history_len;
    p->external_audio_context = (uint8_t*) vj_calloc(sizeof(uint8_t) * top_audio_len);
    p->external_audio_context_capacity = top_audio_len;
    p->audio_scratcher = vj_scratch_init(audio_chans, audio_rate, (float)video_fps);
    p->external_audio_declick_state = vj_audio_declick_state_new();
    p->external_audio_last_sync_key = -1;

    if(!p->external_audio_history || !p->external_audio_context ||
       !p->audio_scratcher || !p->external_audio_declick_state) {
        vj_perform_wav_transport_free(t);
        return NULL;
    }

    if(s && atomic_load_int(&s->seeded)) {
        if(s->client_rate != audio_rate || s->frame_bytes != audio_bps)
            *seeded = -1;
        else if(!vj_perform_wav_seed_copy_history(t, s, lag_seconds, cut))
            *seeded = -2;
        else {
            vj_perform_wav_seed_apply(t, s);
            *seeded = 1;
        }
    }
    return t;
}

void vj_perform_wav_transport_free(void *ptr)
{
    wav_transport_t *t = (wav_transport_t*)ptr;
    performer_t *p;

    if(!t)
        return;
    p = t->p;
    if(p) {
        /* the renderer keeps a declick state of its own; never leave a slot
           of the shared table behind */
        vj_audio_declick_forget_owner(p);
        vj_audio_mux_wav_reader_close(p->wav_rev_reader);
        free(p->external_audio_history);
        free(p->external_audio_context);
        if(p->audio_scratcher)
            vj_scratch_free(p->audio_scratcher);
        vj_audio_declick_state_free(p->external_audio_declick_state);
        free(p);
    }
    free(t);
}

/*
 * One block of frames. fresh is the route's 1x stream; for a mode whose
 * stream passes the transport stage (clean monitor, trick-play monitor,
 * Track Align) out receives what live playback outputs for it at this
 * speed, frame repeat (sfd) and runtime rate (output fps / clip fps), and
 * frames is returned. Every other mode only moves the history on as live
 * does when the route's mode or Track Align reset counter (12 bits) change,
 * and 0 is returned; sync_mode 0 means no route played,
 * VJ_WAV_TRANSPORT_OTHER_SOURCE one that played another source.
 */
int vj_perform_wav_transport_block(void *ptr,
                                   uint8_t *out,
                                   const uint8_t *fresh,
                                   int frames,
                                   int frame_bytes,
                                   int sync_mode,
                                   int reset_seq,
                                   int speed,
                                   int sfd,
                                   double runtime_rate,
                                   int client_rate,
                                   long wav_ms)
{
    wav_transport_t *t = (wav_transport_t*)ptr;
    performer_t *p = t ? t->p : NULL;

    if(p)
        p->wav_rev_target_ms = (p->wav_rev_path[0] ? wav_ms : -1);
    double effective_rate;
    int key_mode;
    int key_reset;
    int sync_key;
    int external_playback_mode;

    if(!p || !out || !fresh || frames <= 0 || frame_bytes <= 0 || sync_mode <= 0)
        return 0;

    if(sync_mode == VJ_WAV_TRANSPORT_OTHER_SOURCE) {
        /* the route played another source: a key of its own */
        if(p->external_audio_last_sync_key != -2) {
            vj_external_audio_history_reset(p, frame_bytes);
            p->external_audio_last_sync_key = -2;
        }
        return 0;
    }

    external_playback_mode = (sync_mode != VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW) &&
                             vj_audio_sync_mode_uses_external_playback(sync_mode);
    if(!external_playback_mode)
        return 0;

    /* vj_perform_queue_audio_chunk_ext: the history follows the mode */
    key_mode = sync_mode;
    key_reset = reset_seq & 0xfff;
    if(sync_mode == VJ_AUDIO_SYNC_MODE_MONITOR ||
       sync_mode == VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY) {
        key_mode = VJ_AUDIO_SYNC_MODE_MONITOR;
        key_reset = 0;
    }
    sync_key = (key_reset << 16) | ((key_mode & 0xff) << 8) | (VJ_AUDIO_SYNC_SOURCE_WAV_FILE & 0xff);
    if(p->external_audio_last_sync_key != sync_key ||
       p->external_audio_history_frame_bytes != frame_bytes) {
        vj_external_audio_history_reset(p, frame_bytes);
        p->external_audio_last_sync_key = sync_key;
    }

    /* Tempo Bridge reshapes the stream live, which is not done here; its
       reverse reads the WAV itself, as live does */
    if(sync_mode != VJ_AUDIO_SYNC_MODE_MONITOR &&
       sync_mode != VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY &&
       sync_mode != VJ_AUDIO_SYNC_MODE_TRACK_ALIGN &&
       !(sync_mode == VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE && speed < 0 && p->wav_rev_target_ms >= 0 &&
         vj_audio_sync_mode_uses_transport_driven_playback(sync_mode)))
        return 0;

    vj_external_audio_history_append(p, fresh, frames, frame_bytes);

    /* vj_perform_runtime_audio_rate, vj_perform_runtime_effective_audio_rate */
    effective_rate = runtime_rate;
    if(effective_rate < 0.01)
        effective_rate = 0.01;
    else if(effective_rate > 16.0)
        effective_rate = 16.0;
    if(sfd > 1)
        effective_rate /= (double)sfd;
    if(effective_rate < 0.01)
        effective_rate = 0.01;
    else if(effective_rate > 16.0)
        effective_rate = 16.0;

    vj_external_audio_transport_stage(p,
                                      out,
                                      (uint8_t*)fresh,
                                      frames,
                                      frame_bytes,
                                      (size_t)frames * (size_t)frame_bytes,
                                      speed,
                                      speed < 0 ? -speed : speed,
                                      effective_rate,
                                      sync_mode,
                                      vj_audio_sync_mode_uses_transport_driven_playback(sync_mode),
                                      0,
                                      (speed != 1) || (sfd > 1) ||
                                      !vj_perform_external_jack_rate_is_neutral(effective_rate),
                                      client_rate);
    return frames;
}

/* the transport inputs the audio thread reads for the playing source */
void vj_perform_audio_transport_inputs(veejay_t *info, int *speed, int *sfd, double *runtime_rate)
{
    editlist *el = (info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        ? sample_get_editlist(info->uc->sample_id)
        : info->edit_list;

    if(el == NULL)
        el = info->current_edit_list;

    *speed = atomic_load_int(&info->settings->current_playback_speed);
    *sfd = vj_perform_runtime_sfd(info);
    *runtime_rate = vj_perform_runtime_audio_rate(info, el);
}

int vj_perform_queue_audio_chunk_ext(
    veejay_t *info,
    int client_frames_to_write,
    long long target_frame,
    int fade_in,
    uint8_t *audio_payload_chunk
) {
    performer_global_t *g = (performer_global_t*) info->performer;
    performer_t *p = g->A;
    video_playback_setup *settings = info->settings;

    (void)fade_in;

    if (client_frames_to_write <= 0 || audio_payload_chunk == NULL)
        return 0;

    editlist *el = (info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        ? sample_get_editlist(info->uc->sample_id)
        : info->edit_list;

    if (el == NULL)
        el = info->current_edit_list;

    if (el == NULL)
        return 0;

#ifdef HAVE_JACK
    if(!vj_perform_audio_params_valid(el)) {
        if(!vj_perform_prepare_silence_audio_params(el))
            return 0;
    }
#endif

    if (el->audio_bps <= 0)
        return 0;

    const double rate = vj_perform_runtime_audio_rate(info, el);
    const double effective_rate = vj_perform_runtime_effective_audio_rate(info, el);
    const int frame_bytes = el->audio_bps;
    const int speed = atomic_load_int(&settings->current_playback_speed);
    const int speed_abs = (speed < 0) ? -speed : speed;
    const int route_sfd = vj_perform_runtime_sfd(info);
#ifdef HAVE_JACK
    int audio_mix_mode = vj_audio_mix_stream_safe_mode(
        info,
        vj_perform_get_audio_mix_effective_mode(info));
    int sample_audio_source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int sample_audio_profile = 0;
    int sample_audio_mode = SAMPLE_AUDIO_SYNC_OFF;
    long sample_audio_switch_frame = 0;
    long sample_audio_wav_anchor_ms = 0;
    const int sample_audio_configured =
        vj_perform_current_sample_external_audio_configured(info,
                                                            &sample_audio_source,
                                                            &sample_audio_profile,
                                                            &sample_audio_mode,
                                                            &sample_audio_switch_frame,
                                                            &sample_audio_wav_anchor_ms);
    const int sample_bound_external_audio =
        vj_perform_current_sample_external_audio_binding_at(info,
                                                            el,
                                                            target_frame,
                                                            &sample_audio_source,
                                                            &sample_audio_profile,
                                                            &sample_audio_mode);
    const int sample_bound_silence_audio =
        sample_bound_external_audio && sample_audio_source == SAMPLE_AUDIO_SYNC_SOURCE_SILENCE;
    const int sample_bound_original_audio =
        sample_audio_configured && sample_audio_source == SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;

    if(sample_bound_original_audio) {
        audio_mix_mode = VJ_AUDIO_MIX_ORIGINAL_ONLY;
    }
    else if(sample_bound_external_audio) {
        if(audio_mix_mode == VJ_AUDIO_MIX_FOLLOW_ROUTE)
            audio_mix_mode = VJ_AUDIO_MIX_EXTERNAL_ONLY;

        if(!sample_bound_silence_audio) {
            const int wanted_sync_source =
                (sample_audio_source == SAMPLE_AUDIO_SYNC_SOURCE_WAV) ?
                    VJ_AUDIO_SYNC_SOURCE_WAV_FILE : VJ_AUDIO_SYNC_SOURCE_JACK;

            const int wanted_sync_mode = vj_perform_sample_audio_sync_mode_to_vj_mode(sample_audio_mode);

            if(info->uc && info->uc->sample_id > 0 &&
               (!vj_audio_sync_is_enabled(&settings->audio_sync) ||
                atomic_load_int(&settings->audio_sync.source) != wanted_sync_source ||
                atomic_load_int(&settings->audio_sync.mode) != wanted_sync_mode ||
                settings->audio_sync_sample_bound_id != info->uc->sample_id ||
                settings->audio_sync_sample_bound_source != sample_audio_source ||
                settings->audio_sync_sample_bound_profile != sample_audio_profile ||
                settings->audio_sync_sample_bound_mode != sample_audio_mode))
            {
                /* never waits for the route lock: busy, it is tried
                   again with the next block */
                int arm_rc = vj_perform_audio_sync_sample_seek_rearm_try(info,
                                                                         info->uc->sample_id,
                                                                         target_frame,
                                                                         "sample-route-active");
                veejay_msg(VEEJAY_MSG_DEBUG,
                           "[AUDIO-ROUTE] sample=%d source=%s profile=%d mode=%d frame=%lld switch=%ld mix=%d arm=%d",
                           info->uc->sample_id,
                           vj_perform_sample_audio_source_name(sample_audio_source),
                           sample_audio_profile,
                           sample_audio_mode,
                           target_frame,
                           sample_audio_switch_frame,
                           audio_mix_mode,
                           arm_rc);
            }
        }
    }
    else if(sample_audio_configured && target_frame < (long long)sample_audio_switch_frame) {
        audio_mix_mode = VJ_AUDIO_MIX_ORIGINAL_ONLY;
        (void)sample_audio_wav_anchor_ms;
    }
#else
    const int audio_mix_mode = VJ_AUDIO_MIX_FOLLOW_ROUTE;
#endif
    const int external_transport_requested =
        (speed != 1) ||
        (route_sfd > 1) ||
        !vj_perform_external_jack_rate_is_neutral(effective_rate);

    if (frame_bytes <= 0)
        return 0;

#ifdef HAVE_JACK
    if(p) {
        if(p->audio_mix_external_last_frame_bytes != frame_bytes) {
            p->audio_mix_external_entry_ramp_left = 0;
            p->audio_mix_external_last_frame_bytes = frame_bytes;
        }

        if((audio_mix_mode == VJ_AUDIO_MIX_ORIGINAL_EXTERNAL ||
            audio_mix_mode == VJ_AUDIO_MIX_EXTERNAL_ONLY) &&
           p->audio_mix_last_effective_mode != audio_mix_mode) {
            p->audio_mix_external_entry_ramp_left = VJ_AUDIO_MIX_EXTERNAL_ENTRY_RAMP_FRAMES;
            if(audio_mix_mode == VJ_AUDIO_MIX_ORIGINAL_EXTERNAL)
                vj_audio_sync_reset_monitor_transport(&settings->audio_sync);
        }
        else if(audio_mix_mode != VJ_AUDIO_MIX_ORIGINAL_EXTERNAL &&
                audio_mix_mode != VJ_AUDIO_MIX_EXTERNAL_ONLY)
            p->audio_mix_external_entry_ramp_left = 0;

        p->audio_mix_last_effective_mode = audio_mix_mode;
    }
#endif

#ifdef HAVE_JACK
    {
        int sync_enabled = vj_audio_sync_is_enabled(&settings->audio_sync);
        int sync_mode = atomic_load_int(&settings->audio_sync.mode);

        if(sync_enabled &&
           sync_mode == VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW &&
           vj_audio_sync_get_target_mode(&settings->audio_sync) == VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP)
        {
            vj_perform_feed_clip_target_clock(info,
                                              p,
                                              el,
                                              target_frame,
                                              client_frames_to_write,
                                              frame_bytes);
        }
    }
#endif

#ifdef HAVE_JACK
    {
        int guard_seq = 0;
        int guard_left_before = 0;
        int guard_left_after = 0;
        int guard_silence_bytes = 0;
        int guard_fade_bytes = 0;
        int mute_dbg = atomic_load_int(&settings->audio_mute);


        if(vj_perform_audio_source_transition_guard_consume_block(
                client_frames_to_write,
                frame_bytes,
                VJ_RECORD_AUDIO_SOURCE_ORIGINAL,
                mute_dbg,
                &guard_seq,
                &guard_left_before,
                &guard_left_after,
                &guard_silence_bytes,
                &guard_fade_bytes))
        {
            int sync_source_now = atomic_load_int(&settings->audio_sync.source);
            int sync_mode_now = atomic_load_int(&settings->audio_sync.mode);

            vj_jack_set_input_passthrough(0);
            veejay_memset(audio_payload_chunk, 0,
                          (size_t)client_frames_to_write * (size_t)frame_bytes);
            if(p) {
                p->external_audio_transport_active = 0;
                p->external_audio_prev_valid = 0;
            }
            vj_perform_record_sync_audio_tap_write(info,
                                                   audio_payload_chunk,
                                                   client_frames_to_write,
                                                   sync_source_now,
                                                   sync_mode_now);
            return client_frames_to_write;
        }
    }
#endif

#ifdef HAVE_JACK
    if(sample_bound_silence_audio) {
        veejay_memset(audio_payload_chunk, 0,
                      (size_t)client_frames_to_write * (size_t)frame_bytes);
        vj_jack_set_input_passthrough(0);
        if(p) {
            p->external_audio_transport_active = 0;
            p->external_audio_prev_valid = 0;
        }
        vj_perform_record_sync_audio_tap_write(info,
                                               audio_payload_chunk,
                                               client_frames_to_write,
                                               VJ_AUDIO_SYNC_SOURCE_NONE,
                                               VJ_AUDIO_SYNC_MODE_OFF);
        return client_frames_to_write;
    }
#endif

#ifdef HAVE_JACK
    if (vj_audio_sync_is_enabled(&settings->audio_sync) &&
        atomic_load_int(&settings->audio_sync.source) == VJ_AUDIO_SYNC_SOURCE_NONE &&
        audio_mix_mode != VJ_AUDIO_MIX_ORIGINAL_ONLY &&
        audio_mix_mode != VJ_AUDIO_MIX_ORIGINAL_EXTERNAL)
    {
        veejay_memset(audio_payload_chunk, 0,
                      (size_t)client_frames_to_write * (size_t)frame_bytes);
        vj_jack_set_input_passthrough(0);
        if(p) {
            p->external_audio_transport_active = 0;
            p->external_audio_prev_valid = 0;
        }
        vj_perform_record_sync_audio_tap_write(info, audio_payload_chunk,
                                               client_frames_to_write,
                                               VJ_AUDIO_SYNC_SOURCE_NONE,
                                               atomic_load_int(&settings->audio_sync.mode));
        return client_frames_to_write;
    }
#endif

#ifdef HAVE_JACK


    if (frame_bytes > 0 && !(frame_bytes & 1)) {
        int sync_enabled = vj_audio_sync_is_enabled(&settings->audio_sync);
        int sync_mode = atomic_load_int(&settings->audio_sync.mode);


        const int external_playback_mode =
            (sync_mode != VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW) &&
            vj_audio_sync_mode_uses_external_playback(sync_mode);

        const int transport_driven_external_playback =
            external_playback_mode &&
            vj_audio_sync_mode_uses_transport_driven_playback(sync_mode);

        int sync_source_now = atomic_load_int(&settings->audio_sync.source);
        int sync_reset_seq_now = atomic_load_int(&settings->audio_sync.reset_seq);

        const int mode_wants_external_audio =
            (sync_enabled && external_playback_mode && audio_mix_mode != VJ_AUDIO_MIX_ORIGINAL_ONLY);


        const int monitor_neutral_forward =
            (speed == 1 &&
             route_sfd <= 1 &&
             vj_perform_external_jack_rate_is_neutral(effective_rate));

        int direct_jack_passthrough = 0;

        if (sync_enabled &&
            sync_mode == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN &&
            vj_audio_sync_get_target_mode(&settings->audio_sync) == VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP)
        {


            vj_audio_sync_set_track_align_video_fps(
                &settings->audio_sync,
                vj_perform_track_align_source_fps(el)
            );
        }

        if (mode_wants_external_audio) {
            const size_t out_bytes =
                (size_t)client_frames_to_write * (size_t)frame_bytes;
            int client_rate = vj_jack_get_client_samplerate();
            int external_frames = 0;
            uint8_t *fresh = (p && p->top_audio_buffer &&
                              p->top_audio_buffer_capacity >= out_bytes)
                ? p->top_audio_buffer
                : audio_payload_chunk;
            uint8_t *mix_original_bus = NULL;
            int mix_original_ready = 0;

            if((audio_mix_mode == VJ_AUDIO_MIX_ORIGINAL_EXTERNAL ||
                (audio_mix_mode == VJ_AUDIO_MIX_EXTERNAL_ONLY && p &&
                 p->audio_mix_external_entry_ramp_left > 0)) &&
               p && p->audio_render_buffer &&
               p->audio_render_buffer_capacity >= out_bytes)
            {
                mix_original_bus = p->audio_render_buffer;
                mix_original_ready =
                    (vj_perform_render_original_audio_bus(info,
                                                          p,
                                                          el,
                                                          mix_original_bus,
                                                          client_frames_to_write,
                                                          target_frame,
                                                          frame_bytes,
                                                          rate,
                                                          effective_rate,
                                                          speed,
                                                          speed_abs) > 0);
            }

            if (client_rate <= 0)
                client_rate = el->audio_rate;

            sync_mode = atomic_load_int(&settings->audio_sync.mode);
            sync_source_now = atomic_load_int(&settings->audio_sync.source);
            sync_reset_seq_now = atomic_load_int(&settings->audio_sync.reset_seq);

            if (p) {
                int key_mode = sync_mode;
                int key_reset = sync_reset_seq_now & 0xffff;

                if(sync_mode == VJ_AUDIO_SYNC_MODE_MONITOR ||
                   sync_mode == VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY)
                {
                    key_mode = VJ_AUDIO_SYNC_MODE_MONITOR;
                    key_reset = 0;
                }

                int sync_key = (key_reset << 16) |
                               ((key_mode & 0xff) << 8) |
                               (sync_source_now & 0xff);
                int old_sync_key = p->external_audio_last_sync_key;
                if (old_sync_key != sync_key ||
                    p->external_audio_history_frame_bytes != frame_bytes)
                {
                    vj_external_audio_history_reset(p, frame_bytes);
                    if(audio_mix_mode == VJ_AUDIO_MIX_ORIGINAL_EXTERNAL)
                        vj_audio_sync_reset_monitor_transport(&settings->audio_sync);
                    p->external_audio_last_sync_key = sync_key;
                }
            }

            {
                const int clean_direct_monitor =
                    vj_audio_sync_mode_is_clean_monitor(sync_mode);
                const int direct_monitor_passthrough = clean_direct_monitor;
                const int direct_track_align_passthrough =
                    (sync_mode == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN &&
                     monitor_neutral_forward);
                const int transport_blocks_passthrough =
                    (p && p->external_audio_transport_active &&
                     !clean_direct_monitor);

                direct_jack_passthrough =
                    (sync_enabled &&
                     audio_mix_mode != VJ_AUDIO_MIX_ORIGINAL_EXTERNAL &&
                     sync_source_now == VJ_AUDIO_SYNC_SOURCE_JACK &&
                     (direct_monitor_passthrough || direct_track_align_passthrough) &&
                     !transport_blocks_passthrough);

                if(direct_jack_passthrough && clean_direct_monitor && p)
                    p->external_audio_transport_active = 0;
            }

            vj_jack_set_input_passthrough(direct_jack_passthrough &&
                                          !atomic_load_int(&settings->audio_mute));

            if (sync_mode != VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE &&
                sync_mode != VJ_AUDIO_SYNC_MODE_TRACK_ALIGN &&
                sync_mode != VJ_AUDIO_SYNC_MODE_MONITOR &&
                sync_mode != VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY)
            {


                if (p && p->external_audio_transport_active) {
                    vj_external_audio_output_latest_or_silence(p,
                                                               audio_payload_chunk,
                                                               client_frames_to_write,
                                                               frame_bytes);
                    vj_audio_declick_apply(p,
                                           audio_payload_chunk,
                                           client_frames_to_write,
                                           frame_bytes,
                                           AUDIO_PATH_DIRECT,
                                           speed,
                                           (speed < 0) ? -1 : 1,
                                           AUDIO_EDGE_JUMP,
                                           1);
                    vj_external_audio_smooth_block_start(p,
                                                         audio_payload_chunk,
                                                         client_frames_to_write,
                                                         frame_bytes,
                                                         1);
                    p->external_audio_transport_active = 0;
                } else {
                    vj_external_audio_output_latest_or_silence(p,
                                                               audio_payload_chunk,
                                                               client_frames_to_write,
                                                               frame_bytes);
                    vj_external_audio_store_tail(p,
                                                 audio_payload_chunk,
                                                 client_frames_to_write,
                                                 frame_bytes);
                }
                return vj_audio_mixer_finish_external(info,
                                                       mix_original_bus,
                                                       mix_original_ready,
                                                       audio_payload_chunk,
                                                       client_frames_to_write,
                                                       frame_bytes,
                                                       el->audio_chans,
                                                       sync_source_now,
                                                       sync_mode,
                                                       audio_mix_mode);
            }

            if (sync_mode == VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE) {


                vj_perform_feed_clip_target_clock(info,
                                                  p,
                                                  el,
                                                  target_frame,
                                                  client_frames_to_write,
                                                  frame_bytes);

                if(speed < 0) {
                    external_frames = vj_audio_sync_render_monitor_s16(
                        &settings->audio_sync,
                        fresh,
                        client_frames_to_write,
                        frame_bytes,
                        el->audio_chans,
                        client_rate
                    );
                } else {
                    external_frames = vj_audio_sync_render_bridge_s16(
                        &settings->audio_sync,
                        fresh,
                        client_frames_to_write,
                        frame_bytes,
                        el->audio_chans,
                        client_rate
                    );
                }
            } else if (sync_mode == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN) {


                vj_audio_sync_set_track_align_video_fps(
                    &settings->audio_sync,
                    vj_perform_track_align_source_fps(el)
                );

                vj_perform_feed_clip_target_clock(info,
                                                  p,
                                                  el,
                                                  target_frame,
                                                  client_frames_to_write,
                                                  frame_bytes);

                if (direct_jack_passthrough) {
                    external_frames = vj_audio_sync_render_monitor_s16(
                        &settings->audio_sync,
                        fresh,
                        client_frames_to_write,
                        frame_bytes,
                        el->audio_chans,
                        client_rate
                    );

                    if (external_frames > 0) {
                        if (external_frames < client_frames_to_write)
                            vj_audio_pad_exact_tail(fresh,
                                                    external_frames,
                                                    client_frames_to_write,
                                                    frame_bytes);

                        if (p)
                            vj_external_audio_history_append(p,
                                                             fresh,
                                                             client_frames_to_write,
                                                             frame_bytes);

                        vj_perform_feed_beat_analysis(info,
                                                      fresh,
                                                      client_frames_to_write,
                                                      frame_bytes,
                                                      el);
                    }

                    if (external_frames > 0)
                        vj_perform_record_sync_audio_tap_write(info, fresh,
                                                               client_frames_to_write,
                                                               sync_source_now,
                                                               sync_mode);
                    else
                        vj_perform_record_sync_audio_tap_write(info, audio_payload_chunk,
                                                               client_frames_to_write,
                                                               sync_source_now,
                                                               sync_mode);

                    veejay_memset(audio_payload_chunk, 0, out_bytes);
                    return client_frames_to_write;
                }

                external_frames = vj_audio_sync_render_monitor_s16(
                    &settings->audio_sync,
                    fresh,
                    client_frames_to_write,
                    frame_bytes,
                    el->audio_chans,
                    client_rate
                );
            } else {
                if (direct_jack_passthrough) {
                    external_frames = vj_audio_sync_render_monitor_s16(
                        &settings->audio_sync,
                        fresh,
                        client_frames_to_write,
                        frame_bytes,
                        el->audio_chans,
                        client_rate
                    );

                    if (external_frames > 0) {
                        if (external_frames < client_frames_to_write)
                            vj_audio_pad_exact_tail(fresh,
                                                    external_frames,
                                                    client_frames_to_write,
                                                    frame_bytes);

                        if (p)
                            vj_external_audio_history_append(p,
                                                             fresh,
                                                             client_frames_to_write,
                                                             frame_bytes);

                        vj_perform_feed_beat_analysis(info,
                                                      fresh,
                                                      client_frames_to_write,
                                                      frame_bytes,
                                                      el);
                    }

                    if (external_frames > 0)
                        vj_perform_record_sync_audio_tap_write(info, fresh,
                                                               client_frames_to_write,
                                                               sync_source_now,
                                                               sync_mode);
                    else
                        vj_perform_record_sync_audio_tap_write(info, audio_payload_chunk,
                                                               client_frames_to_write,
                                                               sync_source_now,
                                                               sync_mode);

                    veejay_memset(audio_payload_chunk, 0, out_bytes);
                    return client_frames_to_write;
                }

                if(audio_mix_mode == VJ_AUDIO_MIX_ORIGINAL_EXTERNAL &&
                   (sync_mode == VJ_AUDIO_SYNC_MODE_MONITOR ||
                    (sync_mode == VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY &&
                     !external_transport_requested)))
                    external_frames = vj_audio_sync_render_monitor_s16_latency(
                        &settings->audio_sync,
                        fresh,
                        client_frames_to_write,
                        frame_bytes,
                        el->audio_chans,
                        client_rate,
                        VJ_AUDIO_MIX_MONITOR_LATENCY_MS,
                        0
                    );
                else
                    external_frames = vj_audio_sync_render_monitor_s16(
                        &settings->audio_sync,
                        fresh,
                        client_frames_to_write,
                        frame_bytes,
                        el->audio_chans,
                        client_rate
                    );
            }

            if (external_frames <= 0) {

                if(sample_bound_external_audio)
                    veejay_msg(VEEJAY_MSG_DEBUG,
                               "[AUDIO-ROUTE] external render empty sample=%d source=%s profile=%d mode=%d frame=%lld switch=%ld sync_source=%d sync_mode=%d mix=%d",
                               info->uc ? info->uc->sample_id : 0,
                               vj_perform_sample_audio_source_name(sample_audio_source),
                               sample_audio_profile,
                               sample_audio_mode,
                               target_frame,
                               sample_audio_switch_frame,
                               sync_source_now,
                               sync_mode,
                               audio_mix_mode);

                veejay_memset(audio_payload_chunk, 0, out_bytes);
                if (p && p->external_audio_transport_active) {
                    vj_audio_declick_apply(p,
                                           audio_payload_chunk,
                                           client_frames_to_write,
                                           frame_bytes,
                                           AUDIO_PATH_DIRECT,
                                           speed,
                                           (speed < 0) ? -1 : 1,
                                           AUDIO_EDGE_JUMP,
                                           1);
                    vj_external_audio_smooth_block_start(p,
                                                         audio_payload_chunk,
                                                         client_frames_to_write,
                                                         frame_bytes,
                                                         1);
                    p->external_audio_transport_active = 0;
                } else if (p) {
                    vj_external_audio_store_tail(p,
                                                 audio_payload_chunk,
                                                 client_frames_to_write,
                                                 frame_bytes);
                }
                return vj_audio_mixer_finish_external(info,
                                                       mix_original_bus,
                                                       mix_original_ready,
                                                       audio_payload_chunk,
                                                       client_frames_to_write,
                                                       frame_bytes,
                                                       el->audio_chans,
                                                       sync_source_now,
                                                       sync_mode,
                                                       audio_mix_mode);
            }

            if (external_frames < client_frames_to_write)
                vj_audio_pad_external_mix_short(fresh,
                                                external_frames,
                                                client_frames_to_write,
                                                frame_bytes,
                                                audio_mix_mode == VJ_AUDIO_MIX_ORIGINAL_EXTERNAL);

            if (p && fresh != NULL) {
                vj_perform_wav_seed_serve(p, frame_bytes, client_rate, sync_source_now,
                                          vj_audio_sync_wav_block_pos(&info->settings->audio_sync));
                vj_external_audio_history_append(p,
                                                 fresh,
                                                 client_frames_to_write,
                                                 frame_bytes);
                vj_perform_wav_note_xport(speed, route_sfd,
                                          sync_source_now == VJ_AUDIO_SYNC_SOURCE_WAV_FILE ?
                                              sync_mode : VJ_WAV_TRANSPORT_OTHER_SOURCE,
                                          sync_reset_seq_now, rate);
                atomic_add_fetch_old_long_long(&wav_live_blocks, 1);
            }


            vj_external_audio_wav_rev_set(p, wav_route_target_ms, wav_route_path, wav_route_loop);
            vj_external_audio_transport_stage(p,
                                              audio_payload_chunk,
                                              fresh,
                                              client_frames_to_write,
                                              frame_bytes,
                                              out_bytes,
                                              speed,
                                              speed_abs,
                                              effective_rate,
                                              sync_mode,
                                              transport_driven_external_playback,
                                              direct_jack_passthrough,
                                              external_transport_requested,
                                              client_rate);
            return vj_audio_mixer_finish_external(info,
                                                   mix_original_bus,
                                                   mix_original_ready,
                                                   audio_payload_chunk,
                                                   client_frames_to_write,
                                                   frame_bytes,
                                                   el->audio_chans,
                                                   sync_source_now,
                                                   sync_mode,
                                                   audio_mix_mode);
        }
    }
#endif

#ifdef HAVE_JACK
    if(audio_mix_mode == VJ_AUDIO_MIX_EXTERNAL_ONLY) {
        veejay_memset(audio_payload_chunk,
                      0,
                      (size_t)client_frames_to_write * (size_t)frame_bytes);
        return client_frames_to_write;
    }

    if(vj_audio_playback_is_silent_stream(info)) {
        vj_jack_set_input_passthrough(0);
        if(p) {
            p->external_audio_transport_active = 0;
            p->external_audio_prev_valid = 0;
        }
        veejay_memset(audio_payload_chunk,
                      0,
                      (size_t)client_frames_to_write * (size_t)frame_bytes);
        return client_frames_to_write;
    }
#endif

    if (speed_abs == 1 &&
        rate > 0.9995 && rate < 1.0005 &&
        effective_rate > 0.9995 && effective_rate < 1.0005)
    {
        if (!p || !p->top_audio_buffer) {
            veejay_memset(audio_payload_chunk,
                          0,
                          (size_t)client_frames_to_write * (size_t)frame_bytes);
            return client_frames_to_write;
        }

        int got = vj_perform_queue_audio_frame(info,
                                               (void*)p,
                                               p->top_audio_buffer,
                                               speed,
                                               target_frame,
                                               info->uc->sample_id);

        if (got <= 0) {
            veejay_memset(audio_payload_chunk,
                          0,
                          (size_t)client_frames_to_write * (size_t)frame_bytes);
            return client_frames_to_write;
        }

        vj_audio_consume_chain(info, p->top_audio_buffer, got);

        if (got == client_frames_to_write) {
            veejay_memcpy(audio_payload_chunk,
                          p->top_audio_buffer,
                          (size_t)client_frames_to_write * (size_t)frame_bytes);
            vj_perform_feed_beat_analysis(info,
                                          audio_payload_chunk,
                                          client_frames_to_write,
                                          frame_bytes,
                                          el);
            vj_perform_enqueue_output_target_clock(info,
                                                   p,
                                                   el,
                                                   target_frame,
                                                   audio_payload_chunk,
                                                   client_frames_to_write,
                                                   frame_bytes);
            return client_frames_to_write;
        }

        if (!(frame_bytes & 1)) {
            int out = vj_audio_retime_slow_cubic_s16(audio_payload_chunk,
                                                     client_frames_to_write,
                                                     p->top_audio_buffer,
                                                     got,
                                                     frame_bytes,
                                                     1.0);
            vj_perform_feed_beat_analysis(info,
                                          audio_payload_chunk,
                                          client_frames_to_write,
                                          frame_bytes,
                                          el);
            vj_perform_enqueue_output_target_clock(info,
                                                   p,
                                                   el,
                                                   target_frame,
                                                   audio_payload_chunk,
                                                   client_frames_to_write,
                                                   frame_bytes);
            return out;
        }

        int n = (got < client_frames_to_write) ? got : client_frames_to_write;
        if (n > 0)
            veejay_memcpy(audio_payload_chunk,
                          p->top_audio_buffer,
                          (size_t)n * (size_t)frame_bytes);
        vj_audio_pad_exact_tail(audio_payload_chunk,
                                n,
                                client_frames_to_write,
                                frame_bytes);
        vj_perform_feed_beat_analysis(info,
                                      audio_payload_chunk,
                                      client_frames_to_write,
                                      frame_bytes,
                                      el);
        vj_perform_enqueue_output_target_clock(info,
                                               p,
                                               el,
                                               target_frame,
                                               audio_payload_chunk,
                                               client_frames_to_write,
                                               frame_bytes);
        return client_frames_to_write;
    }

    if (effective_rate < 0.9995 && frame_bytes > 0 && !(frame_bytes & 1)) {
        int out = vj_perform_runtime_slow_audio_chunk(info,
                                                      p,
                                                      el,
                                                      audio_payload_chunk,
                                                      client_frames_to_write,
                                                      target_frame,
                                                      frame_bytes,
                                                      effective_rate);
        if(out > 0) {
            vj_perform_feed_beat_analysis(info,
                                          audio_payload_chunk,
                                          client_frames_to_write,
                                          frame_bytes,
                                          el);
            vj_perform_enqueue_output_target_clock(info,
                                                   p,
                                                   el,
                                                   target_frame,
                                                   audio_payload_chunk,
                                                   client_frames_to_write,
                                                   frame_bytes);
        }
        return out;
    }

    int num_samples = vj_perform_queue_audio_frame(info,
                                                   (void*)p,
                                                   p->top_audio_buffer,
                                                   speed,
                                                   target_frame,
                                                   info->uc->sample_id);

    if (num_samples > 0)
        vj_audio_consume_chain(info, p->top_audio_buffer, num_samples);

    int out = vj_perform_retime_audio_chunk(info,
                                            p,
                                            el,
                                            audio_payload_chunk,
                                            client_frames_to_write,
                                            p->top_audio_buffer,
                                            num_samples,
                                            frame_bytes);

    if(out > 0) {
        vj_perform_feed_beat_analysis(info,
                                      audio_payload_chunk,
                                      client_frames_to_write,
                                      frame_bytes,
                                      el);
        vj_perform_enqueue_output_target_clock(info,
                                               p,
                                               el,
                                               target_frame,
                                               audio_payload_chunk,
                                               client_frames_to_write,
                                               frame_bytes);
    }

    return out;
}

static int32_t read_sample(const uint8_t *buf, int bytes_per_sample) {
    int32_t s = 0;

    switch (bytes_per_sample) {
        case 1: s = (int32_t)buf[0]; break; /* 8-bit PCM is unsigned */
        case 2: s = (int16_t)(buf[0] | (buf[1] << 8)); break;
        case 3:
            s = buf[0] | (buf[1] << 8) | (buf[2] << 16);
            if (s & 0x800000) s |= ~0xFFFFFF;
            break;
        case 4:
            s = buf[0] | (buf[1] << 8) | (buf[2] << 16) | (buf[3] << 24);
            break;
        default: s = 0; break;
    }

    return s;
}

static void write_sample(uint8_t *buf, int bytes_per_sample, int32_t s) {
    if (bytes_per_sample == 1) {
        /* 8-bit PCM is unsigned: callers pass the value already offset by 128 */
        buf[0] = (uint8_t)(s < 0 ? 0 : (s > 255 ? 255 : s));
        return;
    }
    if (bytes_per_sample == 4) {
        buf[0] = (uint8_t)s;
        buf[1] = (uint8_t)(s >> 8);
        buf[2] = (uint8_t)(s >> 16);
        buf[3] = (uint8_t)(s >> 24);
        return;
    }
    int32_t max_val = (1 << (bytes_per_sample*8 - 1)) - 1;
    int32_t min_val = -(1 << (bytes_per_sample*8 - 1));
    if (s > max_val) s = max_val;
    if (s < min_val) s = min_val;

    switch (bytes_per_sample) {
        case 1: buf[0] = (uint8_t)s; break;
        case 2:
            buf[0] = s & 0xFF;
            buf[1] = (s >> 8) & 0xFF;
            break;
        case 3:
            buf[0] = s & 0xFF;
            buf[1] = (s >> 8) & 0xFF;
            buf[2] = (s >> 16) & 0xFF;
            break;
        case 4:
            {
                uint32_t u = (uint32_t)s;
                buf[0] = u & 0xFF;
                buf[1] = (u >> 8) & 0xFF;
                buf[2] = (u >> 16) & 0xFF;
                buf[3] = (u >> 24) & 0xFF;
            }
            break;
        default: break;
    }
}

static void vj_audio_apply_volume(uint8_t *data, int frames, int frame_bytes, int channels, int volume)
{
    static const int32_t gain_q31[100] = {
        0, 21474836, 42949673, 64424509, 85899345, 107374182, 128849018, 150323855,
        171798691, 193273528, 214748365, 236223201, 257698038, 279172874, 300647711, 322122547,
        343597384, 365072220, 386547057, 408021893, 429496730, 450971566, 472446403, 493921239,
        515396076, 536870912, 558345748, 579820585, 601295421, 622770258, 644245094, 665719931,
        687194767, 708669604, 730144440, 751619277, 773094113, 794568950, 816043786, 837518623,
        858993459, 880468296, 901943132, 923417969, 944892805, 966367642, 987842478, 1009317315,
        1030792151, 1052266988, 1073741824, 1095216660, 1116691497, 1138166333, 1159641170, 1181116006,
        1202590843, 1224065679, 1245540516, 1267015352, 1288490189, 1309965025, 1331439862, 1352914698,
        1374389535, 1395864371, 1417339208, 1438814044, 1460288881, 1481763717, 1503238554, 1524713390,
        1546188227, 1567663063, 1589137899, 1610612736, 1632087572, 1653562409, 1675037245, 1696512082,
        1717986918, 1739461755, 1760936591, 1782411428, 1803886264, 1825361101, 1846835937, 1868310774,
        1889785610, 1911260447, 1932735283, 1954210120, 1975684956, 1997159793, 2018634629, 2040109466,
        2061584302, 2083059139, 2104533975, 2126008812
    };

    if(!data || frames <= 0 || frame_bytes <= 0)
        return;

    if(volume >= 100)
        return;

    const size_t total_bytes = (size_t)frames * (size_t)frame_bytes;

    if(channels <= 0)
        channels = 1;

    const int bps = frame_bytes / channels;
    if(bps <= 0 || bps > 4 || bps * channels != frame_bytes)
        return;

    if(volume <= 0) {
        /* 8-bit PCM is unsigned; its silence is 0x80 */
        veejay_memset(data, (bps == 1 ? 0x80 : 0), total_bytes);
        return;
    }

    const int64_t gain = gain_q31[volume];
    const size_t elements = (size_t)frames * (size_t)channels;
    uint8_t *p = data;

    switch(bps) {
        case 1:
            for(size_t i = 0; i < elements; i++) {
                const int32_t s = (int32_t)p[i] - 128;
                p[i] = (uint8_t)((int32_t)(((int64_t)s * gain) >> 31) + 128);
            }
            break;

        case 2:
            for(size_t i = 0; i < elements; i++, p += 2) {
                const int32_t s = (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
                const int32_t v = (int32_t)(((int64_t)s * gain) >> 31);
                p[0] = (uint8_t)v;
                p[1] = (uint8_t)(v >> 8);
            }
            break;

        case 3:
            for(size_t i = 0; i < elements; i++, p += 3) {
                int32_t s = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16));
                if(s & 0x800000)
                    s |= ~0xffffff;

                const int32_t v = (int32_t)(((int64_t)s * gain) >> 31);
                p[0] = (uint8_t)v;
                p[1] = (uint8_t)(v >> 8);
                p[2] = (uint8_t)(v >> 16);
            }
            break;

        case 4:
            for(size_t i = 0; i < elements; i++, p += 4) {
                const int32_t s = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                                            ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
                const int32_t v = (int32_t)(((int64_t)s * gain) >> 31);
                p[0] = (uint8_t)v;
                p[1] = (uint8_t)(v >> 8);
                p[2] = (uint8_t)(v >> 16);
                p[3] = (uint8_t)(v >> 24);
            }
            break;
    }
}

static void vj_audio_apply_sample_volume(uint8_t *data, int frames, int frame_bytes, int channels, int sample_id)
{
    int volume;

    if(sample_id <= 0 || !sample_exists(sample_id))
        return;

    volume = sample_get_audio_volume(sample_id);
    if(volume < 0)
        return;

    vj_audio_apply_volume(data, frames, frame_bytes, channels, volume);
}

#define POST_MIX_TRIM 0.70710678f

int vj_audio_crossfade_buffers(
    performer_global_t *g,
    const uint8_t *buf_a,
    const uint8_t *buf_b,
    uint8_t *out,
    int num_samples,
    int num_channels,
    int bytesperframe,
    float t,
    float opacity_a,
    float opacity_b
) {

    if (num_samples <= 0 || num_channels <= 0)
        return 0;

    if (!g->gain_lut[0] || !g->gain_lut[1] || g->gain_lut_len < 2) {
        veejay_memset(out, (bytesperframe == num_channels ? 0x80 : 0),
                      (size_t)num_samples * (size_t)bytesperframe);
        return num_samples;
    }

    t = fminf(fmaxf(t, 0.0f), 1.0f);

    int bps = bytesperframe / num_channels;

    /* the gain table is indexed by transition progress, over its own length */
    const int lut_max = g->gain_lut_len - 1;
    const float fidx = t * (float)lut_max;
    const int idx0 = (int)fidx;
    const int idx1 = (idx0 < lut_max) ? idx0 + 1 : idx0;
    const float frac = fidx - (float)idx0;

    const float g_out =
        g->gain_lut[0][idx0] +
        frac * (g->gain_lut[0][idx1] - g->gain_lut[0][idx0]);

    const float g_in  =
        g->gain_lut[1][idx0] +
        frac * (g->gain_lut[1][idx1] - g->gain_lut[1][idx0]);

    const float gain_a = g_out * opacity_a;
    const float gain_b = g_in  * opacity_b;

    const float max_val =
        (bps == 1) ? 127.0f :
        (bps == 2) ? 32767.0f :
        (bps == 3) ? 8388607.0f :
                     2147483647.0f;

    for (int i = 0; i < num_samples; i++) {
        for (int ch = 0; ch < num_channels; ch++) {
            const int off = (i * num_channels + ch) * bps;

            /* a missing side is silence (128 for unsigned 8-bit PCM) */
            const float silence = (bps == 1) ? 128.0f : 0.0f;
            float sa = buf_a ? (float)read_sample(&buf_a[off], bps) : silence;
            float sb = buf_b ? (float)read_sample(&buf_b[off], bps) : silence;

            if (bps == 1) {
                sa -= 128.0f;
                sb -= 128.0f;
            }

            float mixed = (sa * gain_a + sb * gain_b) * POST_MIX_TRIM;

            if (mixed > max_val) mixed = max_val;
            else if (mixed < -max_val) mixed = -max_val;

            int32_t out_val =
                (bps == 1) ? (int32_t)(mixed + 128.0f)
                           : (int32_t)mixed;

            write_sample(&out[off], bps, out_val);
        }
    }

    return num_samples;
}


static void vj_external_audio_history_reset(performer_t *p, int frame_bytes)
{
    if(!p)
        return;

    p->external_audio_history_write = 0;
    p->external_audio_history_filled = 0;
    p->external_audio_history_frame_bytes = frame_bytes;
    __atomic_store_n(&p->external_audio_history_abs_write, 0, __ATOMIC_RELEASE);
    __atomic_add_fetch(&p->external_audio_history_gen, 1, __ATOMIC_RELEASE);
    p->external_audio_read_pos = 0.0;
    p->external_audio_read_vel = 0.0;
    p->external_audio_live_reverse_valid = 0;
    p->external_audio_live_reverse_start = 0;
    p->external_audio_live_reverse_end = 0;
    p->external_audio_transport_active = 0;
    p->external_audio_last_speed = 0;
    p->external_audio_last_rate_key = 0;
    p->external_audio_last_sync_key = -1;
    p->external_audio_prev_valid = 0;
    p->external_audio_prev_frame_bytes = 0;
    veejay_memset(p->external_audio_prev_frame, 0, sizeof(p->external_audio_prev_frame));

    if(p->audio_scratcher)
        vj_scratch_reset(p->audio_scratcher);
}

static void vj_external_audio_history_append(performer_t *p,
                                             const uint8_t *src,
                                             int frames,
                                             int frame_bytes)
{
    if(!p || !p->external_audio_history || !src || frames <= 0 ||
       frame_bytes <= 0 || p->external_audio_history_capacity <= 0)
        return;

    if(p->external_audio_history_frame_bytes != frame_bytes)
        vj_external_audio_history_reset(p, frame_bytes);

    const size_t cap = p->external_audio_history_capacity;
    size_t bytes = (size_t)frames * (size_t)frame_bytes;

    if(bytes >= cap) {
        const uint8_t *tail = src + (bytes - cap);
        veejay_memcpy(p->external_audio_history, tail, cap);
        p->external_audio_history_write = 0;
        p->external_audio_history_filled = cap;
        __atomic_store_n(&p->external_audio_history_abs_write,
                         p->external_audio_history_abs_write + frames, __ATOMIC_RELEASE);
        return;
    }

    size_t wr = p->external_audio_history_write;
    size_t first = cap - wr;
    if(first > bytes)
        first = bytes;

    veejay_memcpy(p->external_audio_history + wr, src, first);
    if(bytes > first)
        veejay_memcpy(p->external_audio_history, src + first, bytes - first);

    wr += bytes;
    if(wr >= cap)
        wr -= cap;

    p->external_audio_history_write = wr;
    p->external_audio_history_filled =
        (p->external_audio_history_filled + bytes > cap)
            ? cap
            : (p->external_audio_history_filled + bytes);
    __atomic_store_n(&p->external_audio_history_abs_write,
                     p->external_audio_history_abs_write + frames, __ATOMIC_RELEASE);
}

static int vj_external_audio_history_read_latest(performer_t *p,
                                                 uint8_t *dst,
                                                 int wanted_frames,
                                                 int frame_bytes)
{
    if(!p || !p->external_audio_history || !dst || wanted_frames <= 0 ||
       frame_bytes <= 0 || p->external_audio_history_frame_bytes != frame_bytes)
        return 0;

    size_t wanted_bytes = (size_t)wanted_frames * (size_t)frame_bytes;
    size_t avail = p->external_audio_history_filled;

    if(avail <= 0)
        return 0;

    if(wanted_bytes > avail)
        wanted_bytes = avail - (avail % (size_t)frame_bytes);

    if(wanted_bytes <= 0)
        return 0;

    if(p->external_audio_context_capacity > 0 && wanted_bytes > p->external_audio_context_capacity)
        wanted_bytes = p->external_audio_context_capacity -
            (p->external_audio_context_capacity % (size_t)frame_bytes);

    if(wanted_bytes <= 0)
        return 0;

    const size_t cap = p->external_audio_history_capacity;
    size_t start = (p->external_audio_history_write + cap - wanted_bytes) % cap;
    size_t first = cap - start;
    if(first > wanted_bytes)
        first = wanted_bytes;

    veejay_memcpy(dst, p->external_audio_history + start, first);
    if(wanted_bytes > first)
        veejay_memcpy(dst + first, p->external_audio_history, wanted_bytes - first);

    return (int)(wanted_bytes / (size_t)frame_bytes);
}

static int vj_external_audio_output_latest_or_silence(performer_t *p,
                                                      uint8_t *dst,
                                                      int wanted_frames,
                                                      int frame_bytes)
{
    if(!dst || wanted_frames <= 0 || frame_bytes <= 0)
        return 0;

    int got = vj_external_audio_history_read_latest(p,
                                                    dst,
                                                    wanted_frames,
                                                    frame_bytes);

    if(got <= 0) {
        veejay_memset(dst, 0, (size_t)wanted_frames * (size_t)frame_bytes);
        return wanted_frames;
    }

    if(got < wanted_frames)
        vj_audio_pad_exact_tail(dst, got, wanted_frames, frame_bytes);

    return wanted_frames;
}

static int vj_external_audio_history_ready(performer_t *p,
                                           int needed_frames,
                                           int frame_bytes)
{
    if(!p || frame_bytes <= 0 || needed_frames <= 0)
        return 0;

    if(p->external_audio_history_frame_bytes != frame_bytes)
        return 0;

    size_t need = (size_t)needed_frames * (size_t)frame_bytes;
    return p->external_audio_history_filled >= need;
}


static int vj_external_audio_min_ready_frames(int dst_frames,
                                              double transport_rate,
                                              int sample_rate)
{
    double av = fabs(transport_rate);
    int ready = dst_frames * 4;

    if(sample_rate <= 0)
        sample_rate = 44100;

    if(av < 0.01)
        av = 0.01;

    if(transport_rate < 0.0) {
        int rev = sample_rate / 2;
        if(rev > ready)
            ready = rev;
    }
    else if(av > 1.0005) {
        int burst = (int)((double)dst_frames * (av + 4.0));
        int half_sec = sample_rate / 2;
        ready = burst;
        if(half_sec > ready)
            ready = half_sec;
    }
    else if(av < 0.9995) {
        int slow = dst_frames * 8;
        if(slow > ready)
            ready = slow;
    }

    if(ready < dst_frames * 3)
        ready = dst_frames * 3;

    return ready;
}

static inline int16_t vj_external_audio_lerp_s16(int a, int b, double f)
{
    double v = (double)a + ((double)b - (double)a) * f;
    int iv = (int)((v >= 0.0) ? (v + 0.5) : (v - 0.5));

    if(iv < -32768)
        iv = -32768;
    else if(iv > 32767)
        iv = 32767;

    return (int16_t)iv;
}

static inline int16_t vj_external_audio_cubic_s16(int p0, int p1, int p2, int p3, double t)
{
    const double t2 = t * t;
    const double t3 = t2 * t;
    double y = 0.5 * ((2.0 * (double)p1) +
        ((double)(-p0 + p2) * t) +
        ((double)(2 * p0 - 5 * p1 + 4 * p2 - p3) * t2) +
        ((double)(-p0 + 3 * p1 - 3 * p2 + p3) * t3));

    int iv = (int)((y >= 0.0) ? (y + 0.5) : (y - 0.5));
    if(iv < -32768)
        iv = -32768;
    else if(iv > 32767)
        iv = 32767;

    return (int16_t)iv;
}



static inline int16_t vj_external_audio_sample_history_s16(const int16_t *hist,
                                                          int cap_frames,
                                                          int words,
                                                          long long oldest,
                                                          long long newest,
                                                          double pos,
                                                          int channel)
{
    if(pos < (double)oldest)
        pos = (double)oldest;
    else if(pos > (double)newest)
        pos = (double)newest;

    long long ip = (long long)floor(pos);
    double frac = pos - (double)ip;

    long long ip0 = ip - 1;
    long long ip1 = ip;
    long long ip2 = ip + 1;
    long long ip3 = ip + 2;

    if(ip0 < oldest) ip0 = oldest;
    if(ip1 < oldest) ip1 = oldest;
    if(ip2 > newest) ip2 = newest;
    if(ip3 > newest) ip3 = newest;

    int idx0 = (int)(ip0 % (long long)cap_frames);
    int idx1 = (int)(ip1 % (long long)cap_frames);
    int idx2 = (int)(ip2 % (long long)cap_frames);
    int idx3 = (int)(ip3 % (long long)cap_frames);
    if(idx0 < 0) idx0 += cap_frames;
    if(idx1 < 0) idx1 += cap_frames;
    if(idx2 < 0) idx2 += cap_frames;
    if(idx3 < 0) idx3 += cap_frames;

    return vj_external_audio_cubic_s16(
        hist[(idx0 * words) + channel],
        hist[(idx1 * words) + channel],
        hist[(idx2 * words) + channel],
        hist[(idx3 * words) + channel],
        frac
    );
}

static int vj_external_audio_copy_history_window(performer_t *p,
                                                 uint8_t *dst,
                                                 int frames,
                                                 int frame_bytes,
                                                 long long first_abs,
                                                 int reverse)
{
    if(!p || !p->external_audio_history || !dst || frames <= 0 ||
       frame_bytes <= 0 || p->external_audio_history_frame_bytes != frame_bytes)
        return 0;

    const int cap_frames = (int)(p->external_audio_history_capacity / (size_t)frame_bytes);
    const int avail_frames = (int)(p->external_audio_history_filled / (size_t)frame_bytes);

    if(cap_frames <= 0 || avail_frames <= 0)
        return 0;

    const long long newest = p->external_audio_history_abs_write - 1;
    const long long oldest = p->external_audio_history_abs_write - (long long)avail_frames;
    long long last_abs = reverse ? (first_abs - (long long)(frames - 1))
                                 : (first_abs + (long long)(frames - 1));

    if(first_abs < oldest || first_abs > newest || last_abs < oldest || last_abs > newest)
        return 0;

    if(!reverse) {
        int idx = (int)(first_abs % (long long)cap_frames);
        if(idx < 0)
            idx += cap_frames;

        size_t bytes = (size_t)frames * (size_t)frame_bytes;
        size_t off = (size_t)idx * (size_t)frame_bytes;
        size_t cap_bytes = (size_t)cap_frames * (size_t)frame_bytes;
        size_t first = cap_bytes - off;
        if(first > bytes)
            first = bytes;

        veejay_memcpy(dst, p->external_audio_history + off, first);
        if(bytes > first)
            veejay_memcpy(dst + first, p->external_audio_history, bytes - first);
        return frames;
    }

    uint8_t *out = dst;
    for(int i = 0; i < frames; i++) {
        long long abs_pos = first_abs - (long long)i;
        int idx = (int)(abs_pos % (long long)cap_frames);
        if(idx < 0)
            idx += cap_frames;

        veejay_memcpy(out,
                      p->external_audio_history + ((size_t)idx * (size_t)frame_bytes),
                      frame_bytes);
        out += frame_bytes;
    }

    return frames;
}

static int vj_external_audio_render_reverse_deck(performer_t *p,
                                                    uint8_t *dst,
                                                    int dst_frames,
                                                    int frame_bytes,
                                                    double deck_rate,
                                                    int sample_rate,
                                                    int latency_ms,
                                                    int min_history_ms,
                                                    int *edge_reset)
{
    if(!p || !dst || !p->external_audio_history || dst_frames <= 0 ||
       frame_bytes <= 0 || (frame_bytes & 1) ||
       p->external_audio_history_frame_bytes != frame_bytes)
        return 0;

    const int words = frame_bytes / 2;
    const int cap_frames = (int)(p->external_audio_history_capacity / (size_t)frame_bytes);
    const int avail_frames = (int)(p->external_audio_history_filled / (size_t)frame_bytes);

    if(cap_frames <= 8 || avail_frames <= dst_frames + 8)
        return 0;

    if(sample_rate <= 0)
        sample_rate = 44100;

    if(edge_reset)
        *edge_reset = 0;

    if(min_history_ms > 0) {
        int min_history_frames = (sample_rate * min_history_ms) / 1000;
        if(min_history_frames < dst_frames * 4)
            min_history_frames = dst_frames * 4;
        if(avail_frames < min_history_frames)
            return 0;
    }

    if(deck_rate < 1.0)
        deck_rate = 1.0;
    if(deck_rate > (double)MAX_SPEED)
        deck_rate = (double)MAX_SPEED;

    const long long newest = p->external_audio_history_abs_write - 1;
    const long long oldest = p->external_audio_history_abs_write - (long long)avail_frames;

    if(newest <= oldest + (long long)(dst_frames * 4))
        return 0;

    double guard_old = (double)oldest + 8.0;
    int latency = (latency_ms > 0) ? ((sample_rate * latency_ms) / 1000) : (sample_rate / 2);
    if(latency < dst_frames * 4)
        latency = dst_frames * 4;

    double safe_new = (double)newest - (double)latency;
    if(safe_new <= guard_old + (double)(dst_frames * 4)) {
        latency = dst_frames * 4;
        safe_new = (double)newest - (double)latency;
    }

    if(safe_new <= guard_old + (double)(dst_frames * 2))
        return 0;

    const int rate_key = (int)(deck_rate * 1000.0 + 0.5);
    const int mode_key = -3000;

    if(!p->external_audio_transport_active ||
       p->external_audio_last_speed != mode_key)
    {
        p->external_audio_read_pos = safe_new;
        p->external_audio_read_vel = -deck_rate;
        p->external_audio_transport_active = 1;
        p->external_audio_last_speed = mode_key;
        p->external_audio_last_rate_key = rate_key;
    }
    else {
        const double target_vel = -deck_rate;
        double alpha = 0.22;
        if(fabs(target_vel - p->external_audio_read_vel) > 1.0)
            alpha = 0.40;
        p->external_audio_read_vel += (target_vel - p->external_audio_read_vel) * alpha;
        p->external_audio_last_rate_key = rate_key;
    }

    if(p->external_audio_read_vel > -0.01)
        p->external_audio_read_vel = -deck_rate;

    double start = p->external_audio_read_pos;
    double end = start + p->external_audio_read_vel * (double)(dst_frames - 1);

    if(start > safe_new)
        start = safe_new;

    if(end < guard_old) {
        start = safe_new;
        end = start + p->external_audio_read_vel * (double)(dst_frames - 1);
        if(edge_reset)
            *edge_reset = 1;
    }

    if(end < guard_old || start > (double)newest - 4.0)
        return 0;

    p->external_audio_read_pos = start;

    const int16_t *hist = (const int16_t*)p->external_audio_history;
    int16_t *out = (int16_t*)dst;

    for(int i = 0; i < dst_frames; i++) {
        double pos = p->external_audio_read_pos + p->external_audio_read_vel * (double)i;

        if(pos < guard_old)
            pos = guard_old;
        else if(pos > (double)newest - 4.0)
            pos = (double)newest - 4.0;

        long long ip = (long long)floor(pos);
        double frac = pos - (double)ip;

        long long ip0 = ip - 1;
        long long ip1 = ip;
        long long ip2 = ip + 1;
        long long ip3 = ip + 2;

        if(ip0 < oldest) ip0 = oldest;
        if(ip1 < oldest) ip1 = oldest;
        if(ip2 > newest) ip2 = newest;
        if(ip3 > newest) ip3 = newest;

        int idx0 = (int)(ip0 % (long long)cap_frames);
        int idx1 = (int)(ip1 % (long long)cap_frames);
        int idx2 = (int)(ip2 % (long long)cap_frames);
        int idx3 = (int)(ip3 % (long long)cap_frames);
        if(idx0 < 0) idx0 += cap_frames;
        if(idx1 < 0) idx1 += cap_frames;
        if(idx2 < 0) idx2 += cap_frames;
        if(idx3 < 0) idx3 += cap_frames;

        const int b0 = idx0 * words;
        const int b1 = idx1 * words;
        const int b2 = idx2 * words;
        const int b3 = idx3 * words;
        const int bo = i * words;

        for(int c = 0; c < words; c++) {
            out[bo + c] = vj_external_audio_cubic_s16(
                hist[b0 + c],
                hist[b1 + c],
                hist[b2 + c],
                hist[b3 + c],
                frac
            );
        }
    }

    p->external_audio_read_pos += p->external_audio_read_vel * (double)dst_frames;
    return dst_frames;
}



static int vj_external_audio_render_live_reverse_deck(performer_t *p,
                                                      uint8_t *dst,
                                                      int dst_frames,
                                                      int frame_bytes,
                                                      double deck_rate,
                                                      int sample_rate,
                                                      int latency_ms,
                                                      int min_history_ms,
                                                      int *edge_reset)
{
    if(!p || !dst || !p->external_audio_history || dst_frames <= 0 ||
       frame_bytes <= 0 || (frame_bytes & 1) ||
       p->external_audio_history_frame_bytes != frame_bytes)
        return 0;

    const int words = frame_bytes / 2;
    const int cap_frames = (int)(p->external_audio_history_capacity / (size_t)frame_bytes);
    const int avail_frames = (int)(p->external_audio_history_filled / (size_t)frame_bytes);

    if(cap_frames <= 8 || avail_frames <= dst_frames + 8)
        return 0;

    if(sample_rate <= 0)
        sample_rate = 44100;

    if(edge_reset)
        *edge_reset = 0;

    if(deck_rate < 1.0)
        deck_rate = 1.0;
    if(deck_rate > (double)MAX_SPEED)
        deck_rate = (double)MAX_SPEED;

    if(min_history_ms > 0) {
        int min_history_frames = (sample_rate * min_history_ms) / 1000;
        if(min_history_frames < dst_frames * 4)
            min_history_frames = dst_frames * 4;
        if(avail_frames < min_history_frames)
            return 0;
    }

    const long long newest = p->external_audio_history_abs_write - 1;
    const long long oldest = p->external_audio_history_abs_write - (long long)avail_frames;

    if(newest <= oldest + (long long)(dst_frames * 8))
        return 0;

    int latency = (latency_ms > 0) ? ((sample_rate * latency_ms) / 1000) : (sample_rate / 4);
    if(latency < dst_frames * 4)
        latency = dst_frames * 4;

    const long long guard_old = oldest + 16;
    long long safe_new = newest - (long long)latency;

    if(safe_new <= guard_old + (long long)(dst_frames * 4)) {
        latency = dst_frames * 4;
        safe_new = newest - (long long)latency;
    }

    if(safe_new <= guard_old + (long long)(dst_frames * 4))
        return 0;

    int wanted_window = (sample_rate * VJ_EXTERNAL_AUDIO_LIVE_REVERSE_WINDOW_MS) / 1000;
    int min_window = (sample_rate * VJ_EXTERNAL_AUDIO_LIVE_REVERSE_MIN_WINDOW_MS) / 1000;
    int needed = (int)ceil((double)dst_frames * deck_rate) + 32;
    int max_window = (int)(safe_new - guard_old + 1);
    int window;

    if(min_window < needed * 3)
        min_window = needed * 3;

    if(wanted_window < min_window)
        wanted_window = min_window;

    window = wanted_window;
    if(window > max_window)
        window = max_window;

    if(window < needed * 2)
        return 0;

    const int rate_key = (int)(deck_rate * 1000.0 + 0.5);
    const int mode_key = -4100;
    const double target_vel = -deck_rate;
    double next_end = p->external_audio_read_pos + p->external_audio_read_vel * (double)(dst_frames - 1);

    if(!p->external_audio_transport_active ||
       p->external_audio_last_speed != mode_key ||
       !p->external_audio_live_reverse_valid ||
       p->external_audio_read_pos > (double)p->external_audio_live_reverse_end + 2.0 ||
       next_end < (double)p->external_audio_live_reverse_start - (double)dst_frames ||
       p->external_audio_live_reverse_start < guard_old ||
       p->external_audio_live_reverse_end > safe_new + 2)
    {
        long long seg_end = safe_new;
        long long seg_start = seg_end - (long long)window + 1;
        if(seg_start < guard_old)
            seg_start = guard_old;

        if(seg_end <= seg_start + (long long)(needed * 2))
            return 0;

        p->external_audio_live_reverse_start = seg_start;
        p->external_audio_live_reverse_end = seg_end;
        p->external_audio_live_reverse_valid = 1;
        p->external_audio_read_pos = (double)seg_end;
        p->external_audio_read_vel = target_vel;
        p->external_audio_transport_active = 1;
        p->external_audio_last_speed = mode_key;
        p->external_audio_last_rate_key = rate_key;
        if(edge_reset)
            *edge_reset = 1;
    }
    else {
        double alpha = 0.08;
        if(fabs(target_vel - p->external_audio_read_vel) > 1.0)
            alpha = 0.18;
        p->external_audio_read_vel += (target_vel - p->external_audio_read_vel) * alpha;
        p->external_audio_last_rate_key = rate_key;
    }

    if(p->external_audio_read_vel > -0.01)
        p->external_audio_read_vel = target_vel;

    int splice_frames = (sample_rate * VJ_EXTERNAL_AUDIO_LIVE_REVERSE_EDGE_FADE_MS) / 1000;
    if(splice_frames < dst_frames * 2)
        splice_frames = dst_frames * 2;
    if(splice_frames > window / 4)
        splice_frames = window / 4;
    if(splice_frames < dst_frames)
        splice_frames = dst_frames;

    next_end = p->external_audio_read_pos + p->external_audio_read_vel * (double)(dst_frames - 1);

    long long new_seg_end = safe_new;
    long long new_seg_start = new_seg_end - (long long)window + 1;
    if(new_seg_start < guard_old)
        new_seg_start = guard_old;

    const int can_splice =
        (new_seg_end > new_seg_start + (long long)(needed * 2)) &&
        (new_seg_end > p->external_audio_live_reverse_end + (long long)splice_frames);

    if(can_splice &&
       next_end < (double)p->external_audio_live_reverse_start + (double)splice_frames)
    {
        const int16_t *hist = (const int16_t*)p->external_audio_history;
        int16_t *out = (int16_t*)dst;
        const double old_start = p->external_audio_read_pos;
        const double new_start = (double)new_seg_end;
        const double denom = (dst_frames > 1) ? (double)(dst_frames - 1) : 1.0;

        for(int i = 0; i < dst_frames; i++) {
            double t = (double)i / denom;
            double w = t * t * (3.0 - (2.0 * t));
            double old_pos = old_start + p->external_audio_read_vel * (double)i;
            double new_pos = new_start + p->external_audio_read_vel * (double)i;
            const int bo = i * words;

            if(old_pos < (double)p->external_audio_live_reverse_start)
                old_pos = (double)p->external_audio_live_reverse_start;
            else if(old_pos > (double)p->external_audio_live_reverse_end)
                old_pos = (double)p->external_audio_live_reverse_end;

            if(new_pos < (double)new_seg_start)
                new_pos = (double)new_seg_start;
            else if(new_pos > (double)new_seg_end)
                new_pos = (double)new_seg_end;

            for(int c = 0; c < words; c++) {
                int16_t a = vj_external_audio_sample_history_s16(
                    hist, cap_frames, words,
                    p->external_audio_live_reverse_start,
                    p->external_audio_live_reverse_end,
                    old_pos, c
                );
                int16_t b = vj_external_audio_sample_history_s16(
                    hist, cap_frames, words,
                    new_seg_start,
                    new_seg_end,
                    new_pos, c
                );
                out[bo + c] = vj_external_audio_lerp_s16(a, b, w);
            }
        }

        p->external_audio_live_reverse_start = new_seg_start;
        p->external_audio_live_reverse_end = new_seg_end;
        p->external_audio_read_pos = new_start + p->external_audio_read_vel * (double)dst_frames;
        p->external_audio_read_vel += (target_vel - p->external_audio_read_vel) * 0.08;
        p->external_audio_transport_active = 1;
        p->external_audio_last_speed = mode_key;
        p->external_audio_last_rate_key = rate_key;
        return dst_frames;
    }

    if(next_end < (double)p->external_audio_live_reverse_start + 2.0) {
        long long seg_end = safe_new;
        long long seg_start = seg_end - (long long)window + 1;
        if(seg_start < guard_old)
            seg_start = guard_old;

        if(seg_end <= seg_start + (long long)(needed * 2))
            return 0;

        p->external_audio_live_reverse_start = seg_start;
        p->external_audio_live_reverse_end = seg_end;
        p->external_audio_read_pos = (double)seg_end;
        p->external_audio_read_vel = target_vel;
        next_end = p->external_audio_read_pos + p->external_audio_read_vel * (double)(dst_frames - 1);
        if(edge_reset)
            *edge_reset = 1;
    }

    if(next_end < (double)p->external_audio_live_reverse_start ||
       p->external_audio_read_pos > (double)p->external_audio_live_reverse_end + 2.0)
        return 0;

    const int16_t *hist = (const int16_t*)p->external_audio_history;
    int16_t *out = (int16_t*)dst;

    for(int i = 0; i < dst_frames; i++) {
        double pos = p->external_audio_read_pos + p->external_audio_read_vel * (double)i;
        const int bo = i * words;

        if(pos < (double)p->external_audio_live_reverse_start)
            pos = (double)p->external_audio_live_reverse_start;
        else if(pos > (double)p->external_audio_live_reverse_end)
            pos = (double)p->external_audio_live_reverse_end;

        for(int c = 0; c < words; c++) {
            out[bo + c] = vj_external_audio_sample_history_s16(
                hist, cap_frames, words,
                p->external_audio_live_reverse_start,
                p->external_audio_live_reverse_end,
                pos, c
            );
        }
    }

    p->external_audio_read_pos += p->external_audio_read_vel * (double)dst_frames;
    return dst_frames;
}


static int vj_external_audio_render_tape_deck(performer_t *p,
                                              uint8_t *dst,
                                              int dst_frames,
                                              int frame_bytes,
                                              double deck_rate,
                                              int reverse,
                                              int sample_rate)
{
    if(!p || !dst || !p->external_audio_history || !p->external_audio_context ||
       !p->audio_scratcher || dst_frames <= 0 || frame_bytes <= 0 ||
       (frame_bytes & 1) || p->external_audio_history_frame_bytes != frame_bytes)
        return 0;

    if(sample_rate <= 0)
        return 0;

    if(deck_rate < 1.0)
        deck_rate = 1.0;
    if(deck_rate > (double)MAX_SPEED)
        deck_rate = (double)MAX_SPEED;

    const int cap_frames = (int)(p->external_audio_history_capacity / (size_t)frame_bytes);
    const int avail_frames = (int)(p->external_audio_history_filled / (size_t)frame_bytes);
    const int context_cap_frames = (int)(p->external_audio_context_capacity / (size_t)frame_bytes);

    if(cap_frames <= 8 || avail_frames <= dst_frames + 8 || context_cap_frames <= dst_frames + 8)
        return 0;

    const long long newest = p->external_audio_history_abs_write - 1;
    const long long oldest = p->external_audio_history_abs_write - (long long)avail_frames;

    if(newest <= oldest + 32)
        return 0;

    int latency = (sample_rate * 3) / 2;
    int min_latency = dst_frames * 8;
    if(latency < min_latency)
        latency = min_latency;

    long long safe_newest = newest - (long long)latency;
    long long safe_oldest = oldest + 16;

    if(safe_newest <= safe_oldest + (long long)(dst_frames * 4)) {
        latency = sample_rate / 2;
        if(latency < dst_frames * 4)
            latency = dst_frames * 4;
        safe_newest = newest - (long long)latency;
    }

    if(safe_newest <= safe_oldest + (long long)(dst_frames * 4))
        return 0;

    const int target_dir = reverse ? -1 : 1;
    const int prev_dir = (p->external_audio_read_vel < -0.01) ? -1 :
                         ((p->external_audio_read_vel > 0.01) ? 1 : 0);
    const int mode_key = 2;
    const int rate_key = (int)(deck_rate * 1000.0 + 0.5);
    const int hard_reset = (!p->external_audio_transport_active ||
                            p->external_audio_last_speed != mode_key ||
                            !p->external_audio_tape_feed_valid);
    const int sign_change = (!hard_reset &&
                             p->external_audio_transport_active &&
                             prev_dir != 0 &&
                             prev_dir != target_dir);

    int feed_frames = (int)ceil((double)dst_frames * deck_rate) + 8;
    if(feed_frames < dst_frames)
        feed_frames = dst_frames;
    if(feed_frames > context_cap_frames)
        feed_frames = context_cap_frames;

    const int safe_frames = (int)(safe_newest - safe_oldest + 1);
    if(feed_frames > safe_frames)
        feed_frames = safe_frames;
    if(feed_frames < dst_frames)
        return 0;

    int lead_frames = sample_rate / 2;
    int speed_lead = (int)ceil((double)dst_frames * deck_rate * 6.0);
    if(lead_frames < speed_lead)
        lead_frames = speed_lead;
    if(lead_frames > sample_rate * 2)
        lead_frames = sample_rate * 2;
    if(lead_frames > safe_frames - feed_frames)
        lead_frames = safe_frames - feed_frames;
    if(lead_frames < 0)
        lead_frames = 0;

    int reanchor = 0;

    if(hard_reset) {
        if(reverse)
            p->external_audio_tape_feed_abs = safe_newest;
        else
            p->external_audio_tape_feed_abs = safe_newest - (long long)lead_frames - (long long)feed_frames + 1;
        p->external_audio_tape_feed_valid = 1;
        reanchor = 1;
    }

    if(reverse) {
        long long last_abs = p->external_audio_tape_feed_abs - (long long)(feed_frames - 1);
        if(p->external_audio_tape_feed_abs > safe_newest || last_abs < safe_oldest) {
            p->external_audio_tape_feed_abs = safe_newest;
            reanchor = 1;
        }
    } else {
        long long last_abs = p->external_audio_tape_feed_abs + (long long)(feed_frames - 1);
        if(p->external_audio_tape_feed_abs < safe_oldest || last_abs > safe_newest) {
            p->external_audio_tape_feed_abs = safe_newest - (long long)lead_frames - (long long)feed_frames + 1;
            reanchor = 1;
        }
    }

    if(!reverse && p->external_audio_tape_feed_abs < safe_oldest)
        p->external_audio_tape_feed_abs = safe_oldest;
    if(reverse && p->external_audio_tape_feed_abs > safe_newest)
        p->external_audio_tape_feed_abs = safe_newest;

    long long first_abs = p->external_audio_tape_feed_abs;
    long long last_abs = reverse ? (first_abs - (long long)(feed_frames - 1))
                                 : (first_abs + (long long)(feed_frames - 1));

    if(first_abs < safe_oldest || first_abs > safe_newest ||
       last_abs < safe_oldest || last_abs > safe_newest)
        return 0;

    const long long copy_first_abs = reverse ? last_abs : first_abs;

    if(vj_external_audio_copy_history_window(p,
                                             p->external_audio_context,
                                             feed_frames,
                                             frame_bytes,
                                             copy_first_abs,
                                             0) != feed_frames)
        return 0;

    if(hard_reset) {
        vj_scratch_reset(p->audio_scratcher);
        p->external_audio_read_pos = reverse ? (double)(feed_frames - 1) : 0.0;
        p->external_audio_read_vel = reverse ? -deck_rate : deck_rate;
        p->external_audio_transport_active = 1;
        p->external_audio_last_speed = mode_key;
        p->external_audio_last_rate_key = rate_key;
    } else {
        const double target_vel = reverse ? -deck_rate : deck_rate;
        double alpha = sign_change ? 0.12 : 0.18;
        if(fabs(target_vel - p->external_audio_read_vel) > 1.0)
            alpha = sign_change ? 0.22 : 0.35;
        p->external_audio_read_vel += (target_vel - p->external_audio_read_vel) * alpha;
        p->external_audio_last_rate_key = rate_key;
        if(reanchor)
            vj_scratch_soft_reset(p->audio_scratcher);
    }

    double scratch_rate = p->external_audio_read_vel;
    if(scratch_rate > (double)MAX_SPEED)
        scratch_rate = (double)MAX_SPEED;
    else if(scratch_rate < -(double)MAX_SPEED)
        scratch_rate = -(double)MAX_SPEED;

    int produced = vj_scratch_process(p->audio_scratcher,
                                      (short*)dst,
                                      dst_frames,
                                      (const short*)p->external_audio_context,
                                      feed_frames,
                                      scratch_rate);

    if(produced <= 0) {
        vj_scratch_soft_reset(p->audio_scratcher);
        produced = vj_scratch_process(p->audio_scratcher,
                                      (short*)dst,
                                      dst_frames,
                                      (const short*)p->external_audio_context,
                                      feed_frames,
                                      scratch_rate);
    }

    if(produced <= 0)
        return 0;

    if(produced > dst_frames)
        produced = dst_frames;

    if(produced < dst_frames)
        vj_audio_pad_exact_tail(dst, produced, dst_frames, frame_bytes);

    if(sign_change) {
        int edge_speed = (int)(deck_rate + 0.5);
        if(edge_speed < 1)
            edge_speed = 1;
        if(edge_speed > MAX_SPEED)
            edge_speed = MAX_SPEED;
        if(target_dir < 0)
            edge_speed = -edge_speed;

        vj_external_audio_declick_apply(p, dst, dst_frames, frame_bytes,
                                        AUDIO_PATH_DIRECT, edge_speed, target_dir,
                                        AUDIO_EDGE_DIRECTION, 1);
    }

    if(reverse)
        p->external_audio_tape_feed_abs -= (long long)feed_frames;
    else
        p->external_audio_tape_feed_abs += (long long)feed_frames;

    p->external_audio_read_pos += scratch_rate * (double)dst_frames;

    const double phase_limit = (double)sample_rate * 60.0;
    if(p->external_audio_read_pos > phase_limit || p->external_audio_read_pos < -phase_limit)
        p->external_audio_read_pos = fmod(p->external_audio_read_pos, (double)sample_rate);

    return dst_frames;
}

static void vj_external_audio_store_tail(performer_t *p,
                                         const uint8_t *buf,
                                         int frames,
                                         int frame_bytes)
{
    if(!p || !buf || frames <= 0 || frame_bytes <= 0)
        return;

    if(frame_bytes > (int)sizeof(p->external_audio_prev_frame)) {
        p->external_audio_prev_valid = 0;
        p->external_audio_prev_frame_bytes = 0;
        return;
    }

    const uint8_t *last = buf + ((size_t)(frames - 1) * (size_t)frame_bytes);
    veejay_memcpy(p->external_audio_prev_frame, last, frame_bytes);
    p->external_audio_prev_valid = 1;
    p->external_audio_prev_frame_bytes = frame_bytes;
}

static void vj_external_audio_smooth_block_start(performer_t *p,
                                                 uint8_t *buf,
                                                 int frames,
                                                 int frame_bytes,
                                                 int force_edge)
{
    if(!p || !buf || frames <= 0 || frame_bytes <= 0 || (frame_bytes & 1))
        return;

    if(!p->external_audio_prev_valid ||
       p->external_audio_prev_frame_bytes != frame_bytes ||
       frame_bytes > (int)sizeof(p->external_audio_prev_frame))
    {
        vj_external_audio_store_tail(p, buf, frames, frame_bytes);
        return;
    }

    const int words = frame_bytes / 2;
    const int16_t *prev = (const int16_t*)p->external_audio_prev_frame;
    int16_t *out = (int16_t*)buf;


    int peak_delta = 0;
    for(int c = 0; c < words; c++) {
        int d = (int)out[c] - (int)prev[c];
        if(d < 0)
            d = -d;
        if(d > peak_delta)
            peak_delta = d;
    }

    if(!force_edge && peak_delta < 512) {
        vj_external_audio_store_tail(p, buf, frames, frame_bytes);
        return;
    }

    int fade;
    if(force_edge)
        fade = (peak_delta > 12000) ? 160 : ((peak_delta > 6000) ? 128 : 96);
    else
        fade = (peak_delta > 12000) ? 96 : ((peak_delta > 6000) ? 64 : 32);

    if(fade > frames)
        fade = frames;
    if(fade <= 0) {
        vj_external_audio_store_tail(p, buf, frames, frame_bytes);
        return;
    }


    const double denom = (fade > 1) ? (double)(fade - 1) : 1.0;
    for(int i = 0; i < fade; i++) {
        double t = (double)i / denom;
        double w = t * t * (3.0 - (2.0 * t));
        const int bo = i * words;

        for(int c = 0; c < words; c++) {
            double mixed = ((1.0 - w) * (double)prev[c]) +
                           (w * (double)out[bo + c]);
            int v = (int)((mixed >= 0.0) ? (mixed + 0.5) : (mixed - 0.5));
            if(v < -32768) v = -32768;
            else if(v > 32767) v = 32767;
            out[bo + c] = (int16_t)v;
        }
    }

    vj_external_audio_store_tail(p, buf, frames, frame_bytes);
}

static int vj_external_audio_render_transport(performer_t *p,
                                              uint8_t *dst,
                                              int dst_frames,
                                              int frame_bytes,
                                              double transport_rate,
                                              int sample_rate)
{
    if(!p || !dst || !p->external_audio_history || dst_frames <= 0 ||
       frame_bytes <= 0 || (frame_bytes & 1) ||
       p->external_audio_history_frame_bytes != frame_bytes)
        return 0;

    const int words = frame_bytes / 2;
    const int cap_frames = (int)(p->external_audio_history_capacity / (size_t)frame_bytes);
    const int avail_frames = (int)(p->external_audio_history_filled / (size_t)frame_bytes);

    if(cap_frames <= 8 || avail_frames <= dst_frames + 8)
        return 0;

    if(sample_rate <= 0)
        sample_rate = 44100;

    const long long newest = p->external_audio_history_abs_write - 1;
    const long long oldest = p->external_audio_history_abs_write - (long long)avail_frames;

    if(newest <= oldest + 8)
        return 0;

    const double av = fabs(transport_rate);
    int latency = dst_frames * 8;

    if(transport_rate < 0.0) {
        latency = sample_rate / 2;
    } else if(av > 1.0005) {
        latency = sample_rate / 2;
    } else if(av < 0.9995) {
        latency = sample_rate / 4;
    }

    if(latency < dst_frames * 4)
        latency = dst_frames * 4;

    int max_latency = avail_frames - (dst_frames * 3) - 16;
    if(max_latency < dst_frames * 2)
        return 0;
    if(latency > max_latency)
        latency = max_latency;

    const int transport_sign = (transport_rate < 0.0) ? -1 : 1;


    if(!p->external_audio_transport_active ||
       p->external_audio_last_speed != transport_sign)
    {
        p->external_audio_read_pos = (double)newest - (double)latency;
        p->external_audio_read_vel = transport_rate;
        p->external_audio_transport_active = 1;
        p->external_audio_last_speed = transport_sign;
        p->external_audio_last_rate_key = 0;
    }


    double alpha = 0.08;
    if(fabs(transport_rate - p->external_audio_read_vel) > 1.0)
        alpha = 0.14;
    p->external_audio_read_vel += (transport_rate - p->external_audio_read_vel) * alpha;


    const double guard_old = (double)oldest + 4.0;
    const double guard_new = (double)newest - 4.0;
    double start = p->external_audio_read_pos;
    double end = start + p->external_audio_read_vel * (double)(dst_frames - 1);
    double lo = (start < end ? start : end) - 2.0;
    double hi = (start > end ? start : end) + 3.0;

    if(lo < guard_old) {
        if(p->external_audio_read_vel < 0.0) {


            p->external_audio_read_vel *= 0.35;
            p->external_audio_read_pos = guard_old + (double)(dst_frames * 4);
        } else {


            p->external_audio_read_pos = (double)newest - (double)latency;
            if(p->external_audio_read_pos < guard_old + (double)(dst_frames * 2))
                p->external_audio_read_pos = guard_old + (double)(dst_frames * 2);
        }

        start = p->external_audio_read_pos;
        end = start + p->external_audio_read_vel * (double)(dst_frames - 1);
        lo = (start < end ? start : end) - 2.0;
        hi = (start > end ? start : end) + 3.0;

        if(lo < guard_old)
            return 0;
    }

    if(hi > guard_new) {
        if(p->external_audio_read_vel > 1.0) {


            p->external_audio_read_vel += (1.0 - p->external_audio_read_vel) * 0.55;
            end = start + p->external_audio_read_vel * (double)(dst_frames - 1);
            hi = (start > end ? start : end) + 3.0;

            if(hi > guard_new) {
                p->external_audio_read_vel = 1.0;
                p->external_audio_read_pos = guard_new - (double)(dst_frames + 8);
                if(p->external_audio_read_pos < guard_old + (double)(dst_frames * 2))
                    p->external_audio_read_pos = guard_old + (double)(dst_frames * 2);
            }
        } else {
            p->external_audio_read_pos = guard_new - (double)(dst_frames + 8);
        }

        start = p->external_audio_read_pos;
        end = start + p->external_audio_read_vel * (double)(dst_frames - 1);
        lo = (start < end ? start : end) - 2.0;
        hi = (start > end ? start : end) + 3.0;

        if(hi > guard_new || lo < guard_old)
            return 0;
    }

    const int16_t *hist = (const int16_t*)p->external_audio_history;
    int16_t *out = (int16_t*)dst;

    for(int i = 0; i < dst_frames; i++) {
        double pos = p->external_audio_read_pos + p->external_audio_read_vel * (double)i;

        if(pos < guard_old)
            pos = guard_old;
        else if(pos > guard_new)
            pos = guard_new;

        long long ip = (long long)floor(pos);
        double frac = pos - (double)ip;

        long long ip0 = ip - 1;
        long long ip1 = ip;
        long long ip2 = ip + 1;
        long long ip3 = ip + 2;

        if(ip0 < oldest) ip0 = oldest;
        if(ip1 < oldest) ip1 = oldest;
        if(ip2 > newest) ip2 = newest;
        if(ip3 > newest) ip3 = newest;

        int idx0 = (int)(ip0 % (long long)cap_frames);
        int idx1 = (int)(ip1 % (long long)cap_frames);
        int idx2 = (int)(ip2 % (long long)cap_frames);
        int idx3 = (int)(ip3 % (long long)cap_frames);
        if(idx0 < 0) idx0 += cap_frames;
        if(idx1 < 0) idx1 += cap_frames;
        if(idx2 < 0) idx2 += cap_frames;
        if(idx3 < 0) idx3 += cap_frames;

        const int b0 = idx0 * words;
        const int b1 = idx1 * words;
        const int b2 = idx2 * words;
        const int b3 = idx3 * words;
        const int bo = i * words;

        for(int c = 0; c < words; c++) {
            out[bo + c] = vj_external_audio_cubic_s16(
                hist[b0 + c],
                hist[b1 + c],
                hist[b2 + c],
                hist[b3 + c],
                frac
            );
        }
    }

    p->external_audio_read_pos += p->external_audio_read_vel * (double)dst_frames;
    return dst_frames;
}


static double vj_perform_runtime_audio_rate(veejay_t *info, editlist *el)
{
    if (el == NULL || el->video_fps <= 0.0)
        return 1.0;

    video_playback_setup *settings = info->settings;
    double rate = settings->runtime_playback_rate;

    if (rate <= 0.0) {
        double fps = settings->output_fps;
        if (fps <= 0.0)
            fps = el->video_fps;
        rate = (el->video_fps > 0.0) ? fps / (double)el->video_fps : 1.0;
    }

    if (rate < 0.01)
        rate = 0.01;
    else if (rate > 16.0)
        rate = 16.0;

    return rate;
}

static int vj_perform_runtime_sfd(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    int sfd = atomic_load_int(&settings->audio_slice_len);

    if (sfd < 1)
        sfd = settings->sfd;

    if (sfd < 1) {
        if (info->uc != NULL && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
            sfd = sample_get_framedup(info->uc->sample_id);
        else
            sfd = info->sfd;
    }

    if (sfd < 1)
        sfd = 1;
    else if (sfd > MAX_SPEED_AV)
        sfd = MAX_SPEED_AV;

    return sfd;
}

static double vj_perform_runtime_effective_audio_rate(veejay_t *info, editlist *el)
{
    double rate = vj_perform_runtime_audio_rate(info, el);
    const int sfd = vj_perform_runtime_sfd(info);

    if (sfd > 1)
        rate /= (double)sfd;

    if (rate < 0.01)
        rate = 0.01;
    else if (rate > 16.0)
        rate = 16.0;

    return rate;
}


static int vj_perform_runtime_slow_audio_chunk(veejay_t *info,
                                               performer_t *p,
                                               editlist *el,
                                               uint8_t *dst,
                                               int dst_samples,
                                               long long target_frame,
                                               int frame_bytes,
                                               double rate)
{
    if (p == NULL || el == NULL || dst == NULL ||
        dst_samples <= 0 || frame_bytes <= 0)
        return 0;

    if ((frame_bytes & 1) || p->down_sample_buffer == NULL) {
        int pred_len = (el->audio_rate > 0 && el->video_fps > 0.0)
            ? (int)((double)el->audio_rate / (double)el->video_fps)
            : dst_samples;
        if (pred_len < 1)
            pred_len = 1;
        int got = vj_perform_queue_audio_frame(info, (void*)p, p->top_audio_buffer,
                                               atomic_load_int(&info->settings->current_playback_speed),
                                               target_frame, info->uc->sample_id);
        return vj_audio_retime_slow_cubic_s16(dst, dst_samples, p->top_audio_buffer,
                                              got > 0 ? got : pred_len,
                                              frame_bytes, rate);
    }

    video_playback_setup *settings = info->settings;
    performer_global_t *g = (performer_global_t*)info->performer;
    sample_b_t *posdata = (g != NULL && g->A != NULL && p == g->A)
        ? &(g->A->sample_a)
        : ((g != NULL && g->A != NULL) ? &(g->A->sample_b) : &(p->sample_b));
    audio_edge_t *edge = p->audio_edge;

    int pred_len = (el->audio_rate > 0 && el->video_fps > 0.0)
        ? (int)((double)el->audio_rate / (double)el->video_fps)
        : dst_samples;
    if (pred_len < 1)
        pred_len = 1;

    int speed = atomic_load_int(&settings->current_playback_speed);
    int cur_dir = (speed > 0) ? 1 : ((speed < 0) ? -1 : 0);
    int speed_mag = abs(speed);
    if (speed_mag < 1)
        speed_mag = 1;
    if (speed_mag > MAX_SPEED_AV)
        speed_mag = MAX_SPEED_AV;

    int pending_edge = AUDIO_EDGE_NONE;
    int last_dir = 0;
    int direction_flipped = 0;
    if (edge != NULL) {
        pending_edge = atomic_load_int(&edge->pending_edge);
        last_dir = atomic_load_int(&edge->last_direction);
        direction_flipped = (last_dir != 0 && cur_dir != 0 && cur_dir != last_dir);
    }

    if (pending_edge == AUDIO_EDGE_SILENCE && cur_dir != 0)
        pending_edge = AUDIO_EDGE_JUMP;

    if (cur_dir == 0 || pending_edge == AUDIO_EDGE_SILENCE ||
        !el->has_audio || target_frame == -1) {
        veejay_memset(dst, 0, (size_t)dst_samples * (size_t)frame_bytes);
        vj_audio_declick_apply(p, dst, dst_samples, frame_bytes,
                               AUDIO_PATH_SILENCE, 0, 0,
                               pending_edge, direction_flipped);
        vj_perform_clear_audio_edges(info, edge, 0);
        slow_motion_clear_scratch_head(posdata);
        posdata->prev_n_samples = dst_samples;
        return dst_samples;
    }

    int slice_count = vj_perform_runtime_sfd(info);
    int cur_slice = atomic_load_int(&settings->audio_slice);
    cur_slice = (cur_slice < 0) ? 0 : cur_slice;
    cur_slice = (cur_slice >= slice_count) ? (slice_count - 1) : cur_slice;
    const int last_slice = posdata->cur_sfd;
    const int last_slice_count = posdata->scratch_last_sfd;

    double sync_pos = slow_motion_sync_abs_pos(el, posdata, target_frame, pred_len,
                                               slice_count, cur_slice, cur_dir);

    double target_vel = (double)cur_dir * (double)speed_mag * rate;

    const int hard_edge = (pending_edge != AUDIO_EDGE_NONE &&
                           pending_edge != AUDIO_EDGE_DIRECTION);
    const int edge_transition = (pending_edge == AUDIO_EDGE_DIRECTION || direction_flipped);
    const int same_target_frame = (posdata->scratch_initialized &&
                                   posdata->last_resampled_frame == target_frame &&
                                   last_slice == cur_slice &&
                                   last_slice_count == slice_count &&
                                   !hard_edge && !edge_transition);
    if (same_target_frame)
        sync_pos = posdata->scratch_pos;
    const int reset_head = (!posdata->scratch_initialized || hard_edge);

    if (reset_head) {
        posdata->scratch_initialized = 1;
        posdata->scratch_pos = sync_pos;
        posdata->scratch_vel = target_vel;
        posdata->scratch_target_vel = target_vel;
        posdata->scratch_last_dir = cur_dir;
        posdata->scratch_last_sfd = slice_count;
        posdata->cur_sfd = cur_slice;
        posdata->max_sfd = slice_count;
        posdata->scratch_ramp_left = 0;
        posdata->scratch_last_reset = 1;
        posdata->scratch_sync_bias = 0.0;
        posdata->scratch_sync_hold_blocks = 0;
        posdata->scratch_stable_blocks = 0;
        slow_motion_clear_turn_history(posdata);
    } else {
        posdata->scratch_last_reset = 0;
        double dv = fabs(posdata->scratch_target_vel - target_vel);
        if (edge_transition || posdata->scratch_last_dir != cur_dir ||
            posdata->scratch_last_sfd != slice_count || posdata->cur_sfd != cur_slice ||
            dv > 0.0005) {
            int ramp = dst_samples / 2;
            if (ramp < 512)
                ramp = 512;
            if (ramp > 4096)
                ramp = 4096;
            posdata->scratch_ramp_left = ramp;
            posdata->scratch_sync_hold_blocks = 4;
            posdata->scratch_stable_blocks = 0;
        }
        posdata->scratch_target_vel = target_vel;
        posdata->scratch_last_dir = cur_dir;
        posdata->scratch_last_sfd = slice_count;
        posdata->cur_sfd = cur_slice;
        posdata->max_sfd = slice_count;
    }

    if (!reset_head && !edge_transition) {
        double err = sync_pos - posdata->scratch_pos;
        double max_snap = (double)pred_len * 8.0;
        if (fabs(err) > max_snap) {
            posdata->scratch_pos = sync_pos;
            posdata->scratch_vel = target_vel;
            posdata->scratch_ramp_left = 0;
        } else {
            double max_bias = fabs(target_vel) * 0.0125;
            if (max_bias < 0.0001)
                max_bias = 0.0001;
            if (max_bias > 0.006)
                max_bias = 0.006;
            double bias = err / ((double)dst_samples * 64.0);
            bias = slow_motion_clampd(bias, -max_bias, max_bias);
            target_vel += bias;
        }
    }

    double predicted_end = posdata->scratch_pos + target_vel * (double)dst_samples;
    double ctx_abs_start = 0.0;
    int ctx_samples = 0;
    long long ctx_first = 0;
    long long ctx_last = 0;
    slow_scratch_ctx_map_t ctx_map;
    veejay_memset(&ctx_map, 0, sizeof(ctx_map));

    int got_ctx = slow_motion_fetch_scratch_context(info, el, posdata,
                                                    p->down_sample_buffer,
                                                    &ctx_map,
                                                    pred_len,
                                                    frame_bytes,
                                                    speed,
                                                    posdata->scratch_pos,
                                                    predicted_end,
                                                    &ctx_abs_start,
                                                    &ctx_samples,
                                                    &ctx_first,
                                                    &ctx_last);

    if (got_ctx <= 0 || ctx_samples <= 0) {
        veejay_memset(dst, 0, (size_t)dst_samples * (size_t)frame_bytes);
        vj_audio_declick_apply(p, dst, dst_samples, frame_bytes,
                               AUDIO_PATH_SILENCE, 0, 0,
                               pending_edge, direction_flipped);
        vj_perform_clear_audio_edges(info, edge, cur_dir);
        posdata->prev_n_samples = dst_samples;
        return dst_samples;
    }

    double pos0 = posdata->scratch_pos;
    double pos1 = posdata->scratch_pos;
    double vel0 = posdata->scratch_vel;
    double vel1 = posdata->scratch_vel;
    int step_max = 0;
    int step_avg = 0;

    int copied = slow_motion_render_scratch_head_s16(dst,
                                                     dst_samples,
                                                     p->down_sample_buffer,
                                                     ctx_samples,
                                                     ctx_abs_start,
                                                     &ctx_map,
                                                     posdata,
                                                     target_vel,
                                                     sync_pos,
                                                     frame_bytes,
                                                     pred_len,
                                                     edge_transition,
                                                     &step_max,
                                                     &step_avg,
                                                     &pos0,
                                                     &pos1,
                                                     &vel0,
                                                     &vel1);
    if (copied <= 0) {
        veejay_memset(dst, 0, (size_t)dst_samples * (size_t)frame_bytes);
        copied = dst_samples;
    }

    int edge_delta = -1;
    if (posdata->audio_diag_valid && posdata->audio_diag_frame_bytes == frame_bytes)
        edge_delta = vj_audio_frame_delta_s16(dst, posdata->audio_diag_last_frame, frame_bytes);

    if (hard_edge || edge_delta >= 1800 || step_max >= 3200) {
        vj_audio_declick_apply(p, dst, copied, frame_bytes,
                               AUDIO_PATH_SLOW, speed, cur_dir,
                               hard_edge ? pending_edge : AUDIO_EDGE_DIRECTION,
                               direction_flipped || edge_delta >= 1800 || step_max >= 3200);
    } else {
        vj_audio_declick_observe(p, dst, copied, frame_bytes,
                                 AUDIO_PATH_SLOW, speed, cur_dir);
    }

    if (posdata->audio_diag_valid && posdata->audio_diag_frame_bytes == frame_bytes) {
        vj_audio_copy_last_frame(posdata->audio_diag_prev_frame,
                                 (int)sizeof(posdata->audio_diag_prev_frame),
                                 posdata->audio_diag_last_frame, 1, frame_bytes);
    } else {
        veejay_memset(posdata->audio_diag_prev_frame, 0,
                      sizeof(posdata->audio_diag_prev_frame));
    }

    vj_audio_copy_last_frame(posdata->audio_diag_last_frame,
                             (int)sizeof(posdata->audio_diag_last_frame),
                             dst, copied, frame_bytes);
    posdata->audio_diag_valid = 1;
    posdata->audio_diag_frame_bytes = frame_bytes;
    slow_motion_update_turn_history(posdata, dst, copied, frame_bytes);

    posdata->audio_last_stretched_samples = dst_samples;
    posdata->audio_total_samples = ctx_samples;
    posdata->audio_src_offset = (int)((ctx_map.valid)
        ? slow_motion_ctx_exact_to_actual_rel(&ctx_map, posdata->scratch_pos, ctx_samples)
        : (posdata->scratch_pos - ctx_abs_start));
    posdata->last_resampled_frame = target_frame;
    posdata->last_resampled_dir = cur_dir;
    posdata->cur_sfd = cur_slice;
    posdata->max_sfd = slice_count;
    posdata->scratch_last_sfd = slice_count;
    posdata->consumed_samples = 0;
    posdata->prev_n_samples = copied;

    if (edge != NULL)
        edge->ticks_since_last_flip++;

    vj_perform_clear_audio_edges(info, edge, cur_dir);
    return copied;
}

static int vj_audio_retime_slow_cubic_s16(uint8_t *dst, int dst_samples, const uint8_t *src, int src_samples, int frame_bytes, double rate)
{
    if (dst == NULL || dst_samples <= 0 || frame_bytes <= 0)
        return 0;

    if (src == NULL || src_samples <= 0) {
        veejay_memset(dst, 0, dst_samples * frame_bytes);
        return dst_samples;
    }

    if ((frame_bytes & 1) || rate <= 0.0) {
        int n = (src_samples < dst_samples) ? src_samples : dst_samples;
        if (src != dst && n > 0)
            veejay_memcpy(dst, src, n * frame_bytes);
        vj_audio_pad_exact_tail(dst, n, dst_samples, frame_bytes);
        return dst_samples;
    }

    const int words = frame_bytes / 2;
    const int16_t *in = (const int16_t*)src;
    int16_t *out = (int16_t*)dst;
    const int max_index = src_samples - 1;

    if (src_samples == 1) {
        for (int i = 0; i < dst_samples; i++)
            for (int c = 0; c < words; c++)
                out[(i * words) + c] = in[c];
        return dst_samples;
    }

    const double step = ((double)src_samples / (double)dst_samples);

    for (int i = 0; i < dst_samples; i++) {
        double pos = (double)i * step;
        if (pos < 0.0)
            pos = 0.0;
        else if (pos > (double)max_index)
            pos = (double)max_index;

        int idx = (int)floor(pos);
        double frac = pos - (double)idx;

        if (idx < 0) {
            idx = 0;
            frac = 0.0;
        } else if (idx > max_index) {
            idx = max_index;
            frac = 0.0;
        }

        int i0 = idx - 1;
        int i1 = idx;
        int i2 = idx + 1;
        int i3 = idx + 2;

        if (i0 < 0) i0 = 0;
        if (i2 > max_index) i2 = max_index;
        if (i3 > max_index) i3 = max_index;

        const int b0 = i0 * words;
        const int b1 = i1 * words;
        const int b2 = i2 * words;
        const int b3 = i3 * words;
        const int bo = i * words;

        for (int c = 0; c < words; c++) {
            out[bo + c] = slow_motion_cubic_interp_s16(
                in[b0 + c], in[b1 + c], in[b2 + c], in[b3 + c], frac
            );
        }
    }

    return dst_samples;
}

static void vj_audio_pad_exact_tail(uint8_t *dst, int produced, int expected, int frame_bytes)
{
    if (dst == NULL || expected <= 0 || frame_bytes <= 0)
        return;

    if (produced <= 0) {
        veejay_memset(dst, 0, expected * frame_bytes);
        return;
    }

    if (produced >= expected)
        return;

    uint8_t *last = dst + ((size_t)(produced - 1) * (size_t)frame_bytes);
    uint8_t *out = dst + ((size_t)produced * (size_t)frame_bytes);

    for (int i = produced; i < expected; i++) {
        veejay_memcpy(out, last, frame_bytes);
        out += frame_bytes;
    }
}

static int vj_perform_retime_audio_chunk(veejay_t *info,
                                         performer_t *p,
                                         editlist *el,
                                         uint8_t *dst,
                                         int dst_samples,
                                         const uint8_t *src,
                                         int src_samples,
                                         int frame_bytes)
{
    if (dst == NULL || dst_samples <= 0 || frame_bytes <= 0)
        return 0;

    if (src == NULL || src_samples <= 0) {
        veejay_memset(dst, 0, dst_samples * frame_bytes);
        return dst_samples;
    }

    const double rate = vj_perform_runtime_effective_audio_rate(info, el);

    if (rate > 0.9995 && rate < 1.0005) {
        int n = (src_samples < dst_samples) ? src_samples : dst_samples;

        if (src != dst && n > 0)
            veejay_memcpy(dst, src, n * frame_bytes);

        vj_audio_pad_exact_tail(dst, n, dst_samples, frame_bytes);
        return dst_samples;
    }

    if (rate < 0.9995 && !(frame_bytes & 1))
        return vj_audio_retime_slow_cubic_s16(dst, dst_samples, src, src_samples, frame_bytes, rate);

    if ((frame_bytes & 1) || p == NULL || p->audio_scratcher == NULL) {
        int n = (src_samples < dst_samples) ? src_samples : dst_samples;

        if (src != dst && n > 0)
            veejay_memcpy(dst, src, n * frame_bytes);

        vj_audio_pad_exact_tail(dst, n, dst_samples, frame_bytes);
        return dst_samples;
    }

    int produced = vj_scratch_process(p->audio_scratcher,
                                      (short*)dst,
                                      dst_samples,
                                      (const short*)src,
                                      src_samples,
                                      rate);

    if (produced < 0)
        produced = 0;
    if (produced > dst_samples)
        produced = dst_samples;

    vj_audio_pad_exact_tail(dst, produced, dst_samples, frame_bytes);
    return dst_samples;
}


int vj_perform_queue_audio_chunk_crossfade(
    veejay_t *info,
    int client_frames_to_write,
    long long target_frame_a,
    long long target_frame_b,
    uint8_t *audio_payload_chunk,
    int sample_b,
    long long trans_start_frame,
    long long trans_end_frame
) {
    performer_global_t *g = (performer_global_t*) info->performer;
    performer_t *p = g->A;
    performer_t *q = g->B;
    editlist *el = info->current_edit_list;

    if (client_frames_to_write <= 0 || audio_payload_chunk == NULL || el == NULL)
        return 0;

    const int bps = el->audio_bps;
    const int num_channels = el->audio_chans;
    const int speed_a = atomic_load_int(&info->settings->current_playback_speed);
    const int speed_b = sample_get_speed(sample_b);

    int num_samples_a =
        vj_perform_queue_audio_frame(info, (void*)p,
                                     p->top_audio_buffer,
                                     speed_a,
                                     target_frame_a,
                                     info->uc->sample_id);

    if (num_samples_a > 0)
        vj_audio_consume_chain(info, p->top_audio_buffer, num_samples_a);

    int num_samples_b =
        vj_perform_queue_audio_frame(info, (void*)q,
                                     q->top_audio_buffer,
                                     speed_b,
                                     target_frame_b,
                                     sample_b);

    int num_samples = (num_samples_a < num_samples_b)
                        ? num_samples_a
                        : num_samples_b;

    if (num_samples <= 0) {
        veejay_memset(audio_payload_chunk, 0, client_frames_to_write * bps);
        return client_frames_to_write;
    }

    double trans_len = (double)(trans_end_frame - trans_start_frame);
    if (trans_len <= 0.0)
        trans_len = 1.0;

    const double absolute_frame = (double)target_frame_a;
    float t = (float)((absolute_frame - trans_start_frame) / trans_len);
    t = fminf(fmaxf(t, 0.0f), 1.0f);

    if (absolute_frame >= (double)trans_end_frame) {
        vj_audio_crossfade_buffers(
            g,
            NULL,
            (speed_b != 0) ? q->top_audio_buffer : NULL,
            p->audio_render_buffer,
            num_samples,
            num_channels,
            bps,
            1.0f,
            0.0f,
            1.0f
        );
    } else {
        vj_audio_crossfade_buffers(
            g,
            (speed_a != 0) ? p->top_audio_buffer : NULL,
            (speed_b != 0) ? q->top_audio_buffer : NULL,
            p->audio_render_buffer,
            num_samples,
            num_channels,
            bps,
            t,
            1.0f,
            1.0f
        );
    }

    const double rate = vj_perform_runtime_audio_rate(info, el);
    if (rate > 0.9995 && rate < 1.0005) {
        if (num_samples == client_frames_to_write) {
            veejay_memcpy(audio_payload_chunk,
                          p->audio_render_buffer,
                          (size_t)client_frames_to_write * (size_t)bps);
            return client_frames_to_write;
        }

        if (!(bps & 1)) {
            return vj_audio_retime_slow_cubic_s16(audio_payload_chunk,
                                                  client_frames_to_write,
                                                  p->audio_render_buffer,
                                                  num_samples,
                                                  bps,
                                                  1.0);
        }

        int n = (num_samples < client_frames_to_write)
            ? num_samples
            : client_frames_to_write;

        if (n > 0)
            veejay_memcpy(audio_payload_chunk,
                          p->audio_render_buffer,
                          (size_t)n * (size_t)bps);

        vj_audio_pad_exact_tail(audio_payload_chunk,
                                n,
                                client_frames_to_write,
                                bps);
        return client_frames_to_write;
    }

    return vj_perform_retime_audio_chunk(info,
                                         p,
                                         el,
                                         audio_payload_chunk,
                                         client_frames_to_write,
                                         p->audio_render_buffer,
                                         num_samples,
                                         bps);
}

static int vj_perform_queue_audio_frame_buf(veejay_t *info, performer_t *p, uint8_t *a_buf, editlist *el,int speed, long long target_frame, int sample_id )
{
    int num_samples = 0;

    if(!p || !a_buf || !el)
        return 0;

    if(!el->has_audio || speed == 0 || target_frame == -1) {
        num_samples = vj_perform_audio_samples_per_frame(el);
        int bps = el->audio_bps;
        if(num_samples <= 0 || bps <= 0)
            return 0;
        veejay_memset( a_buf, (el->audio_chans > 0 && bps == el->audio_chans ? 0x80 : 0), (size_t)num_samples * (size_t)bps);
        return num_samples;
    }

    if(info->audio != AUDIO_PLAY)
        return num_samples;

    if( el->has_audio )
        num_samples = vj_perform_fill_audio_buffers(info,el, a_buf, p, &(p->play_audio_sample_), target_frame);

    if(num_samples > 0)
        vj_audio_apply_sample_volume(a_buf, num_samples, el->audio_bps, el->audio_chans, sample_id);

    return num_samples;
}

static void vj_perform_track_align_pcm_stats(const uint8_t *data,
                                             int frames,
                                             int frame_bytes,
                                             int channels,
                                             double *rms,
                                             double *peak,
                                             int *nonzero)
{
    int sample_bytes;
    double sum2 = 0.0;
    double pk = 0.0;
    int nz = 0;

    if(rms)
        *rms = 0.0;
    if(peak)
        *peak = 0.0;
    if(nonzero)
        *nonzero = 0;

    if(!data || frames <= 0 || frame_bytes <= 0 || channels <= 0)
        return;

    sample_bytes = frame_bytes / channels;
    if(sample_bytes != 1 && sample_bytes != 2)
        return;

    for(int i = 0; i < frames; i++) {
        const uint8_t *f = data + ((size_t)i * (size_t)frame_bytes);
        double mono = 0.0;

        for(int c = 0; c < channels; c++) {
            int v;
            const uint8_t *p = f + (c * sample_bytes);
            if(sample_bytes == 1)
                v = (((int)p[0] - 128) << 8);
            else
                v = (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
            mono += (double)v * (1.0 / 32768.0);
        }

        mono /= (double)channels;
        if(mono < 0.0)
            mono = -mono;
        if(mono > pk)
            pk = mono;
        if(mono > 0.000030)
            nz++;
        sum2 += mono * mono;
    }

    if(rms)
        *rms = sqrt(sum2 / (double)frames);
    if(peak)
        *peak = pk;
    if(nonzero)
        *nonzero = nz;
}

static int vj_perform_collect_clip_audio_window(veejay_t *info,
                                                performer_t *p,
                                                editlist *el,
                                                long long end_frame,
                                                int video_frames,
                                                int frame_bytes,
                                                uint8_t *dst,
                                                int max_audio_frames)
{
    int total = 0;
    int max_one_frame = 0;
    long long first;

    if(!p || !el || !dst || video_frames <= 0 ||
       frame_bytes <= 0 || max_audio_frames <= 0)
        return 0;

    if(el->audio_rate > 0 && el->video_fps > 0.0)
        max_one_frame = (int)ceil((double)el->audio_rate / (double)el->video_fps) + 128;
    else
        max_one_frame = 4096;
    if(max_one_frame < 256)
        max_one_frame = 256;

    first = end_frame - (long long)video_frames + 1;
    if(first < 0)
        first = 0;

    for(long long vf = first; vf <= end_frame; vf++) {
        int room = max_audio_frames - total;
        int got;
        if(room <= 0 || room < max_one_frame)
            break;

        got = vj_el_get_audio_frame(el, vf, dst + ((size_t)total * (size_t)frame_bytes));
        if(got <= 0)
            continue;
        if(got > room)
            got = room;
        total += got;
    }

    return total;
}


static void vj_perform_track_align_clear_candidate(performer_t *p)
{
    if(!p)
        return;
    p->track_align_candidate_ms = 0;
    p->track_align_candidate_delta = 0;
    p->track_align_candidate_conf = 0;
    p->track_align_candidate_margin = 0;
    p->track_align_candidate_last_conf = 0;
    p->track_align_candidate_last_margin = 0;
    p->track_align_candidate_sum_conf = 0;
    p->track_align_candidate_sum_margin = 0;
    p->track_align_candidate_count = 0;
    p->track_align_candidate_kind = VJ_TRACK_ALIGN_CANDIDATE_NONE;
}

static void vj_perform_track_align_clear_wide_buckets(performer_t *p)
{
    if(!p)
        return;
    for(int i = 0; i < VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS; i++) {
        p->track_align_wide_bucket_ms[i] = 0;
        p->track_align_wide_bucket_delta[i] = 0;
        p->track_align_wide_bucket_score[i] = 0;
        p->track_align_wide_bucket_obs[i] = 0;
        p->track_align_wide_bucket_min_conf[i] = 0;
        p->track_align_wide_bucket_min_margin[i] = 0;
        p->track_align_wide_bucket_last_conf[i] = 0;
        p->track_align_wide_bucket_last_margin[i] = 0;
    }
    p->track_align_wide_bucket_large_seen = 0;
}

static int vj_perform_track_align_bucket_tolerance_frames(double fps)
{
    int tol = (int)(fps * ((double)VJ_TRACK_ALIGN_WIDE_BUCKET_TOLERANCE_MS / 1000.0) + 0.5);
    if(tol < 6)
        tol = 6;
    return tol;
}

static int vj_perform_track_align_bucket_score_value(int conf, int margin)
{
    int m = margin;
    int c = conf;
    if(c < 0) c = 0;
    if(c > 100) c = 100;
    if(m < 0) m = 0;
    if(m > 50) m = 50;
    return c + (m * 2);
}

static int vj_perform_track_align_bucket_same(int a, int b, int tol)
{
    if(a == 0 || b == 0)
        return 0;
    if((a < 0 && b > 0) || (a > 0 && b < 0))
        return 0;
    return abs(a - b) <= tol;
}

static int vj_perform_track_align_hint_window_frames(double fps)
{
    int w = (int)(fps * ((double)VJ_TRACK_ALIGN_WIDE_HINT_ACCEPT_MS / 1000.0) + 0.5);
    if(w < 8)
        w = 8;
    return w;
}

static int vj_perform_track_align_hint_rank_conf(int conf,
                                                 int delta,
                                                 int hint_delta,
                                                 int hint_have,
                                                 double fps)
{
    int ranked = conf;
    int w;

    if(!hint_have || hint_delta == 0 || delta == 0)
        return ranked;

    w = vj_perform_track_align_hint_window_frames(fps);
    if(abs(delta - hint_delta) <= w) {
        ranked += 8;
    } else if((delta < 0 && hint_delta < 0) || (delta > 0 && hint_delta > 0)) {
        ranked -= 10;
    } else {
        ranked -= 18;
    }

    if(ranked < 0)
        ranked = 0;
    if(ranked > 100)
        ranked = 100;
    return ranked;
}

static int vj_perform_track_align_update_wide_bucket(performer_t *p,
                                                     long now_ms,
                                                     int delta,
                                                     int conf,
                                                     int margin,
                                                     double fps,
                                                     int live_delta,
                                                     int live_conf,
                                                     int live_have,
                                                     int *winner_delta,
                                                     int *winner_conf,
                                                     int *winner_margin,
                                                     int *winner_obs,
                                                     int *winner_score,
                                                     int *runner_score,
                                                     int *small_alias_blocked,
                                                     int *strong_one_shot)
{
    int tol;
    int bucket_index = -1;
    int empty_index = -1;
    int weakest_index = 0;
    int weakest_score = 0x7fffffff;
    int score;
    int best_i = -1;
    int second_i = -1;
    int best_score = -1;
    int second_score = -1;
    int large_frames;
    int small_frames;
    int abs_delta;
    int large_competing = 0;

    if(winner_delta) *winner_delta = delta;
    if(winner_conf) *winner_conf = conf;
    if(winner_margin) *winner_margin = margin;
    if(winner_obs) *winner_obs = 0;
    if(winner_score) *winner_score = 0;
    if(runner_score) *runner_score = 0;
    if(small_alias_blocked) *small_alias_blocked = 0;
    if(strong_one_shot) *strong_one_shot = 0;

    if(!p || delta == 0)
        return 0;

    tol = vj_perform_track_align_bucket_tolerance_frames(fps);
    large_frames = (int)(fps * ((double)VJ_TRACK_ALIGN_WIDE_BUCKET_LARGE_MS / 1000.0) + 0.5);
    small_frames = (int)(fps * ((double)VJ_TRACK_ALIGN_WIDE_BUCKET_SMALL_ALIAS_MS / 1000.0) + 0.5);
    if(large_frames < tol * 2)
        large_frames = tol * 2;
    if(small_frames < tol)
        small_frames = tol;

    for(int i = 0; i < VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS; i++) {
        long age = (p->track_align_wide_bucket_ms[i] > 0) ? (now_ms - p->track_align_wide_bucket_ms[i]) : 0;
        if(p->track_align_wide_bucket_ms[i] > 0 &&
           (age < 0 || age > VJ_TRACK_ALIGN_WIDE_BUCKET_TTL_MS))
        {
            p->track_align_wide_bucket_ms[i] = 0;
            p->track_align_wide_bucket_delta[i] = 0;
            p->track_align_wide_bucket_score[i] = 0;
            p->track_align_wide_bucket_obs[i] = 0;
            p->track_align_wide_bucket_min_conf[i] = 0;
            p->track_align_wide_bucket_min_margin[i] = 0;
            p->track_align_wide_bucket_last_conf[i] = 0;
            p->track_align_wide_bucket_last_margin[i] = 0;
        }

        if(p->track_align_wide_bucket_ms[i] == 0) {
            if(empty_index < 0)
                empty_index = i;
            continue;
        }

        if(vj_perform_track_align_bucket_same(p->track_align_wide_bucket_delta[i], delta, tol))
            bucket_index = i;

        if(p->track_align_wide_bucket_score[i] < weakest_score) {
            weakest_score = p->track_align_wide_bucket_score[i];
            weakest_index = i;
        }
    }

    if(bucket_index < 0)
        bucket_index = (empty_index >= 0) ? empty_index : weakest_index;

    score = vj_perform_track_align_bucket_score_value(conf, margin);
    if(live_have && live_conf >= VJ_TRACK_ALIGN_WIDE_HINT_MIN_CONF && live_delta != 0) {
        int live_window = vj_perform_track_align_hint_window_frames(fps);
        if(abs(delta - live_delta) <= live_window) {
            score += VJ_TRACK_ALIGN_WIDE_HINT_SCORE_BONUS;
        } else if((delta < 0 && live_delta < 0) || (delta > 0 && live_delta > 0)) {
            score -= (VJ_TRACK_ALIGN_WIDE_HINT_FAR_PENALTY / 2);
        } else {
            score -= VJ_TRACK_ALIGN_WIDE_HINT_FAR_PENALTY;
        }
        if(score < 0)
            score = 0;
    }

    if(p->track_align_wide_bucket_ms[bucket_index] == 0 ||
       !vj_perform_track_align_bucket_same(p->track_align_wide_bucket_delta[bucket_index], delta, tol))
    {
        p->track_align_wide_bucket_ms[bucket_index] = now_ms;
        p->track_align_wide_bucket_delta[bucket_index] = delta;
        p->track_align_wide_bucket_score[bucket_index] = score;
        p->track_align_wide_bucket_obs[bucket_index] = 1;
        p->track_align_wide_bucket_min_conf[bucket_index] = conf;
        p->track_align_wide_bucket_min_margin[bucket_index] = margin;
    } else {
        int obs = p->track_align_wide_bucket_obs[bucket_index];
        if(obs < 1) obs = 1;
        p->track_align_wide_bucket_delta[bucket_index] =
            ((p->track_align_wide_bucket_delta[bucket_index] * obs) + delta) / (obs + 1);
        p->track_align_wide_bucket_score[bucket_index] += score;
        p->track_align_wide_bucket_obs[bucket_index] = obs + 1;
        if(conf < p->track_align_wide_bucket_min_conf[bucket_index])
            p->track_align_wide_bucket_min_conf[bucket_index] = conf;
        if(margin < p->track_align_wide_bucket_min_margin[bucket_index])
            p->track_align_wide_bucket_min_margin[bucket_index] = margin;
    }

    p->track_align_wide_bucket_ms[bucket_index] = now_ms;
    p->track_align_wide_bucket_last_conf[bucket_index] = conf;
    p->track_align_wide_bucket_last_margin[bucket_index] = margin;

    p->track_align_wide_bucket_large_seen = 0;
    for(int i = 0; i < VJ_TRACK_ALIGN_WIDE_VOTE_BUCKETS; i++) {
        if(p->track_align_wide_bucket_ms[i] == 0)
            continue;
        if(abs(p->track_align_wide_bucket_delta[i]) >= large_frames)
            p->track_align_wide_bucket_large_seen = 1;

        if(p->track_align_wide_bucket_score[i] > best_score) {
            second_score = best_score;
            second_i = best_i;
            best_score = p->track_align_wide_bucket_score[i];
            best_i = i;
        } else if(p->track_align_wide_bucket_score[i] > second_score) {
            second_score = p->track_align_wide_bucket_score[i];
            second_i = i;
        }
    }

    if(best_i < 0)
        return 0;

    abs_delta = abs(p->track_align_wide_bucket_delta[best_i]);

    if(second_i >= 0 && abs_delta <= small_frames &&
       abs(p->track_align_wide_bucket_delta[second_i]) >= large_frames &&
       p->track_align_wide_bucket_score[second_i] >= (best_score / 2))
    {
        large_competing = 1;
    }

    if(abs_delta <= small_frames && p->track_align_wide_bucket_large_seen)
        large_competing = 1;

    if(large_competing && small_alias_blocked)
        *small_alias_blocked = 1;

    if(strong_one_shot) {
        *strong_one_shot = (p->track_align_wide_bucket_obs[best_i] <= 1 &&
                            abs_delta >= large_frames &&
                            p->track_align_wide_bucket_last_conf[best_i] >= VJ_TRACK_ALIGN_WIDE_BUCKET_STRONG_ONE_SHOT_CONF &&
                            p->track_align_wide_bucket_last_margin[best_i] >= VJ_TRACK_ALIGN_WIDE_BUCKET_STRONG_ONE_SHOT_MARGIN);
    }

    if(live_have && live_conf >= VJ_TRACK_ALIGN_WIDE_HINT_MIN_CONF) {
        int live_bonus_tol = tol * 2;
        if(vj_perform_track_align_bucket_same(live_delta,
                                              p->track_align_wide_bucket_delta[best_i],
                                              live_bonus_tol))
        {
            p->track_align_wide_bucket_score[best_i] += 12;
            best_score += 12;
        }
    }

    if(winner_delta) *winner_delta = p->track_align_wide_bucket_delta[best_i];
    if(winner_conf) *winner_conf = p->track_align_wide_bucket_min_conf[best_i];
    if(winner_margin) *winner_margin = p->track_align_wide_bucket_min_margin[best_i];
    if(winner_obs) *winner_obs = p->track_align_wide_bucket_obs[best_i];
    if(winner_score) *winner_score = best_score;
    if(runner_score) *runner_score = (second_score > 0) ? second_score : 0;

    if(large_competing)
        return 0;

    return 1;
}

static int vj_perform_track_align_candidate_same(int old_delta,
                                                 int new_delta,
                                                 int tolerance_frames)
{
    if(old_delta == 0 || new_delta == 0)
        return 0;
    if((old_delta > 0 && new_delta < 0) ||
       (old_delta < 0 && new_delta > 0))
        return 0;
    return abs(new_delta - old_delta) <= tolerance_frames;
}

static void vj_perform_track_align_mark_acquired(performer_t *p,
                                                 long now_ms,
                                                 int delta_frames,
                                                 const char *reason)
{
    if(!p)
        return;

    p->track_align_last_wide_snap_ms = now_ms;
    p->track_align_last_wide_snap_delta = delta_frames;
    vj_perform_track_align_clear_candidate(p);
    vj_perform_track_align_clear_wide_buckets(p);

}

static void vj_perform_track_align_candidate_conflict(performer_t *p,
                                                      int kind,
                                                      int delta,
                                                      int conf,
                                                      int margin,
                                                      int tolerance_frames,
                                                      const char *reason)
{
    if(!p || p->track_align_candidate_kind == VJ_TRACK_ALIGN_CANDIDATE_NONE)
        return;

    if(conf < VJ_TRACK_ALIGN_WIDE_CONFLICT_MIN_CONF ||
       margin < VJ_TRACK_ALIGN_WIDE_CONFLICT_MIN_MARGIN)
        return;

    if(p->track_align_candidate_kind != kind ||
       !vj_perform_track_align_candidate_same(p->track_align_candidate_delta,
                                              delta,
                                              tolerance_frames))
    {
        vj_perform_track_align_clear_candidate(p);
    }
}

static void vj_perform_track_align_expire_candidate(performer_t *p,
                                                    long now_ms,
                                                    const char *reason)
{
    long age_ms;

    if(!p || p->track_align_candidate_kind == VJ_TRACK_ALIGN_CANDIDATE_NONE ||
       p->track_align_candidate_ms == 0)
        return;

    age_ms = now_ms - p->track_align_candidate_ms;
    if(age_ms < 0 || age_ms <= VJ_TRACK_ALIGN_WIDE_CANDIDATE_TTL_MS)
        return;

    vj_perform_track_align_clear_candidate(p);
}


static int vj_perform_track_align_live_required_conf(int abs_offset_ms,
                                                     int candidate_count,
                                                     int after_snap)
{


    double min_offset = (double)VJ_TRACK_ALIGN_LIVE_SNAP_MIN_OFFSET_MS;
    double span = (double)VJ_TRACK_ALIGN_LIVE_DYNAMIC_FULL_SCALE_MS - min_offset;
    double norm;
    int max_conf;
    int min_conf;
    int distance_bonus;
    int stable_bonus;
    int required;

    if(abs_offset_ms <= 0)
        return VJ_TRACK_ALIGN_LIVE_SNAP_MIN_CONF;

    if(span < 1000.0)
        span = 1000.0;

    norm = ((double)abs_offset_ms - min_offset) / span;
    if(norm < 0.0)
        norm = 0.0;
    else if(norm > 1.0)
        norm = 1.0;

    max_conf = VJ_TRACK_ALIGN_LIVE_SNAP_MIN_CONF;
    min_conf = after_snap ? VJ_TRACK_ALIGN_LIVE_SNAP_MIN_CONF
                          : VJ_TRACK_ALIGN_LIVE_SNAP_LARGE_CONF;

    distance_bonus = (int)(sqrt(norm) *
                           (double)(max_conf - min_conf) + 0.5);

    stable_bonus = (candidate_count > 1) ? ((candidate_count - 1) * 4) : 0;
    if(stable_bonus > 8)
        stable_bonus = 8;

    required = max_conf - distance_bonus - stable_bonus;

    if(required < min_conf)
        required = min_conf;
    if(required > max_conf)
        required = max_conf;

    return required;
}

static int vj_perform_track_align_live_required_stable(int abs_offset_ms,
                                                       int candidate_count,
                                                       int after_snap)
{
    double min_offset = (double)VJ_TRACK_ALIGN_LIVE_SNAP_MIN_OFFSET_MS;
    double span = (double)VJ_TRACK_ALIGN_LIVE_DYNAMIC_FULL_SCALE_MS - min_offset;
    double norm;

    if(after_snap)
        return VJ_TRACK_ALIGN_LIVE_SNAP_STABLE_COUNT;

    if(span < 1000.0)
        span = 1000.0;

    norm = ((double)abs_offset_ms - min_offset) / span;
    if(norm < 0.0)
        norm = 0.0;
    else if(norm > 1.0)
        norm = 1.0;


    if(norm >= 0.28 && candidate_count >= 1)
        return VJ_TRACK_ALIGN_LIVE_SNAP_LARGE_STABLE_COUNT;

    return VJ_TRACK_ALIGN_LIVE_SNAP_STABLE_COUNT;
}


static int vj_perform_track_align_try_settled_servo(veejay_t *info,
                                                    performer_t *p,
                                                    int live_ms,
                                                    int live_conf,
                                                    long now_ms,
                                                    double fps,
                                                    const char *reason)
{
    int abs_live_ms;
    int live_delta;
    int sign;
    long age;

    if(!p || fps <= 0.0)
        return 0;

    if(p->track_align_last_wide_snap_ms == 0)
        return 0;

    abs_live_ms = abs(live_ms);
    if(abs_live_ms < VJ_TRACK_ALIGN_SETTLED_SERVO_MIN_OFFSET_MS ||
       abs_live_ms > VJ_TRACK_ALIGN_SETTLED_SERVO_MAX_OFFSET_MS ||
       live_conf < VJ_TRACK_ALIGN_SETTLED_SERVO_MIN_CONF)
    {
        if(abs_live_ms < VJ_TRACK_ALIGN_REACQUIRE_SETTLED_MAX_OFFSET_MS ||
           live_conf < (VJ_TRACK_ALIGN_SETTLED_SERVO_MIN_CONF - 8))
        {
            p->track_align_servo_candidate_ms = 0;
            p->track_align_servo_sign = 0;
            p->track_align_servo_count = 0;
            p->track_align_servo_min_conf = 0;
        }
        return 0;
    }

    live_delta = (int)(((double)live_ms * fps / 1000.0) +
                       (live_ms >= 0 ? 0.5 : -0.5));
    if(live_delta == 0)
        return 0;

    sign = (live_delta > 0) ? 1 : -1;
    age = (p->track_align_servo_candidate_ms > 0) ?
          (now_ms - p->track_align_servo_candidate_ms) : -1;

    if(p->track_align_servo_candidate_ms > 0 &&
       age >= 0 && age <= VJ_TRACK_ALIGN_SETTLED_SERVO_CANDIDATE_TTL_MS &&
       p->track_align_servo_sign == sign)
    {
        if(p->track_align_servo_count < VJ_TRACK_ALIGN_SETTLED_SERVO_STABLE_COUNT)
            p->track_align_servo_count++;
        if(p->track_align_servo_min_conf <= 0 ||
           live_conf < p->track_align_servo_min_conf)
            p->track_align_servo_min_conf = live_conf;
    }
    else {
        p->track_align_servo_sign = sign;
        p->track_align_servo_count = 1;
        p->track_align_servo_min_conf = live_conf;
    }

    p->track_align_servo_candidate_ms = now_ms;

    if(p->track_align_servo_count < VJ_TRACK_ALIGN_SETTLED_SERVO_STABLE_COUNT)
        return 0;

    if(p->track_align_last_servo_offer_ms > 0 &&
       (now_ms - p->track_align_last_servo_offer_ms) >= 0 &&
       (now_ms - p->track_align_last_servo_offer_ms) < VJ_TRACK_ALIGN_SETTLED_SERVO_INTERVAL_MS)
        return 0;

    if(p->track_align_servo_min_conf < VJ_TRACK_ALIGN_SETTLED_SERVO_MIN_CONF)
        return 0;

    if(!vj_audio_sync_track_align_offer_servo_nudge(&info->settings->audio_sync,
                                                     sign,
                                                     live_conf))
        return 0;

    p->track_align_last_servo_offer_ms = now_ms;
    p->track_align_servo_count = 0;
    p->track_align_servo_candidate_ms = 0;
    p->track_align_servo_sign = 0;
    p->track_align_servo_min_conf = 0;

    return 1;
}

static int vj_perform_track_align_try_live_snap(veejay_t *info,
                                                performer_t *p,
                                                editlist *el,
                                                const vj_audio_sync_snapshot_t *snap,
                                                long now_ms,
                                                double fps,
                                                const char *reason)
{
    int live_ms;
    int live_conf;
    int live_delta;
    int stable_tol_frames;
    int same_candidate = 0;
    int abs_live_ms;
    int required_conf;
    int required_stable;
    int after_snap;
    int fresh_reacquire;
    long since_reacquire = -1;
    int min_offset_ms = VJ_TRACK_ALIGN_LIVE_SNAP_MIN_OFFSET_MS;

    if(!p || !el || !snap)
        return 0;

    if(!snap->track_align_locked)
        return 0;

    live_ms = snap->track_align_offset_ms;
    live_conf = snap->track_align_confidence_pct;
    abs_live_ms = abs(live_ms);

    after_snap = (p->track_align_last_wide_snap_ms != 0);
    if(p->track_align_last_reacquire_ms > 0)
        since_reacquire = now_ms - p->track_align_last_reacquire_ms;
    fresh_reacquire = (!after_snap && since_reacquire >= 0 &&
                       since_reacquire <= VJ_TRACK_ALIGN_REACQUIRE_TRIM_WINDOW_MS);

    if(fresh_reacquire &&
       abs_live_ms <= VJ_TRACK_ALIGN_REACQUIRE_SETTLED_MAX_OFFSET_MS &&
       live_conf >= VJ_TRACK_ALIGN_REACQUIRE_SETTLED_MIN_CONF)
    {
        vj_perform_track_align_mark_acquired(p, now_ms, 0, "reacquire-already-aligned");
        return 1;
    }

    if(fresh_reacquire &&
       abs_live_ms <= VJ_TRACK_ALIGN_REACQUIRE_TRIM_MAX_OFFSET_MS &&
       live_conf >= VJ_TRACK_ALIGN_REACQUIRE_TRIM_MIN_CONF)
    {
        min_offset_ms = VJ_TRACK_ALIGN_REACQUIRE_TRIM_MIN_OFFSET_MS;
    }


    if(after_snap &&
       vj_perform_track_align_try_settled_servo(info, p, live_ms, live_conf, now_ms, fps, reason))
        return 1;

    if(p->track_align_last_wide_snap_ms != 0) {
        long since_snap = now_ms - p->track_align_last_wide_snap_ms;
        if(since_snap >= 0 &&
           since_snap < VJ_TRACK_ALIGN_WIDE_POST_SNAP_COOLDOWN_MS)
            return 0;
    }

    if(abs_live_ms < min_offset_ms)
        return 0;

    if(fresh_reacquire && abs_live_ms <= VJ_TRACK_ALIGN_REACQUIRE_TRIM_MAX_OFFSET_MS) {
        required_conf = VJ_TRACK_ALIGN_REACQUIRE_TRIM_MIN_CONF;
        required_stable = VJ_TRACK_ALIGN_REACQUIRE_TRIM_STABLE_COUNT;
    } else {
        required_conf = vj_perform_track_align_live_required_conf(
            abs_live_ms,
            p->track_align_candidate_count,
            after_snap
        );
        required_stable = vj_perform_track_align_live_required_stable(
            abs_live_ms,
            p->track_align_candidate_count,
            after_snap
        );
    }

    if(live_conf < required_conf)
        return 0;

    live_delta = (int)(((double)live_ms * fps / 1000.0) +
                       (live_ms >= 0 ? 0.5 : -0.5));
    if(live_delta == 0)
        return 0;

    if(p->track_align_last_wide_snap_ms != 0 &&
       live_delta < 0 &&
       abs_live_ms < VJ_TRACK_ALIGN_SETTLED_BACKWARD_SNAP_BLOCK_MS)
    {
        return 0;
    }

    stable_tol_frames = (int)(fps *
                              ((double)VJ_TRACK_ALIGN_LIVE_SNAP_TOLERANCE_MS / 1000.0) +
                              0.5);
    if(stable_tol_frames < 4)
        stable_tol_frames = 4;

    if(p->track_align_candidate_kind == VJ_TRACK_ALIGN_CANDIDATE_LIVE &&
       p->track_align_candidate_ms != 0 &&
       (now_ms - p->track_align_candidate_ms) >= 0 &&
       (now_ms - p->track_align_candidate_ms) <= VJ_TRACK_ALIGN_WIDE_CANDIDATE_TTL_MS &&
       vj_perform_track_align_candidate_same(p->track_align_candidate_delta,
                                             live_delta,
                                             stable_tol_frames))
    {
        same_candidate = 1;
        p->track_align_candidate_count++;
        if(p->track_align_candidate_count > required_stable)
            p->track_align_candidate_count = required_stable;
        if(p->track_align_candidate_conf <= 0 || live_conf < p->track_align_candidate_conf)
            p->track_align_candidate_conf = live_conf;
        p->track_align_candidate_sum_conf += live_conf;
    } else {
        p->track_align_candidate_count = 1;
        p->track_align_candidate_conf = live_conf;
        p->track_align_candidate_sum_conf = live_conf;
    }

    p->track_align_candidate_ms = now_ms;
    p->track_align_candidate_delta = live_delta;
    p->track_align_candidate_last_conf = live_conf;
    p->track_align_candidate_last_margin = 0;
    p->track_align_candidate_margin = 0;
    p->track_align_candidate_sum_margin = 0;
    p->track_align_candidate_kind = VJ_TRACK_ALIGN_CANDIDATE_LIVE;
    live_conf = p->track_align_candidate_conf;

    if(fresh_reacquire && abs_live_ms <= VJ_TRACK_ALIGN_REACQUIRE_TRIM_MAX_OFFSET_MS) {
        required_conf = VJ_TRACK_ALIGN_REACQUIRE_TRIM_MIN_CONF;
        required_stable = VJ_TRACK_ALIGN_REACQUIRE_TRIM_STABLE_COUNT;
    } else {
        required_conf = vj_perform_track_align_live_required_conf(
            abs_live_ms,
            p->track_align_candidate_count,
            after_snap
        );
        required_stable = vj_perform_track_align_live_required_stable(
            abs_live_ms,
            p->track_align_candidate_count,
            after_snap
        );
    }

    if(!same_candidate ||
       p->track_align_candidate_count < required_stable)
    {
        return 0;
    }

    {
        int avg_conf = (p->track_align_candidate_count > 0) ?
                       (p->track_align_candidate_sum_conf / p->track_align_candidate_count) : live_conf;
        if(p->track_align_candidate_conf < required_conf ||
           p->track_align_candidate_last_conf < required_conf ||
           avg_conf < required_conf)
        {
            vj_perform_track_align_clear_candidate(p);
            return 0;
        }
        live_conf = avg_conf;
    }

    vj_audio_sync_track_align_offer_snap(&info->settings->audio_sync,
                                         live_delta,
                                         live_conf);
    vj_perform_track_align_mark_acquired(p, now_ms, live_delta, reason ? reason : "live");

    veejay_msg(VEEJAY_MSG_INFO,
               "[TRACK-ALIGN] stable live-offset candidate %+d frames from %+dms conf=%d%% stable=%d/%d",
               live_delta,
               live_ms,
               live_conf,
               required_stable,
               required_stable);
    return 1;
}

static void vj_perform_track_align_wide_search(veejay_t *info,
                                                performer_t *p,
                                                editlist *el,
                                                long long target_frame,
                                                int frame_bytes)
{
    video_playback_setup *settings;
    vj_audio_sync_snapshot_t snap;
    long now_ms;
    int cur_mode;
    int cur_id;
    double fps;
    int radius_frames;
    int step_frames;
    int probe_video_frames;
    int samples_per_video;
    int max_audio_frames;
    long long min_frame = 0;
    long long max_frame = 0;
    int best_delta = 0;
    int best_conf = -1;
    int best_rank_conf = -1;
    int second_conf = -1;
    int coarse_best_delta = 0;
    int coarse_attempts = 0;
    int coarse_rendered = 0;
    int coarse_probe_ok = 0;
    int coarse_no_audio = 0;
    int coarse_best_reject_conf = 0;
    long long coarse_got_sum = 0;
    double coarse_rms_sum = 0.0;
    double coarse_peak_max = 0.0;
    int coarse_nonzero_sum = 0;
    int fine_attempts = 0;
    int fine_rendered = 0;
    int fine_probe_ok = 0;
    int fine_no_audio = 0;
    int fine_best_reject_conf = 0;
    long long fine_got_sum = 0;
    double fine_rms_sum = 0.0;
    double fine_peak_max = 0.0;
    int fine_nonzero_sum = 0;
    int used_short_probe = 0;
    int short_support = 0;
    int hint_delta = 0;
    int hint_have = 0;
    int acquire_mode = 0;
    int mode_changed = 0;
    int acquisition_bucket_ready = 0;
    int acquisition_bucket_score = 0;
    int acquisition_bucket_runner_score = 0;
    int acquisition_bucket_obs = 0;
    int acquisition_live_far_conflict = 0;
    long search_interval = VJ_TRACK_ALIGN_WIDE_SEARCH_INTERVAL_MS;

    if(!p || !el || !el->has_audio ||
       target_frame < 0 || frame_bytes <= 0 || !p->audio_render_buffer)
        return;

    settings = info->settings;

    if(!vj_audio_sync_is_enabled(&settings->audio_sync))
        return;
    if(atomic_load_int(&settings->audio_sync.mode) != VJ_AUDIO_SYNC_MODE_TRACK_ALIGN)
        return;
    if(vj_audio_sync_get_target_mode(&settings->audio_sync) != VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP)
        return;

    vj_perform_track_align_observe_sync_epoch(info, p, "wide-search");


    if(!vj_perform_track_align_normal_transport(info, el))
        return;
    if(!vj_audio_sync_get_snapshot(&settings->audio_sync, &snap))
        return;

    vj_perform_track_align_observe_reacquire_seq(info, p, "wide-search");


    cur_mode = info->uc ? info->uc->playback_mode : -1;
    cur_id   = info->uc ? info->uc->sample_id : -1;

    {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        now_ms = ((long)ts.tv_sec * 1000L) + ((long)ts.tv_nsec / 1000000L);
    }
    if(p->track_align_last_wide_search_mode != cur_mode ||
       p->track_align_last_wide_search_id   != cur_id)
    {
        p->track_align_last_wide_search_mode = cur_mode;
        p->track_align_last_wide_search_id = cur_id;
        p->track_align_last_wide_search_ms = 0;
        p->track_align_last_wide_snap_ms = 0;
        p->track_align_last_wide_snap_delta = 0;
        vj_perform_track_align_clear_candidate(p);
        vj_perform_track_align_clear_wide_buckets(p);
        mode_changed = 1;
    }


    if(!mode_changed) {
        long sync_snap_ms = 0;
        int sync_snap_delta = 0;
        if(vj_audio_sync_track_align_last_snap(&settings->audio_sync,
                                               &sync_snap_ms,
                                               &sync_snap_delta) &&
           sync_snap_ms > 0 &&
           (p->track_align_last_reacquire_ms <= 0 ||
            sync_snap_ms >= p->track_align_last_reacquire_ms) &&
           (p->track_align_last_wide_snap_ms == 0 ||
            p->track_align_last_wide_snap_ms != sync_snap_ms ||
            p->track_align_last_wide_snap_delta != sync_snap_delta))
        {
            p->track_align_last_wide_snap_ms = sync_snap_ms;
            p->track_align_last_wide_snap_delta = sync_snap_delta;
            vj_perform_track_align_clear_candidate(p);
            vj_perform_track_align_clear_wide_buckets(p);
        }
    }

    acquire_mode = (p->track_align_last_wide_snap_ms == 0);
    search_interval = acquire_mode ? VJ_TRACK_ALIGN_WIDE_ACQUIRE_SEARCH_INTERVAL_MS
                                   : VJ_TRACK_ALIGN_WIDE_SEARCH_INTERVAL_MS;

    vj_perform_track_align_expire_candidate(p, now_ms, "wide-search");

    if(p->track_align_last_wide_search_ms != 0 &&
       (now_ms - p->track_align_last_wide_search_ms) < search_interval)
        return;

    fps = vj_perform_track_align_source_fps(el);

    radius_frames = (int)((fps * (double)VJ_TRACK_ALIGN_WIDE_SEARCH_RADIUS_MS / 1000.0) + 0.5);
    step_frames = (int)((fps * (double)(acquire_mode ? VJ_TRACK_ALIGN_WIDE_ACQUIRE_STEP_MS : VJ_TRACK_ALIGN_WIDE_SEARCH_STEP_MS) / 1000.0) + 0.5);
    probe_video_frames = (int)((fps * (double)(acquire_mode ? VJ_TRACK_ALIGN_WIDE_ACQUIRE_PROBE_MS : VJ_TRACK_ALIGN_WIDE_PROBE_MS) / 1000.0) + 0.5);

    if(radius_frames < 4)
        radius_frames = 4;
    if(step_frames < 2)
        step_frames = 2;
    if(probe_video_frames < 6)
        probe_video_frames = 6;

    if(acquire_mode && snap.track_align_locked) {
        if(vj_perform_track_align_try_live_snap(info, p, el, &snap, now_ms, fps, "fresh-reacquire-trim"))
            return;
    }

    {
        int probe_ms = (int)(((double)probe_video_frames * 1000.0 / fps) + 0.5);
        int need_source_features = (probe_ms / VJ_TRACK_ALIGN_WIDE_SOURCE_READY_HOP_MS) +
                                   VJ_TRACK_ALIGN_WIDE_SOURCE_READY_LATENCY_STEPS;
        if(need_source_features < 64)
            need_source_features = 64;

        if(!vj_audio_sync_track_align_source_ready(&settings->audio_sync,
                                                   need_source_features))
        {
            long retry_age = search_interval - VJ_TRACK_ALIGN_WIDE_SOURCE_RETRY_MS;
            if(retry_age < 0)
                retry_age = 0;
            p->track_align_last_wide_search_ms = now_ms - retry_age;
            if(p->track_align_last_wide_search_ms == 0)
                (void)vj_perform_track_align_try_live_snap(info, p, el, &snap, now_ms, fps, "source-not-ready");
            return;
        }
    }

    p->track_align_last_wide_search_ms = now_ms;

    samples_per_video = 1;
    if(el->audio_rate > 0 && fps > 0.0)
        samples_per_video = (int)ceil((double)el->audio_rate / fps);
    if(samples_per_video < 1)
        samples_per_video = 1;

    max_audio_frames = (int)(p->audio_render_buffer_capacity / (size_t)frame_bytes);
    if(max_audio_frames < samples_per_video * 4)
        return;

    if(probe_video_frames * samples_per_video > max_audio_frames)
        probe_video_frames = max_audio_frames / samples_per_video;
    if(probe_video_frames < 4)
        return;

    min_frame = atomic_load_long_long(&settings->min_frame_num);
    max_frame = atomic_load_long_long(&settings->max_frame_num);
    if(max_frame <= min_frame) {
        min_frame = 0;
        if(el->video_frames > 0)
            max_frame = (long long)el->video_frames - 1;
        else
            max_frame = target_frame + radius_frames;
    }

    {
        long long searchable = max_frame - min_frame + 1;
        int max_radius = radius_frames;


        if(searchable > 0 && searchable < (long long)((radius_frames * 2) + probe_video_frames)) {
            max_radius = (int)(searchable / 2);
            if(max_radius < step_frames * 2)
                max_radius = step_frames * 2;
            if(max_radius < radius_frames) {
                radius_frames = max_radius;
            }
        }
    }

    if(snap.track_align_confidence_pct >= VJ_TRACK_ALIGN_WIDE_HINT_MIN_CONF &&
       abs(snap.track_align_offset_ms) >= VJ_TRACK_ALIGN_WIDE_HINT_MIN_OFFSET_MS)
    {
        hint_delta = (int)(((double)snap.track_align_offset_ms * fps / 1000.0) +
                           (snap.track_align_offset_ms >= 0 ? 0.5 : -0.5));
        if(hint_delta != 0)
            hint_have = 1;
    }

    if(hint_have) {
        int hint_radius = (int)((fps * (double)VJ_TRACK_ALIGN_WIDE_HINT_RADIUS_MS / 1000.0) + 0.5);
        int hint_step = (int)((fps * (double)VJ_TRACK_ALIGN_WIDE_HINT_STEP_MS / 1000.0) + 0.5);
        int hint_start;
        int hint_end;
        int hint_attempts = 0;
        int hint_ok = 0;
        if(hint_radius < step_frames)
            hint_radius = step_frames;
        if(hint_step < 1)
            hint_step = 1;

        hint_start = hint_delta - hint_radius;
        hint_end = hint_delta + hint_radius;
        if(hint_start < -radius_frames)
            hint_start = -radius_frames;
        if(hint_end > radius_frames)
            hint_end = radius_frames;

        for(int delta = hint_start; delta <= hint_end; delta += hint_step) {
            long long candidate = target_frame + (long long)delta;
            int got;
            int conf = 0;
            double probe_rms = 0.0;
            double probe_peak = 0.0;
            int probe_nonzero = 0;

            hint_attempts++;
            coarse_attempts++;

            if(candidate < min_frame + probe_video_frames)
                candidate = min_frame + probe_video_frames;
            if(candidate > max_frame)
                candidate = max_frame;

            got = vj_perform_collect_clip_audio_window(info,
                                                       p,
                                                       el,
                                                       candidate,
                                                       probe_video_frames,
                                                       frame_bytes,
                                                       p->audio_render_buffer,
                                                       max_audio_frames);
            if(got <= 0) {
                coarse_no_audio++;
                continue;
            }

            vj_perform_track_align_pcm_stats(p->audio_render_buffer,
                                             got,
                                             frame_bytes,
                                             el->audio_chans,
                                             &probe_rms,
                                             &probe_peak,
                                             &probe_nonzero);
            coarse_rendered++;
            coarse_got_sum += got;
            coarse_rms_sum += probe_rms;
            coarse_nonzero_sum += probe_nonzero;
            if(probe_peak > coarse_peak_max)
                coarse_peak_max = probe_peak;

            if(!vj_audio_sync_track_align_probe_target_audio(&settings->audio_sync,
                                                             p->audio_render_buffer,
                                                             got,
                                                             frame_bytes,
                                                             el->audio_chans,
                                                             ((el->audio_chans > 0) ? ((frame_bytes / el->audio_chans) * 8) : 16),
                                                             el->audio_rate,
                                                             &conf))
            {
                if(conf > coarse_best_reject_conf) {
                    coarse_best_reject_conf = conf;
                }
                continue;
            }

            coarse_probe_ok++;
            hint_ok++;

            {
                int delta_frames = (int)(candidate - target_frame);
                int rank_conf = vj_perform_track_align_hint_rank_conf(conf,
                                                                       delta_frames,
                                                                       hint_delta,
                                                                       hint_have,
                                                                       fps);
                if(rank_conf > best_rank_conf) {
                    second_conf = best_conf;
                    best_conf = conf;
                    best_rank_conf = rank_conf;
                    best_delta = delta_frames;
                    coarse_best_delta = best_delta;
                } else if(conf > second_conf) {
                    second_conf = conf;
                }
            }
        }

    }


    for(int delta = -radius_frames; delta <= radius_frames; delta += step_frames) {
        long long candidate = target_frame + (long long)delta;
        int got;
        int conf = 0;
        double probe_rms = 0.0;
        double probe_peak = 0.0;
        int probe_nonzero = 0;

        coarse_attempts++;

        if(candidate < min_frame + probe_video_frames)
            candidate = min_frame + probe_video_frames;
        if(candidate > max_frame)
            candidate = max_frame;

        got = vj_perform_collect_clip_audio_window(info,
                                                   p,
                                                   el,
                                                   candidate,
                                                   probe_video_frames,
                                                   frame_bytes,
                                                   p->audio_render_buffer,
                                                   max_audio_frames);
        if(got <= 0) {
            coarse_no_audio++;
            continue;
        }

        vj_perform_track_align_pcm_stats(p->audio_render_buffer,
                                         got,
                                         frame_bytes,
                                         el->audio_chans,
                                         &probe_rms,
                                         &probe_peak,
                                         &probe_nonzero);
        coarse_rendered++;
        coarse_got_sum += got;
        coarse_rms_sum += probe_rms;
        coarse_nonzero_sum += probe_nonzero;
        if(probe_peak > coarse_peak_max)
            coarse_peak_max = probe_peak;

        if(!vj_audio_sync_track_align_probe_target_audio(&settings->audio_sync,
                                                         p->audio_render_buffer,
                                                         got,
                                                         frame_bytes,
                                                         el->audio_chans,
                                                         ((el->audio_chans > 0) ? ((frame_bytes / el->audio_chans) * 8) : 16),
                                                         el->audio_rate,
                                                         &conf))
        {
            if(conf > coarse_best_reject_conf) {
                coarse_best_reject_conf = conf;
            }
            continue;
        }

        coarse_probe_ok++;

        {
            int delta_frames = (int)(candidate - target_frame);
            int rank_conf = vj_perform_track_align_hint_rank_conf(conf,
                                                                   delta_frames,
                                                                   hint_delta,
                                                                   hint_have,
                                                                   fps);
            if(rank_conf > best_rank_conf) {
                second_conf = best_conf;
                best_conf = conf;
                best_rank_conf = rank_conf;
                best_delta = delta_frames;
                coarse_best_delta = best_delta;
            } else if(conf > second_conf) {
                second_conf = conf;
            }
        }
    }

    if(best_conf < 0) {
        (void)vj_perform_track_align_try_live_snap(info, p, el, &snap, now_ms, fps, "no-coarse");
        return;
    }

    if(best_conf >= VJ_TRACK_ALIGN_WIDE_QUIET_SUMMARY_CONF ||
       (best_conf - second_conf) >= VJ_TRACK_ALIGN_WIDE_QUIET_SUMMARY_MARGIN ||
       hint_have)


    {
        int fine_radius = step_frames;
        int fine_start = coarse_best_delta - fine_radius;
        int fine_end   = coarse_best_delta + fine_radius;

        for(int delta = fine_start; delta <= fine_end; delta++) {
            long long candidate = target_frame + (long long)delta;
            int got;
            int conf = 0;
            double probe_rms = 0.0;
            double probe_peak = 0.0;
            int probe_nonzero = 0;

            fine_attempts++;

            if(candidate < min_frame + probe_video_frames)
                candidate = min_frame + probe_video_frames;
            if(candidate > max_frame)
                candidate = max_frame;

            got = vj_perform_collect_clip_audio_window(info,
                                                       p,
                                                       el,
                                                       candidate,
                                                       probe_video_frames,
                                                       frame_bytes,
                                                       p->audio_render_buffer,
                                                       max_audio_frames);
            if(got <= 0) {
                fine_no_audio++;
                continue;
            }

            vj_perform_track_align_pcm_stats(p->audio_render_buffer,
                                             got,
                                             frame_bytes,
                                             el->audio_chans,
                                             &probe_rms,
                                             &probe_peak,
                                             &probe_nonzero);
            fine_rendered++;
            fine_got_sum += got;
            fine_rms_sum += probe_rms;
            fine_nonzero_sum += probe_nonzero;
            if(probe_peak > fine_peak_max)
                fine_peak_max = probe_peak;

            if(!vj_audio_sync_track_align_probe_target_audio(&settings->audio_sync,
                                                             p->audio_render_buffer,
                                                             got,
                                                             frame_bytes,
                                                             el->audio_chans,
                                                             ((el->audio_chans > 0) ? ((frame_bytes / el->audio_chans) * 8) : 16),
                                                             el->audio_rate,
                                                             &conf))
            {
                if(conf > fine_best_reject_conf) {
                    fine_best_reject_conf = conf;
                }
                continue;
            }

            fine_probe_ok++;

            {
                int delta_frames = (int)(candidate - target_frame);
                int rank_conf = vj_perform_track_align_hint_rank_conf(conf,
                                                                       delta_frames,
                                                                       hint_delta,
                                                                       hint_have,
                                                                       fps);
                if(rank_conf > best_rank_conf) {
                    second_conf = best_conf;
                    best_conf = conf;
                    best_rank_conf = rank_conf;
                    best_delta = delta_frames;
                } else if(conf > second_conf && delta != best_delta) {
                    second_conf = conf;
                }
            }
        }
    }

    if(second_conf < 0)
        second_conf = 0;

    if(best_conf >= VJ_TRACK_ALIGN_WIDE_QUIET_SUMMARY_CONF ||
       (best_conf - second_conf) >= VJ_TRACK_ALIGN_WIDE_QUIET_SUMMARY_MARGIN ||
       hint_have)

    {
        int long_best_delta = best_delta;
        int long_margin = best_conf - second_conf;

        if(best_conf >= 0 &&
           (best_conf < VJ_TRACK_ALIGN_WIDE_MIN_CONF ||
            long_margin < VJ_TRACK_ALIGN_WIDE_MIN_MARGIN))
        {
            int short_probe_video_frames = (int)((fps * (double)VJ_TRACK_ALIGN_WIDE_SHORT_PROBE_MS / 1000.0) + 0.5);
            int short_step = step_frames / 3;
            int short_radius = step_frames * 2;
            int short_attempts = 0;
            int short_rendered = 0;
            int short_probe_ok = 0;
            int short_no_audio = 0;
            int short_best_delta = 0;
            int short_best_conf = -1;
            int short_second_conf = -1;
            long long short_got_sum = 0;
            double short_rms_sum = 0.0;
            double short_peak_max = 0.0;
            int short_nonzero_sum = 0;
            int agree_frames = (int)(fps * ((double)VJ_TRACK_ALIGN_WIDE_SHORT_AGREE_MS / 1000.0) + 0.5);

            if(short_probe_video_frames < 12)
                short_probe_video_frames = 12;
            if(short_probe_video_frames > probe_video_frames)
                short_probe_video_frames = probe_video_frames;
            if(short_step < 1)
                short_step = 1;
            if(short_radius < step_frames)
                short_radius = step_frames;
            if(agree_frames < 4)
                agree_frames = 4;

            if(short_probe_video_frames * samples_per_video <= max_audio_frames) {
                int ranges[2][2];
                int range_count = 0;

                ranges[range_count][0] = long_best_delta - short_radius;
                ranges[range_count][1] = long_best_delta + short_radius;
                range_count++;

                if(hint_have) {
                    int hint_short_radius = (int)((fps * (double)VJ_TRACK_ALIGN_WIDE_HINT_RADIUS_MS / 1000.0) + 0.5);
                    if(hint_short_radius < short_radius)
                        hint_short_radius = short_radius;
                    ranges[range_count][0] = hint_delta - hint_short_radius;
                    ranges[range_count][1] = hint_delta + hint_short_radius;
                    range_count++;
                }

                for(int r = 0; r < range_count; r++) {
                    int start = ranges[r][0];
                    int end = ranges[r][1];
                    if(start < -radius_frames)
                        start = -radius_frames;
                    if(end > radius_frames)
                        end = radius_frames;

                    for(int delta = start; delta <= end; delta += short_step) {
                        long long candidate = target_frame + (long long)delta;
                        int got;
                        int conf = 0;
                        double probe_rms = 0.0;
                        double probe_peak = 0.0;
                        int probe_nonzero = 0;

                        short_attempts++;

                        if(candidate < min_frame + short_probe_video_frames)
                            candidate = min_frame + short_probe_video_frames;
                        if(candidate > max_frame)
                            candidate = max_frame;

                        got = vj_perform_collect_clip_audio_window(info,
                                                                   p,
                                                                   el,
                                                                   candidate,
                                                                   short_probe_video_frames,
                                                                   frame_bytes,
                                                                   p->audio_render_buffer,
                                                                   max_audio_frames);
                        if(got <= 0) {
                            short_no_audio++;
                            continue;
                        }

                        vj_perform_track_align_pcm_stats(p->audio_render_buffer,
                                                         got,
                                                         frame_bytes,
                                                         el->audio_chans,
                                                         &probe_rms,
                                                         &probe_peak,
                                                         &probe_nonzero);
                        short_rendered++;
                        short_got_sum += got;
                        short_rms_sum += probe_rms;
                        short_nonzero_sum += probe_nonzero;
                        if(probe_peak > short_peak_max)
                            short_peak_max = probe_peak;

                        if(!vj_audio_sync_track_align_probe_target_audio(&settings->audio_sync,
                                                                         p->audio_render_buffer,
                                                                         got,
                                                                         frame_bytes,
                                                                         el->audio_chans,
                                                                         ((el->audio_chans > 0) ? ((frame_bytes / el->audio_chans) * 8) : 16),
                                                                         el->audio_rate,
                                                                         &conf))
                        {
                            continue;
                        }

                        short_probe_ok++;

                        if(conf > short_best_conf) {
                            short_second_conf = short_best_conf;
                            short_best_conf = conf;
                            short_best_delta = (int)(candidate - target_frame);
                        } else if(conf > short_second_conf && delta != short_best_delta) {
                            short_second_conf = conf;
                        }
                    }
                }

                if(short_second_conf < 0)
                    short_second_conf = 0;

                if(short_best_conf >= 0) {
                    int short_margin = short_best_conf - short_second_conf;
                    int agrees_long = vj_perform_track_align_candidate_same(long_best_delta,
                                                                            short_best_delta,
                                                                            agree_frames);
                    int agrees_live = 0;
                    if(hint_have)
                        agrees_live = vj_perform_track_align_candidate_same(hint_delta,
                                                                            short_best_delta,
                                                                            agree_frames);

                    if(short_best_conf >= VJ_TRACK_ALIGN_WIDE_SHORT_MIN_CONF &&
                       short_margin >= VJ_TRACK_ALIGN_WIDE_SHORT_MIN_MARGIN &&
                       (agrees_long || agrees_live))
                    {
                        int short_rank_conf = vj_perform_track_align_hint_rank_conf(short_best_conf,
                                                                                    short_best_delta,
                                                                                    hint_delta,
                                                                                    hint_have,
                                                                                    fps);
                        if(short_rank_conf > best_rank_conf) {
                            best_delta = short_best_delta;
                            best_conf = short_best_conf;
                            best_rank_conf = short_rank_conf;
                            second_conf = short_second_conf;
                            used_short_probe = 1;
                            short_support = agrees_long ? 1 : 2;
                        }
                    }

                }
            }
        }
    }

    {
        int margin = best_conf - second_conf;
        int min_delta = (int)(fps * 0.25 + 0.5);
        int stable_tol = (int)(fps *
                               ((double)VJ_TRACK_ALIGN_WIDE_STABLE_TOLERANCE_MS / 1000.0) +
                               0.5);
        int same_candidate = 0;
        int best_sign = (best_delta > 0) ? 1 : ((best_delta < 0) ? -1 : 0);
        int last_sign = (p->track_align_last_wide_snap_delta > 0) ? 1 :
                        ((p->track_align_last_wide_snap_delta < 0) ? -1 : 0);
        int allow_small_reverse_trim = 0;

        if(min_delta < 2)
            min_delta = 2;
        if(stable_tol < 4)
            stable_tol = 4;

        {
            int required_conf_now;
            int required_margin_now;

            if(acquire_mode) {
                required_conf_now = VJ_TRACK_ALIGN_WIDE_ACQUIRE_MIN_CONF;
                required_margin_now = VJ_TRACK_ALIGN_WIDE_ACQUIRE_MIN_MARGIN;
            } else {
                required_conf_now = used_short_probe ? VJ_TRACK_ALIGN_WIDE_SHORT_MIN_CONF
                                                     : VJ_TRACK_ALIGN_WIDE_MIN_CONF;
                required_margin_now = used_short_probe ? VJ_TRACK_ALIGN_WIDE_SHORT_MIN_MARGIN
                                                       : VJ_TRACK_ALIGN_WIDE_MIN_MARGIN;
            }

            if(best_conf < required_conf_now ||
               margin < required_margin_now ||
               (best_delta > -min_delta && best_delta < min_delta))
            {


            if(best_delta <= -min_delta || best_delta >= min_delta) {
                vj_perform_track_align_candidate_conflict(p,
                                                          VJ_TRACK_ALIGN_CANDIDATE_WIDE,
                                                          best_delta,
                                                          best_conf,
                                                          margin,
                                                          stable_tol,
                                                          "wide-rejected");
            }


            (void)vj_perform_track_align_try_live_snap(info, p, el, &snap, now_ms, fps, "wide-rejected");
            return;
            }
        }

        if(acquire_mode) {
            int bucket_delta = best_delta;
            int bucket_conf = best_conf;
            int bucket_margin = margin;
            int bucket_obs = 0;
            int bucket_score = 0;
            int runner_score = 0;
            int small_alias_blocked = 0;
            int strong_one_shot = 0;
            int live_delta_for_bucket = 0;
            int live_have_for_bucket = 0;

            if(snap.track_align_confidence_pct >= VJ_TRACK_ALIGN_WIDE_HINT_MIN_CONF &&
               abs(snap.track_align_offset_ms) >= VJ_TRACK_ALIGN_WIDE_HINT_MIN_OFFSET_MS)
            {
                live_delta_for_bucket = (int)(((double)snap.track_align_offset_ms * fps / 1000.0) +
                                              (snap.track_align_offset_ms >= 0 ? 0.5 : -0.5));
                if(live_delta_for_bucket != 0)
                    live_have_for_bucket = 1;
            }

            acquisition_bucket_ready = vj_perform_track_align_update_wide_bucket(
                p,
                now_ms,
                best_delta,
                best_conf,
                margin,
                fps,
                live_delta_for_bucket,
                snap.track_align_confidence_pct,
                live_have_for_bucket,
                &bucket_delta,
                &bucket_conf,
                &bucket_margin,
                &bucket_obs,
                &bucket_score,
                &runner_score,
                &small_alias_blocked,
                &strong_one_shot);

            acquisition_bucket_score = bucket_score;
            acquisition_bucket_runner_score = runner_score;
            acquisition_bucket_obs = bucket_obs;
            acquisition_live_far_conflict = 0;


            if(snap.track_align_confidence_pct >= VJ_TRACK_ALIGN_WEAK_HINT_BLOCK_STRONG1_CONF &&
               abs(snap.track_align_offset_ms) >= VJ_TRACK_ALIGN_WEAK_HINT_BLOCK_STRONG1_OFFSET_MS)
            {
                int weak_live_delta = (int)(((double)snap.track_align_offset_ms * fps / 1000.0) +
                                            (snap.track_align_offset_ms >= 0 ? 0.5 : -0.5));
                int max_disagree = (int)(fps * ((double)VJ_TRACK_ALIGN_WEAK_HINT_BLOCK_STRONG1_DIFF_MS / 1000.0) + 0.5);
                int same_sign = 0;
                if(max_disagree < 8)
                    max_disagree = 8;
                same_sign = (weak_live_delta != 0 &&
                             ((weak_live_delta < 0 && bucket_delta < 0) ||
                              (weak_live_delta > 0 && bucket_delta > 0)));
                if(same_sign && abs(bucket_delta - weak_live_delta) > max_disagree)
                {
                    acquisition_live_far_conflict = 1;
                    if(strong_one_shot) {
                        strong_one_shot = 0;
                    }
                }
            }

            if(!acquisition_bucket_ready ||
               acquisition_live_far_conflict ||
               (!strong_one_shot && bucket_obs < VJ_TRACK_ALIGN_WIDE_ACQUIRE_STABLE_COUNT) ||
               (bucket_score - runner_score) < VJ_TRACK_ALIGN_WIDE_BUCKET_DOMINANCE_SCORE)
            {
                if(acquisition_live_far_conflict)
                    (void)vj_perform_track_align_try_live_snap(info, p, el, &snap, now_ms, fps, "wide-bucket-hold");
                return;
            }

            best_delta = bucket_delta;
            best_conf = bucket_conf;
            margin = bucket_margin;
            second_conf = (best_conf > margin) ? (best_conf - margin) : 0;

            {
                int seed_count = (bucket_obs > 0) ? bucket_obs : 1;


                if(strong_one_shot && seed_count < VJ_TRACK_ALIGN_WIDE_ACQUIRE_STABLE_COUNT)
                    seed_count = VJ_TRACK_ALIGN_WIDE_ACQUIRE_STABLE_COUNT;

                p->track_align_candidate_ms = now_ms;
                p->track_align_candidate_delta = best_delta;
                p->track_align_candidate_conf = best_conf;
                p->track_align_candidate_margin = margin;
                p->track_align_candidate_last_conf = best_conf;
                p->track_align_candidate_last_margin = margin;
                p->track_align_candidate_sum_conf = best_conf * seed_count;
                p->track_align_candidate_sum_margin = margin * seed_count;
                p->track_align_candidate_count = seed_count;
                p->track_align_candidate_kind = VJ_TRACK_ALIGN_CANDIDATE_WIDE;
            }

        }

        if(p->track_align_last_wide_snap_ms != 0) {
            long since_snap = now_ms - p->track_align_last_wide_snap_ms;

            if(since_snap >= 0 &&
               since_snap < VJ_TRACK_ALIGN_WIDE_POST_SNAP_COOLDOWN_MS)
            {
                return;
            }

            if(since_snap >= VJ_TRACK_ALIGN_WIDE_SMALL_REVERSE_TRIM_MIN_AGE_MS &&
               best_sign != 0 && last_sign != 0 && best_sign != last_sign &&
               abs(best_delta) <= VJ_TRACK_ALIGN_WIDE_SMALL_REVERSE_TRIM_FRAMES &&
               best_conf >= VJ_TRACK_ALIGN_WIDE_SMALL_REVERSE_TRIM_MIN_CONF &&
               margin >= VJ_TRACK_ALIGN_WIDE_SMALL_REVERSE_TRIM_MIN_MARGIN &&
               snap.track_align_locked &&
               ((snap.track_align_offset_ms > 0 && best_sign > 0) ||
                (snap.track_align_offset_ms < 0 && best_sign < 0)))
            {
                allow_small_reverse_trim = 1;
            }


            if(!allow_small_reverse_trim &&
               since_snap >= 0 &&
               since_snap < VJ_TRACK_ALIGN_WIDE_REVERSAL_GUARD_MS &&
               best_sign != 0 && last_sign != 0 && best_sign != last_sign)
            {
                return;
            }
        }

        {
            int required_stable = acquire_mode ? VJ_TRACK_ALIGN_WIDE_ACQUIRE_STABLE_COUNT
                                               : VJ_TRACK_ALIGN_WIDE_STABLE_COUNT;
            int small_delta_frames = (int)(fps * ((double)VJ_TRACK_ALIGN_WIDE_SMALL_DELTA_MS / 1000.0) + 0.5);
            int small_live_agrees_now = 0;
            if(small_delta_frames < min_delta)
                small_delta_frames = min_delta;
            if(abs(best_delta) <= small_delta_frames) {
                int live_sign = 0;
                int delta_sign = (best_delta > 0) ? 1 : ((best_delta < 0) ? -1 : 0);
                if(snap.track_align_locked &&
                   abs(snap.track_align_offset_ms) >= VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_MIN_OFFSET_MS)
                    live_sign = (snap.track_align_offset_ms > 0) ? 1 : -1;
                if(delta_sign != 0 && live_sign == delta_sign &&
                   best_conf >= VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_MIN_CONF &&
                   margin >= VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_MIN_MARGIN)
                    small_live_agrees_now = 1;

                if(small_live_agrees_now) {
                    if(required_stable < VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_STABLE_COUNT)
                        required_stable = VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_STABLE_COUNT;
                } else if(required_stable < VJ_TRACK_ALIGN_WIDE_SMALL_STABLE_COUNT) {
                    required_stable = VJ_TRACK_ALIGN_WIDE_SMALL_STABLE_COUNT;
                }
            }

            if(acquisition_bucket_ready) {
                same_candidate = 1;
                if(p->track_align_candidate_count < required_stable)
                    p->track_align_candidate_count = required_stable;
            } else if(p->track_align_candidate_kind == VJ_TRACK_ALIGN_CANDIDATE_WIDE &&
               p->track_align_candidate_ms != 0 &&
               (now_ms - p->track_align_candidate_ms) >= 0 &&
               (now_ms - p->track_align_candidate_ms) <= VJ_TRACK_ALIGN_WIDE_CANDIDATE_TTL_MS &&
               vj_perform_track_align_candidate_same(p->track_align_candidate_delta,
                                                     best_delta,
                                                     stable_tol))
            {
                same_candidate = 1;
                p->track_align_candidate_count++;
                if(p->track_align_candidate_count > required_stable)
                    p->track_align_candidate_count = required_stable;
                if(p->track_align_candidate_conf <= 0 || best_conf < p->track_align_candidate_conf)
                    p->track_align_candidate_conf = best_conf;
                if(p->track_align_candidate_margin <= 0 || margin < p->track_align_candidate_margin)
                    p->track_align_candidate_margin = margin;
                p->track_align_candidate_sum_conf += best_conf;
                p->track_align_candidate_sum_margin += margin;
            } else {
                p->track_align_candidate_count = 1;
                p->track_align_candidate_conf = best_conf;
                p->track_align_candidate_margin = margin;
                p->track_align_candidate_sum_conf = best_conf;
                p->track_align_candidate_sum_margin = margin;
            }

            p->track_align_candidate_ms = now_ms;
            p->track_align_candidate_delta = best_delta;
            p->track_align_candidate_last_conf = best_conf;
            p->track_align_candidate_last_margin = margin;
            p->track_align_candidate_kind = VJ_TRACK_ALIGN_CANDIDATE_WIDE;


            if(!same_candidate ||
               p->track_align_candidate_count < required_stable)
            {
                return;
            }
        }

        {
            int avg_conf = (p->track_align_candidate_count > 0) ?
                           (p->track_align_candidate_sum_conf / p->track_align_candidate_count) : best_conf;
            int small_delta_frames = (int)(fps * ((double)VJ_TRACK_ALIGN_WIDE_SMALL_DELTA_MS / 1000.0) + 0.5);
            int small_needs_strict = 0;
            int small_live_agrees = 0;
            if(small_delta_frames < min_delta)
                small_delta_frames = min_delta;
            if(abs(best_delta) <= small_delta_frames) {
                small_needs_strict = 1;
                if(snap.track_align_locked &&
                   abs(snap.track_align_offset_ms) >= VJ_TRACK_ALIGN_WIDE_SMALL_LIVE_AGREE_MIN_OFFSET_MS) {
                    int live_sign = (snap.track_align_offset_ms > 0) ? 1 :
                                    ((snap.track_align_offset_ms < 0) ? -1 : 0);
                    int delta_sign = (best_delta > 0) ? 1 :
                                     ((best_delta < 0) ? -1 : 0);
                    if(live_sign != 0 && live_sign == delta_sign)
                        small_live_agrees = 1;
                }
            }

            {
                int base_need_conf;
                int base_need_margin;
                int base_need_avg;

                if(acquire_mode) {
                    base_need_conf = VJ_TRACK_ALIGN_WIDE_ACQUIRE_MIN_CONF;
                    base_need_margin = VJ_TRACK_ALIGN_WIDE_ACQUIRE_MIN_MARGIN;
                    base_need_avg = VJ_TRACK_ALIGN_WIDE_ACQUIRE_AVG_MIN_CONF;
                } else {
                    base_need_conf = used_short_probe ? VJ_TRACK_ALIGN_WIDE_SHORT_MIN_CONF : VJ_TRACK_ALIGN_WIDE_MIN_CONF;
                    base_need_margin = used_short_probe ? VJ_TRACK_ALIGN_WIDE_SHORT_MIN_MARGIN : VJ_TRACK_ALIGN_WIDE_MIN_MARGIN;
                    base_need_avg = used_short_probe ? VJ_TRACK_ALIGN_WIDE_SHORT_MIN_CONF : VJ_TRACK_ALIGN_WIDE_AVG_MIN_CONF;
                }

            if(p->track_align_candidate_conf < base_need_conf ||
               p->track_align_candidate_margin < base_need_margin ||
               p->track_align_candidate_last_conf < base_need_conf ||
               p->track_align_candidate_last_margin < base_need_margin ||
               avg_conf < base_need_avg ||
               (!acquire_mode && small_needs_strict && !small_live_agrees &&
                (p->track_align_candidate_conf < VJ_TRACK_ALIGN_WIDE_SMALL_STRICT_MIN_CONF ||
                 p->track_align_candidate_margin < VJ_TRACK_ALIGN_WIDE_SMALL_STRICT_MIN_MARGIN ||
                 p->track_align_candidate_last_conf < VJ_TRACK_ALIGN_WIDE_SMALL_STRICT_MIN_CONF ||
                 p->track_align_candidate_last_margin < VJ_TRACK_ALIGN_WIDE_SMALL_STRICT_MIN_MARGIN ||
                 avg_conf < VJ_TRACK_ALIGN_WIDE_SMALL_STRICT_AVG_CONF)))
            {
                vj_perform_track_align_clear_candidate(p);
                return;
            }
            }

            if(acquire_mode) {
                int peak_conf = p->track_align_candidate_last_conf;
                if(p->track_align_candidate_conf > peak_conf)
                    peak_conf = p->track_align_candidate_conf;
                if(avg_conf > peak_conf)
                    peak_conf = avg_conf;
                best_conf = peak_conf;
            } else {
                best_conf = avg_conf;
            }
            margin = p->track_align_candidate_margin;
        }

        {
            int max_snap = radius_frames;
            int wide_delta = best_delta;
            int offer_delta;
            int live_delta = 0;
            int live_ms = 0;
            int live_conf = 0;
            int live_locked = 0;
            int live_authority_ok = 0;
            int used_live_authority = 0;
            int used_live_hint_authority = 0;
            int live_conflict_suppressed = 0;
            int live_tol_frames = (int)(fps * ((double)VJ_TRACK_ALIGN_WIDE_LIVE_AUTHORITY_TOLERANCE_MS / 1000.0) + 0.5);
            vj_audio_sync_snapshot_t offer_snap;

            if(live_tol_frames < 1)
                live_tol_frames = 1;

            if(wide_delta > max_snap)
                wide_delta = max_snap;
            else if(wide_delta < -max_snap)
                wide_delta = -max_snap;

            offer_delta = wide_delta;
            offer_snap = snap;


            if(!vj_audio_sync_get_snapshot(&settings->audio_sync, &offer_snap))
                offer_snap = snap;

            live_locked = offer_snap.track_align_locked;
            live_ms = offer_snap.track_align_offset_ms;
            live_conf = offer_snap.track_align_confidence_pct;

            if(live_ms != 0) {
                live_delta = (int)(((double)live_ms * fps / 1000.0) +
                                   (live_ms >= 0 ? 0.5 : -0.5));
            }

            live_authority_ok =
                (live_locked &&
                 live_conf >= VJ_TRACK_ALIGN_WIDE_LIVE_AUTHORITY_MIN_CONF &&
                 abs(live_ms) >= VJ_TRACK_ALIGN_WIDE_LIVE_AUTHORITY_MIN_OFFSET_MS);


            if(!live_authority_ok && acquire_mode &&
               live_conf >= VJ_TRACK_ALIGN_WIDE_LIVE_HINT_AUTHORITY_MIN_CONF &&
               abs(live_ms) >= VJ_TRACK_ALIGN_WIDE_LIVE_HINT_AUTHORITY_MIN_OFFSET_MS)
            {
                live_authority_ok = 1;
                used_live_hint_authority = 1;
            }


            if(!live_authority_ok && acquire_mode && live_delta != 0 &&
               live_conf >= VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MIN_CONF &&
               abs(live_ms) >= VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MIN_OFFSET_MS &&
               best_conf >= VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MIN_WIDE_CONF &&
               margin >= VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MIN_MARGIN)
            {
                int wide_sign = (wide_delta > 0) ? 1 : ((wide_delta < 0) ? -1 : 0);
                int live_sign = (live_delta > 0) ? 1 : ((live_delta < 0) ? -1 : 0);
                int diff = abs(wide_delta - live_delta);

                if(wide_sign != 0 && live_sign == wide_sign &&
                   diff <= VJ_TRACK_ALIGN_WIDE_ROUGH_AUTHORITY_MAX_DIFF_FR)
                {
                    live_authority_ok = 1;
                    used_live_hint_authority = 1;
                }
            }

            if(live_authority_ok && live_delta != 0) {
                int wide_sign = (wide_delta > 0) ? 1 : ((wide_delta < 0) ? -1 : 0);
                int live_sign = (live_delta > 0) ? 1 : ((live_delta < 0) ? -1 : 0);

                if(wide_sign != 0 && live_sign == wide_sign) {
                    int diff = abs(wide_delta - live_delta);
                    if(diff > live_tol_frames) {
                        offer_delta = live_delta;
                        used_live_authority = 1;
                    }
                } else if(wide_sign != 0 && live_sign != 0 &&
                          live_conf >= VJ_TRACK_ALIGN_WIDE_LIVE_CONFLICT_SUPPRESS_CONF)
                {
                    live_conflict_suppressed = 1;
                }
            }

            if(live_conflict_suppressed) {
                vj_perform_track_align_clear_candidate(p);
                return;
            }

            if(offer_delta > max_snap)
                offer_delta = max_snap;
            else if(offer_delta < -max_snap)
                offer_delta = -max_snap;

            if(!acquire_mode &&
               offer_delta < 0 &&
               live_locked &&
               live_conf >= VJ_TRACK_ALIGN_WIDE_LIVE_AUTHORITY_MIN_CONF &&
               abs(live_ms) < VJ_TRACK_ALIGN_SETTLED_BACKWARD_SNAP_BLOCK_MS)
            {
                vj_perform_track_align_clear_candidate(p);
                return;
            }

            if(best_conf < VJ_TRACK_ALIGN_WIDE_OFFER_MIN_CONF) {
                return;
            }

            vj_audio_sync_track_align_offer_snap(&settings->audio_sync,
                                                 offer_delta,
                                                 best_conf);
            vj_perform_track_align_mark_acquired(p, now_ms, offer_delta, "wide-offer");

            veejay_msg(VEEJAY_MSG_INFO,
                       "[TRACK-ALIGN] stable wide search candidate wide=%+d offer=%+d authority=%s acq=%d fresh_live=%d live=%+dms/%+dfr live_conf=%d%% conf_avg=%d%% margin_min=%d%% tol=%dfr probe=%s support=%d bucket_obs=%d bucket_score=%d runner=%d",
                       wide_delta,
                       offer_delta,
                       used_live_authority ? (used_live_hint_authority ? "live-hint" : "live") : "wide",
                       acquire_mode,
                       live_locked,
                       live_ms,
                       live_delta,
                       live_conf,
                       best_conf,
                       margin,
                       live_tol_frames,
                       used_short_probe ? "short" : "long",
                       short_support,
                       acquisition_bucket_obs,
                       acquisition_bucket_score,
                       acquisition_bucket_runner_score);
        }
    }
}

static int vj_perform_queue_audio_frame_impl(veejay_t *info, void *ptr, uint8_t *a_buf, int speed, long long target_frame,int sample_id, int *audio_sample_ptr)
{
    if( info->audio == NO_AUDIO )
        return 0;
    editlist *el_fallback = info->current_edit_list;
    editlist *el = (info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE ? sample_get_editlist(sample_id) : info->edit_list);
    if(el == NULL)
        el = el_fallback;

    performer_t *p = (performer_t*) ptr;
    int *sample_cursor = audio_sample_ptr ? audio_sample_ptr : &(p->play_audio_sample_);
    const int tag_audio = info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG &&
                          vj_tag_has_audio(info->uc->sample_id);
    int audio_rate = el->audio_rate;
    int bps = el->audio_bps;
    if(tag_audio)
        vj_tag_get_audio_format(info->uc->sample_id, &audio_rate, NULL, NULL, &bps);
    const double video_fps = el->video_fps > 0.0 ? el->video_fps :
                             (((video_playback_setup*)info->settings)->output_fps > 0.0f ?
                              ((video_playback_setup*)info->settings)->output_fps : 25.0);
    int num_samples = video_fps > 0.0 ? (int)((double)audio_rate / video_fps) : 0;

    if((!el->has_audio && !tag_audio) || speed == 0 || target_frame == -1) {
        veejay_memset(a_buf, 0, num_samples * bps);
        return num_samples;
    }

    int pred_len = num_samples;

    if (info->audio == AUDIO_PLAY)
    {
        switch (info->uc->playback_mode)
        {
            case VJ_PLAYBACK_MODE_SAMPLE:
                if( el->has_audio )
                    num_samples = vj_perform_fill_audio_buffers(info,el, a_buf, p, sample_cursor, target_frame);
                break;
            case VJ_PLAYBACK_MODE_PLAIN:
                if( el->has_audio )
                    num_samples = vj_perform_fill_audio_buffers(info,el, a_buf, p, sample_cursor, target_frame);
                break;
            case VJ_PLAYBACK_MODE_TAG:
                if(tag_audio)
                    num_samples = vj_tag_get_audio_frame(info->uc->sample_id, a_buf);
                break;
        }

        if(num_samples <= 0 )
        {
            num_samples = pred_len;
            veejay_memset(a_buf, 0, num_samples * bps );
        }
        else if(info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        {
            vj_audio_apply_sample_volume(a_buf, num_samples, bps, el->audio_chans, sample_id);
        }

        return num_samples;
     }
    return 0;
}

int vj_perform_queue_audio_frame(veejay_t *info, void *ptr, uint8_t *a_buf, int speed, long long target_frame,int sample_id )
{
    performer_t *p = (performer_t*) ptr;
    if(!p)
        return 0;

    return vj_perform_queue_audio_frame_impl(info,
                                             ptr,
                                             a_buf,
                                             speed,
                                             target_frame,
                                             sample_id,
                                             &(p->play_audio_sample_));
}


void vj_produce_audio_chain(veejay_t *info, int sample_id) {
    performer_global_t *g = (performer_global_t*) info->performer;
    if (info->uc->playback_mode != VJ_PLAYBACK_MODE_SAMPLE) return;

    sample_eff_chain **chain = sample_get_effect_chain(sample_id);
    if (chain == NULL) return;

    audio_chain_buffer_t *current_buf = &g->audio_chain_buffers[g->audio_chain_index];
    int changed = 0;
    int requested_active_count = 0;

    for (int i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
        if (chain[i] && chain[i]->e_flag == 1)
            requested_active_count++;
    }

    if (requested_active_count != current_buf->count) {
        changed = 1;
    } else {
        int current_entry_idx = 0;
        for (int i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
            if (chain[i]->e_flag != 1
                || chain[i]->beat_flag != 1 ) continue;

            audio_chain_entry_t *curr = &current_buf->entries[current_entry_idx];

            if (curr->sample_id   != chain[i]->channel ||
                curr->sample_type != chain[i]->source_type ||
                curr->opacity     != chain[i]->audio_opacity)
            {
                changed = 1;
                break;
            }
            current_entry_idx++;
        }
    }

    if (!changed) return;

    int target_idx = 1 - g->audio_chain_index;
    audio_chain_buffer_t *buf = &g->audio_chain_buffers[target_idx];

    int expected = AC_STATE_IDLE;
    if (!__atomic_compare_exchange_n(&buf->state, &expected, AC_STATE_PRODUCING,
                                   false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        return;
    }

    buf->count = 0;

    for (int i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
        if (chain[i]->e_flag != 1 || chain[i]->beat_flag != 1) continue;
        if (chain[i]->source_type != VJ_PLAYBACK_MODE_SAMPLE) continue;

        audio_chain_entry_t *dst = &buf->entries[buf->count];
        int sample_i[6];

        if (sample_get_long_info(chain[i]->channel, &sample_i[0], &sample_i[1],
            &sample_i[2], &sample_i[3], &sample_i[4], &sample_i[5]) == 0)
        {
            dst->sample_type = chain[i]->source_type;
            dst->sample_id   = chain[i]->channel;
            dst->opacity     = chain[i]->audio_opacity;

            dst->start    = sample_i[0];
            dst->end      = sample_i[1];
            dst->loopmode = sample_i[2];
            dst->speed    = sample_i[3];
            dst->cur_sfd  = sample_i[4];
            dst->max_sfd  = sample_i[5];
            dst->el       = sample_get_editlist(dst->sample_id);
            dst->offset   = sample_get_resume(dst->sample_id);
            buf->count++;
        }
    }

    atomic_store_int(&buf->state, AC_STATE_READY);
}

static void vj_audio_load_to_bus(
    float *dest_bus,
    const uint8_t *src,
    int num_samples,
    int num_channels,
    int bps
) {
    const int total_elements = num_samples * num_channels;

    for (int i = 0; i < total_elements; i++) {
        const int off = i * bps;
        float s = (float)read_sample(&src[off], bps);

        if (bps == 1) {
            s -= 128.0f;
        }

        dest_bus[i] = s;
    }
}
static void vj_audio_accumulate_to_bus(
    float *bus,
    const uint8_t *in,
    int num_samples,
    int num_channels,
    int bps,
    float opacity
) {
    const int total_elements = num_samples * num_channels;

    for (int i = 0; i < total_elements; i++) {
        const int off = i * bps;

        float s_new = (float)read_sample(&in[off], bps);

        if (bps == 1) {
            s_new -= 128.0f;
        }

        bus[i] += (s_new * opacity);
    }
}


static void vj_audio_finalize_mix(
    uint8_t *dest,
    const float *mix_bus,
    int num_samples,
    int num_channels,
    int bps
) {
    const float max_val =
        (bps == 1) ? 127.0f :
        (bps == 2) ? 32767.0f :
        (bps == 3) ? 8388607.0f :
                     2147483647.0f;

    const int total_elements = num_samples * num_channels;

    for (int i = 0; i < total_elements; i++) {
        const int off = i * bps;
        float mixed = mix_bus[i] * POST_MIX_TRIM;

        if (mixed > max_val) {
            mixed = max_val;
        } else if (mixed < -max_val) {
            mixed = -max_val;
        }

        int32_t out_val;
        if (bps == 1) {
            out_val = (int32_t)(mixed + 128.0f);
        } else {
            out_val = (int32_t)mixed;
        }

        write_sample(&dest[off], bps, out_val);
    }

}


void vj_audio_consume_chain(veejay_t *info, uint8_t *audio_chunk, int in_samples) {
    performer_global_t *g = (performer_global_t*) info->performer;
    performer_t *p = g->A;

    int next_idx = 1 - g->audio_chain_index;
    audio_chain_buffer_t *next_buf = &g->audio_chain_buffers[next_idx];
    int expected = AC_STATE_READY;
    int chans = info->current_edit_list->audio_chans;
    int bytesperframe = info->current_edit_list->audio_bps;
    int bps1 = bytesperframe / chans;

    if (__atomic_compare_exchange_n(&next_buf->state, &expected, AC_STATE_CONSUMING,
                                   false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
    {
        atomic_store_int(&g->audio_chain_buffers[g->audio_chain_index].state, AC_STATE_IDLE);
        g->audio_chain_index = next_idx;
    }
    audio_chain_buffer_t *buf = &g->audio_chain_buffers[g->audio_chain_index];

    if (buf->state != AC_STATE_CONSUMING) {
        return;
    }

    float *mix_bus = g->accum[g->audio_chain_index];
    vj_audio_load_to_bus(mix_bus, audio_chunk, in_samples, chans, bps1);

    for (int i = 0; i < buf->count; i++) {
        audio_chain_entry_t *entry = &buf->entries[i];

        if (entry->sample_id == info->uc->sample_id) {
            continue;
        }
        if (entry->sample_type != VJ_PLAYBACK_MODE_SAMPLE) continue;

        if(entry->sample_id <= 0) continue;

        int num_samples = vj_perform_queue_audio_frame_buf(
            info, p, entry->buffer, entry->el, entry->speed, entry->offset, entry->sample_id
        );

        if (num_samples > 0) {

            int num_channels = entry->el->audio_chans;
            int bps = entry->el->audio_bps / num_channels;

            vj_audio_accumulate_to_bus(
                mix_bus,
                entry->buffer,
                num_samples,
                chans,
                bps,
                entry->opacity
            );

            entry->offset = vj_calc_next_sub_audioframe(info, entry->sample_id, entry);
        }
    }

    vj_audio_finalize_mix(audio_chunk, mix_bus, in_samples, chans, bps1);
}

#endif


int vj_perform_get_width( veejay_t *info )
{
    return info->video_output_width;
}

int vj_perform_get_height( veejay_t *info )
{
    return info->video_output_height;
}


static char *vj_perform_print_credits(veejay_t *info)
{
    char text[2048];
    char arch[256] = "";
    char simd[512] = "";
    size_t pos;

    pos = 0;
#ifdef ARCH_MIPS
    pos += snprintf(arch + pos, sizeof(arch) - pos, "MIPS ");
#endif
#ifdef ARCH_PPC
    pos += snprintf(arch + pos, sizeof(arch) - pos, "PPC ");
#endif
#ifdef ARCH_X86_64
    pos += snprintf(arch + pos, sizeof(arch) - pos, "X86_64 ");
#endif
#ifdef ARCH_X86
    pos += snprintf(arch + pos, sizeof(arch) - pos, "X86 ");
#endif
#ifdef HAVE_ARM_ASIMD
    pos += snprintf(arch + pos, sizeof(arch) - pos, "ARM ASIMD ");
#endif
#ifdef HAVE_ARM_NEON
    pos += snprintf(arch + pos, sizeof(arch) - pos, "ARM NEON ");
#endif
#ifdef HAVE_ARM
    pos += snprintf(arch + pos, sizeof(arch) - pos, "ARM ");
#endif
#ifdef HAVE_ARMV7A
    pos += snprintf(arch + pos, sizeof(arch) - pos, "ARMv7A ");
#endif
#ifdef HAVE_DARWIN
    pos += snprintf(arch + pos, sizeof(arch) - pos, "Darwin ");
#endif
#ifdef HAVE_PS2
    pos += snprintf(arch + pos, sizeof(arch) - pos, "PS2 ");
#endif

    pos = 0;
#ifdef HAVE_ALTIVEC
    pos += snprintf(simd + pos, sizeof(simd) - pos, "Altivec ");
#endif
#ifdef HAVE_ASM_SSE
    pos += snprintf(simd + pos, sizeof(simd) - pos, "SSE ");
#endif
#ifdef HAVE_ASM_SSE2
    pos += snprintf(simd + pos, sizeof(simd) - pos, "SSE2 ");
#endif
#ifdef HAVE_ASM_SSE4_1
    pos += snprintf(simd + pos, sizeof(simd) - pos, "SSE4.1 ");
#endif
#ifdef HAVE_ASM_SSE4_2
    pos += snprintf(simd + pos, sizeof(simd) - pos, "SSE4.2 ");
#endif
#ifdef HAVE_ASM_MMX
    pos += snprintf(simd + pos, sizeof(simd) - pos, "MMX ");
#endif
#ifdef HAVE_ASM_MMXEXT
    pos += snprintf(simd + pos, sizeof(simd) - pos, "MMXEXT ");
#endif
#ifdef HAVE_ASM_MMX2
    pos += snprintf(simd + pos, sizeof(simd) - pos, "MMX2 ");
#endif
#ifdef HAVE_ASM_3DNOW
    pos += snprintf(simd + pos, sizeof(simd) - pos, "3DNow ");
#endif
#ifdef HAVE_ASM_AVX
    pos += snprintf(simd + pos, sizeof(simd) - pos, "AVX ");
#endif
#ifdef HAVE_ASM_AVX2
    pos += snprintf(simd + pos, sizeof(simd) - pos, "AVX2 ");
#endif
#ifdef HAVE_ASM_AVX512
    pos += snprintf(simd + pos, sizeof(simd) - pos, "AVX512 ");
#endif

    snprintf(text, sizeof(text),
        "This is Veejay %s\n"
        "%s\n\n"
        "%-15s: %s\n"
        "%-15s: %s\n"
        "%-15s: %s\n"
        "%-15s: %d bytes\n"
        "%-15s: %d bytes\n"
        "%-15s: %s\n"
        "%-15s: %s\n",
        VERSION,
        intro,
        "Build OS", BUILD_OS,
        "Kernel", BUILD_KERNEL,
        "Machine", BUILD_MACHINE,
        "CPU Cache", cpu_get_cacheline_size(),
        "Mem Align", mem_align_size(),
        "Architecture", arch,
        "SIMD/Ext", simd
    );

    return vj_strdup(text);
}

static char *osd_drift_indicator(double drift_s, double spvf)
{
    static char buf[32];
    static double ema_drift = 0.0;
    static int initialized = 0;

    const int len = 13;
    const int center = len / 2;

    const double alpha = 0.12;
    const double deadzone = 0.02 * spvf;

    if (!initialized) {
        ema_drift = drift_s;
        initialized = 1;
    } else {
        ema_drift = alpha * drift_s + (1.0 - alpha) * ema_drift;
    }

    double display = ema_drift;

    if (display > -deadzone && display < deadzone)
        display = 0.0;

    double drift_frames = display / spvf;
    double abs_frames = fabs(drift_frames);

    const double range_frames = 0.5;

    if (drift_frames >  range_frames) drift_frames =  range_frames;
    if (drift_frames < -range_frames) drift_frames = -range_frames;

    int bars = (int)(drift_frames / range_frames * center);

    char fill = '#';
    if (abs_frames > 0.5)
        fill = '!';
    else if (abs_frames > 0.25)
        fill = '+';

    for (int i = 0; i < len; i++)
        buf[i] = '-';

    buf[center] = '|';

    if (bars > 0) {
        for (int i = 1; i <= bars && center + i < len; i++)
            buf[center + i] = fill;
    }
    else if (bars < 0) {
        for (int i = -1; i >= bars && center + i >= 0; i--)
            buf[center + i] = fill;
    }

    buf[len] = '\0';

    char dir = '=';
    double mag = drift_frames;
    if(mag < -0.005) {
        dir = '<';
        mag = -mag;
    }
    else if(mag > 0.005) {
        dir = '>';
    }
    else {
        mag = 0.0;
    }

    snprintf(buf + len, sizeof(buf) - len,
             " D%c%.2f", dir, mag);

    return buf;
}


static char *osd_performance_indicator(double render_duration, double spvf) {
    static char buf[64];
    static double ema_duration = -1.0;
    static double ema_load_pct = -1.0;

    const double alpha_dur  = 0.15;
    const double alpha_load = 0.25;

    if (ema_duration < 0) {
        ema_duration = render_duration;
        ema_load_pct = (render_duration / spvf) * 100.0;
    } else {
        ema_duration = alpha_dur * render_duration + (1.0 - alpha_dur) * ema_duration;
        double raw_load = (ema_duration / spvf) * 100.0;
        ema_load_pct = alpha_load * raw_load + (1.0 - alpha_load) * ema_load_pct;
    }

    const double skip_threshold = 1.5 * spvf;
    const char *status;
    if (ema_duration > skip_threshold) status = "OVLD";
    else if (ema_duration > spvf)      status = "LAG ";
    else if (ema_duration > 0.85*spvf) status = "WARN";
    else                               status = "OK  ";

    double load = ema_load_pct;
    if (load < 0.0)
        load = 0.0;
    else if (load > 999.0)
        load = 999.0;

    char spark[7];
    int bars = (int)((load + 8.33) / 16.66);
    if (bars > 6) bars = 6;
    if (bars < 0) bars = 0;
    for (int i = 0; i < 6; i++) spark[i] = (i < bars) ? '#' : '-';
    spark[6] = '\0';

    double display_duration = ema_duration;
    if(display_duration < 0.0)
        display_duration = 0.0;
    else if(display_duration > 99.999)
        display_duration = 99.999;

    int display_ms = (int)(display_duration * 1000.0 + 0.5);
    int display_load = (int)(load + 0.5);

    if(display_ms < 0)
        display_ms = 0;
    else if(display_ms > 9999)
        display_ms = 9999;

    if(display_load < 0)
        display_load = 0;
    else if(display_load > 999)
        display_load = 999;

    snprintf(buf, sizeof(buf),
             "%s[%s] %4dms %3d%%",
             status, spark, display_ms, display_load);

    return buf;
}

static char *osd_xrun_indicator(long underruns, long xruns)
{
    static char buf[32];
    static long last_u = 0;
    static long last_x = 0;
    static double severity = 0.0;

    const int len = 5;
    const double decay = 0.95;

    long du = underruns - last_u;
    long dx = xruns - last_x;

    last_u = underruns;
    last_x = xruns;

    severity += du * 0.3;
    severity += dx * 2.0;
    severity *= decay;

    if (severity > len)
        severity = len;

    int bars = (int)(severity + 0.5);

    buf[0] = 'X';
    buf[1] = 'R';
    buf[2] = '[';
    for (int i = 0; i < len; i++)
    {
        if (i < bars)
        {
            if (severity > 3.5)
                buf[i + 3] = '!';
            else if (severity > 1.5)
                buf[i + 3] = '+';
            else
                buf[i + 3] = '#';
        }
        else
            buf[i + 3] = '-';
    }
    buf[len + 3] = ']';
    buf[len + 4] = '\0';

    return buf;
}

static void osd_speed_token(char *dst, size_t dst_len, double value)
{
    char dir = '=';
    double mag = value;

    if(!dst || dst_len == 0)
        return;

    if(mag < -0.005) {
        dir = '<';
        mag = -mag;
    }
    else if(mag > 0.005) {
        dir = '>';
    }
    else {
        mag = 0.0;
    }

    if(mag > 99.99)
        mag = 99.99;

    snprintf(dst, dst_len, "%c%.2f", dir, mag);
}

#ifdef HAVE_JACK
static const char *osd_audio_source_name(int source)
{
    switch(source) {
        case VJ_RECORD_AUDIO_SOURCE_AUTO:      return "auto";
        case VJ_RECORD_AUDIO_SOURCE_ORIGINAL:  return "orig";
        case VJ_RECORD_AUDIO_SOURCE_EXTERNAL: return "ext";
        case VJ_RECORD_AUDIO_SOURCE_SILENCE:   return "sil";
        default: return "unk";
    }
}

static const char *osd_audio_open_name(int open)
{
    return open ? "up" : "dn";
}

static int osd_display_clampi(int value, int lo, int hi)
{
    if(value < lo)
        return lo;
    if(value > hi)
        return hi;
    return value;
}

static long long osd_display_clampll(long long value, long long lo, long long hi)
{
    if(value < lo)
        return lo;
    if(value > hi)
        return hi;
    return value;
}

static int osd_pct100(float value)
{
    int pct = (int)(value * 100.0f + 0.5f);
    return osd_display_clampi(pct, 0, 999);
}

static int osd_pct_int(int value)
{
    return osd_display_clampi(value, 0, 999);
}

static void osd_int_dir_token(char *dst, size_t dst_len, int value)
{
    char dir = '=';
    unsigned int mag;

    if(!dst || dst_len == 0)
        return;

    if(value < 0) {
        dir = '<';
        mag = (unsigned int)(-(value + 1)) + 1U;
    }
    else if(value > 0) {
        dir = '>';
        mag = (unsigned int)value;
    }
    else {
        mag = 0U;
    }

    if(mag > 99U)
        mag = 99U;

    snprintf(dst, dst_len, "%c%2u", dir, mag);
}

static void osd_signed_int_token(char *dst, size_t dst_len, int value)
{
    char sign = '=';
    unsigned int mag;

    if(!dst || dst_len == 0)
        return;

    if(value < 0) {
        sign = '-';
        mag = (unsigned int)(-(value + 1)) + 1U;
    }
    else if(value > 0) {
        sign = '+';
        mag = (unsigned int)value;
    }
    else {
        mag = 0U;
    }

    if(mag > 9999U)
        mag = 9999U;

    snprintf(dst, dst_len, "%c%4u", sign, mag);
}

static const char *osd_sync_mode_name(int mode)
{
    switch(mode) {
        case VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL:      return "ana";
        case VJ_AUDIO_SYNC_MODE_MONITOR:            return "mon";
        case VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY:  return "trick";
        case VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW:       return "follow";
        case VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE:       return "bridge";
        case VJ_AUDIO_SYNC_MODE_TRACK_ALIGN:        return "align";
        case 0:
        default: return "off";
    }
}

static const char *osd_sync_source_name(int source)
{
    switch(source) {
        case VJ_AUDIO_SYNC_SOURCE_JACK:     return "jack";
        case VJ_AUDIO_SYNC_SOURCE_WAV_FILE: return "wav";
        case VJ_AUDIO_SYNC_SOURCE_PUSH:     return "push";
        default: return "none";
    }
}

static const char *osd_bridge_state_name(int state)
{
    switch(state) {
        case VJ_AUDIO_SYNC_BRIDGE_STATE_WAIT_SOURCE: return "wsrc";
        case VJ_AUDIO_SYNC_BRIDGE_STATE_WAIT_TARGET: return "wtgt";
        case VJ_AUDIO_SYNC_BRIDGE_STATE_LOCKED:      return "lock";
        case VJ_AUDIO_SYNC_BRIDGE_STATE_HOLD:        return "hold";
        case VJ_AUDIO_SYNC_BRIDGE_STATE_FALLBACK:    return "fall";
        case VJ_AUDIO_SYNC_BRIDGE_STATE_IDLE:
        default: return "idle";
    }
}

static const char *osd_track_state_name(int state)
{
    switch(state) {
        case VJ_AUDIO_SYNC_TRACK_STATE_WAIT_SOURCE: return "wsrc";
        case VJ_AUDIO_SYNC_TRACK_STATE_WAIT_TARGET: return "wtgt";
        case VJ_AUDIO_SYNC_TRACK_STATE_SEARCHING:   return "srch";
        case VJ_AUDIO_SYNC_TRACK_STATE_LOCKED:      return "lock";
        case VJ_AUDIO_SYNC_TRACK_STATE_HOLD:        return "hold";
        case VJ_AUDIO_SYNC_TRACK_STATE_FALLBACK:    return "fall";
        case VJ_AUDIO_SYNC_TRACK_STATE_IDLE:
        default: return "idle";
    }
}

static void osd_bpm_text(char *dst, size_t dst_len, float bpm)
{
    if(!dst || dst_len == 0)
        return;
    if(bpm >= 20.0f && bpm <= 300.0f)
        snprintf(dst, dst_len, "%5.1f", (double)bpm);
    else
        snprintf(dst, dst_len, "---.-");
}

static double osd_effective_visual_fps(veejay_t *info, const vj_audio_sync_snapshot_t *snap)
{
    double base_fps = 0.0;
    double ratio = 1.0;

    if(info && info->settings && info->settings->output_fps > 0.0f)
        base_fps = (double)info->settings->output_fps;
    else if(info && info->current_edit_list && info->current_edit_list->video_fps > 0.0)
        base_fps = info->current_edit_list->video_fps;

    if(base_fps <= 0.0)
        base_fps = 25.0;

    if(snap && snap->mode == VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW &&
       snap->bridge_correction >= 0.25 && snap->bridge_correction <= 4.0)
        ratio = snap->bridge_correction;

    return base_fps * ratio;
}

static int osd_audio_clock_line(veejay_t *info,
                                char *dst,
                                size_t dst_len,
                                int multiline)
{
    video_playback_setup *settings;
    vj_audio_sync_snapshot_t snap;
    int have_sync;
    const int audio_src = info && info->settings
                        ? atomic_load_int(&info->settings->audio_osd.last_src) : 0;
    const char *sep = multiline ? "\n" : " | ";
    char source_bpm[24];
    char target_bpm[24];
    char audio_speed[16];
    char off_text[24];
    char ppm_text[24];
    char engine[192];
    char queue[96];

    if(!dst || dst_len == 0)
        return 0;
    dst[0] = '\0';



    settings = info->settings;
    have_sync = vj_audio_sync_get_snapshot(&settings->audio_sync, &snap);

    const int speed = atomic_load_int(&settings->audio_osd.last_speed);
    const int sfd = atomic_load_int(&settings->audio_osd.last_sfd);
    const int q_ms = atomic_load_int(&settings->audio_osd.last_qdepth_ms);
    const long long drop_pending = atomic_load_long_long(&settings->audio_osd.prod_pending_drop_frames);
    const long long drop_video = atomic_load_long_long(&settings->audio_osd.prod_video_drop_frames);
    const long long slow = atomic_load_long_long(&settings->audio_osd.prod_slow_renders);
    const long long anomalies = atomic_load_long_long(&settings->audio_osd.prod_anomalies);

    osd_int_dir_token(audio_speed, sizeof(audio_speed), speed);

    if(drop_pending || drop_video || slow || anomalies) {
        snprintf(engine, sizeof(engine),
                 "A:%s v%s sf%2d q%3d drop%3lld/%3lld slow%3lld err%3lld",
                 osd_audio_source_name(audio_src),
                 audio_speed,
                 osd_display_clampi(sfd, 0, 99),
                 osd_display_clampi(q_ms, 0, 999),
                 osd_display_clampll(drop_pending, 0, 999),
                 osd_display_clampll(drop_video, 0, 999),
                 osd_display_clampll(slow, 0, 999),
                 osd_display_clampll(anomalies, 0, 999));
    } else {
        snprintf(engine, sizeof(engine),
                 "A:%s v%s sf%2d q%3d",
                 osd_audio_source_name(audio_src),
                 audio_speed,
                 osd_display_clampi(sfd, 0, 99),
                 osd_display_clampi(q_ms, 0, 999));
    }

    if(!have_sync || !snap.enabled || snap.mode == 0) {
        snprintf(dst, dst_len, "AUD %s", engine);
        return 1;
    }

    osd_bpm_text(source_bpm, sizeof(source_bpm), snap.bpm);
    osd_bpm_text(target_bpm, sizeof(target_bpm), snap.target_bpm);

    queue[0] = '\0';
    if(snap.mode == VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW ||
       snap.mode == VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE ||
       snap.mode == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN)
    {
        const long queue_overruns = (long)osd_display_clampll(snap.target_queue_overruns, 0, 99);
        if(queue_overruns) {
            snprintf(queue, sizeof(queue),
                     " tq%3d/%3d ov%2ld",
                     osd_display_clampi(snap.target_queue_retained_ms, 0, 999),
                     osd_display_clampi(snap.target_queue_ring_ms, 0, 999),
                     queue_overruns);
        }
    }

    switch(snap.mode) {
        case VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL:
            snprintf(dst, dst_len,
                     "S:ana %s %s r%d bpm%s c%3d ph%3d l%3d tr%3d%s%s",
                     osd_sync_source_name(snap.source),
                     osd_audio_open_name(snap.open),
                     snap.running,
                     source_bpm,
                     osd_pct100(snap.confidence),
                     osd_pct100(snap.beat_phase),
                     osd_pct100(snap.level),
                     osd_pct100(snap.transient),
                     sep, engine);
            break;

        case VJ_AUDIO_SYNC_MODE_MONITOR:
        case VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY:
            snprintf(dst, dst_len,
                     "S:%s %s %s r%d bpm%s c%3d l%3d tr%3d%s%s",
                     osd_sync_mode_name(snap.mode),
                     osd_sync_source_name(snap.source),
                     osd_audio_open_name(snap.open),
                     snap.running,
                     source_bpm,
                     osd_pct100(snap.confidence),
                     osd_pct100(snap.level),
                     osd_pct100(snap.transient),
                     sep, engine);
            break;

        case VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW:
            snprintf(dst, dst_len,
                     "S:follow %s %s src%s/%3d clip%s/%3d r%5.3f pull%2d fps%6.2f %s%s%s%s",
                     osd_sync_source_name(snap.source),
                     osd_audio_open_name(snap.open),
                     source_bpm,
                     osd_pct100(snap.confidence),
                     target_bpm,
                     osd_pct100(snap.target_confidence),
                     snap.bridge_correction,
                     osd_display_clampi(snap.max_correction_pct, 0, 99),
                     osd_effective_visual_fps(info, &snap),
                     osd_bridge_state_name(snap.bridge_state),
                     queue, sep, engine);
            break;

        case VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE:
            snprintf(dst, dst_len,
                     "S:bridge %s %s src%s/%3d tgt%s/%3d r%5.3f max%2d %s%s%s%s",
                     osd_sync_source_name(snap.source),
                     osd_audio_open_name(snap.open),
                     source_bpm,
                     osd_pct100(snap.confidence),
                     target_bpm,
                     osd_pct100(snap.target_confidence),
                     snap.bridge_correction,
                     osd_display_clampi(snap.max_correction_pct, 0, 99),
                     osd_bridge_state_name(snap.bridge_state),
                     queue, sep, engine);
            break;

        case VJ_AUDIO_SYNC_MODE_TRACK_ALIGN:
            osd_signed_int_token(off_text, sizeof(off_text), snap.track_align_offset_ms);
            osd_signed_int_token(ppm_text, sizeof(ppm_text), snap.track_align_correction_ppm);
            snprintf(dst, dst_len,
                     "S:align %s %s src%s/%3d clip%s/%3d %s off%s c%3d ppm%s %s%s%s%s",
                     osd_sync_source_name(snap.source),
                     osd_audio_open_name(snap.open),
                     source_bpm,
                     osd_pct100(snap.confidence),
                     target_bpm,
                     osd_pct100(snap.target_confidence),
                     snap.track_align_locked ? "lock" : "srch",
                     off_text,
                     osd_pct_int(snap.track_align_confidence_pct),
                     ppm_text,
                     osd_track_state_name(snap.track_align_state),
                     queue, sep, engine);
            break;

        default:
            snprintf(dst, dst_len,
                     "S:%s %s %s r%d bpm%s c%3d%s%s",
                     osd_sync_mode_name(snap.mode),
                     osd_sync_source_name(snap.source),
                     osd_audio_open_name(snap.open),
                     snap.running,
                     source_bpm,
                     osd_pct100(snap.confidence),
                     sep, engine);
            break;
    }

    return multiline ? 2 : 1;
}

static int vj_perform_audio_clock_osd_status(veejay_t *info,
                                             char *dst,
                                             size_t dst_len)
{
    const int multiline = info && info->video_output_width < 1280;
    return osd_audio_clock_line(info, dst, dst_len, multiline);
}

#endif


static double vj_perform_osd_effective_fps(veejay_t *info)
{
    video_playback_setup *settings;
    double fps = 0.0;

    settings = info->settings;

    if(settings->output_fps > 0.0f)
        fps = (double)settings->output_fps;
    else if(settings->spvf > 0.000001)
        fps = 1.0 / settings->spvf;
    else if(info->current_edit_list && info->current_edit_list->video_fps > 0.0)
        fps = info->current_edit_list->video_fps;

    if(fps <= 0.0)
        fps = 25.0;

#ifdef HAVE_JACK
    {
        vj_audio_sync_snapshot_t snap;

        if(vj_audio_sync_get_snapshot(&settings->audio_sync, &snap) &&
           snap.enabled &&
           snap.mode == VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW &&
           snap.bridge_correction >= 0.25f &&
           snap.bridge_correction <= 4.0f)
        {
            fps *= (double)snap.bridge_correction;
        }
    }
#endif

    if(fps < 0.01)
        fps = 0.0;
    else if(fps > 999.99)
        fps = 999.99;

    return fps;
}

static void osd_copy_single_line(char *dst, size_t dst_len, const char *src)
{
    size_t n = 0;
    int pending_space = 0;

    if(!dst || dst_len == 0)
        return;

    dst[0] = '\0';
    if(!src)
        return;

    while(*src && n + 1 < dst_len) {
        unsigned char c = (unsigned char)*src++;

        if(c == '\n' || c == '\r' || c == '\t' || c == ' ') {
            pending_space = n > 0;
            continue;
        }

        if(pending_space && n + 1 < dst_len)
            dst[n++] = ' ';

        dst[n++] = (char)c;
        pending_space = 0;
    }

    dst[n] = '\0';
}

static int vj_perform_osd_status(veejay_t *info, char *dst, size_t dst_len)
{
    if(!info->current_edit_list || !info->uc ||
       !dst || dst_len == 0)
        return 0;

    video_playback_setup *settings = info->settings;
    video_playback_stats *stats = &info->stats;
    char view_text[128];
    view_text[0] = '\0';
    char *more = NULL;

    if(info->composite) {
        void *vp = composite_get_vp(info->composite);
        if(viewport_get_mode(vp) == 1)
            more = viewport_get_my_status(vp);
    }

    if(more) {
        osd_copy_single_line(view_text, sizeof(view_text), more);
        free(more);
    }

    MPEG_timecode_t tc;
    veejay_memset(&tc, 0, sizeof(tc));

    y4m_ratio_t ratio = mpeg_conform_framerate((double)info->current_edit_list->video_fps);
    int n = mpeg_framerate_code(ratio);

    mpeg_timecode(&tc, stats->current_frame, n, info->current_edit_list->video_fps);
    char timecode[20];
    snprintf(timecode, sizeof(timecode), "%02d:%02d:%02d:%02d", tc.h, tc.m, tc.s, tc.f);

    mpeg_timecode(&tc, stats->total_frames_produced, n, info->current_edit_list->video_fps);
    char master_timecode[20];
    snprintf(master_timecode, sizeof(master_timecode), "%02d:%02d:%02d:%02d", tc.h, tc.m, tc.s, tc.f);

    float speed = atomic_load_int(&settings->current_playback_speed);
    if(info->sfd)
        speed = 1.0f / info->sfd;

    long ur = 0;
#ifdef HAVE_JACK
    ur = info->audio == AUDIO_PLAY ? vj_jack_underruns() : 0;
#endif

    const char *audio_info = osd_xrun_indicator(ur, stats->xruns);
    const char *drift_info = osd_drift_indicator(stats->delta_s, settings->spvf);
    const char *perf_info = osd_performance_indicator(stats->render_duration, settings->spvf);
    double effective_fps = vj_perform_osd_effective_fps(info);
    char speed_text[32];
    char fps_text[32];

    osd_speed_token(speed_text, sizeof(speed_text), speed);
    snprintf(fps_text, sizeof(fps_text), "%6.2f", effective_fps);

    const char *mode_str = "PLAIN ";
    int mode_total = 1;
    switch(info->uc->playback_mode) {
        case VJ_PLAYBACK_MODE_SAMPLE:
            mode_str = "SAMPLE";
            mode_total = sample_size();
            break;
        case VJ_PLAYBACK_MODE_TAG:
            mode_str = "STREAM";
            mode_total = vj_tag_size();
            break;
    }

    int source_id = vj_perform_clampi(info->uc->sample_id, -999, 9999);
    mode_total = vj_perform_clampi(mode_total, 0, 9999);

    long long skipped = (long long)stats->total_frames_skipped;
    if(skipped < 0)
        skipped = 0;
    else if(skipped > 9999)
        skipped = 9999;

    const char *view_sep = view_text[0] ? "  VIEW " : "";

    if(info->video_output_width < 1280) {
        snprintf(dst, dst_len,
                 "PLAY  OUT %s  SRC %s%s%s\n"
                 "SRC   %-6s %4d/%-4d  FRAME %9lld  SPEED %sx\n"
                 "PERF  FPS%s  DROP %4lld  CLK %s  AUD %s\n"
                 "LOAD  %s",
                 master_timecode,
                 timecode,
                 view_sep,
                 view_text,
                 mode_str,
                 source_id,
                 mode_total,
                 (long long)stats->current_frame,
                 speed_text,
                 fps_text,
                 skipped,
                 drift_info,
                 audio_info,
                 perf_info);
    }
    else {
        snprintf(dst, dst_len,
                 "PLAY  OUT %s  SRC %s  %-6s %4d/%-4d  FRAME %9lld%s%s\n"
                 "PERF  SPEED %sx  FPS%s  DROP %4lld  CLK %s  AUD %s  %s",
                 master_timecode,
                 timecode,
                 mode_str,
                 source_id,
                 mode_total,
                 (long long)stats->current_frame,
                 view_sep,
                 view_text,
                 speed_text,
                 fps_text,
                 skipped,
                 drift_info,
                 audio_info,
                 perf_info);
    }

    dst[dst_len - 1] = '\0';
    return dst[0] ? (info->video_output_width < 1280 ? 4 : 2) : 0;
}

static void vj_perform_render_osd(veejay_t *info,
                                  video_playback_setup *settings,
                                  VJFrame *frame)
{
    if(info->use_osd <= 0)
        return;

    if(!frame->ssm) {
        chroma_supersample(settings->sample_mode, frame, frame->data);
        vj_perform_set_444(frame);
    }

    char status_buffer[2048];
    char audio_buffer[2048];
    char *owned_osd_text = NULL;
    const char *osd_text = NULL;
    int placement = 0;
    int osd_lines = 0;
    int audio_lines = 0;

    if(info->use_osd == 2) {
        placement = 1;
        owned_osd_text = vj_perform_print_credits(info);
        osd_text = owned_osd_text;
    }
    else if(info->use_osd == 1) {
        osd_lines = vj_perform_osd_status(info, status_buffer, sizeof(status_buffer));
        if(osd_lines > 0)
            osd_text = status_buffer;
#ifdef HAVE_JACK
        audio_lines = vj_perform_audio_clock_osd_status(info, audio_buffer, sizeof(audio_buffer));
#endif
    }
    else if(info->use_osd == 3 && info->composite) {
        placement = 1;
        owned_osd_text = viewport_get_my_help(composite_get_vp(info->composite));
        osd_text = owned_osd_text;
    }

    if(audio_lines > 0)
        vj_font_render_osd_panel_lines(info->osd, frame, audio_buffer, 1, audio_lines);

    if(osd_text) {
        if(osd_lines > 0)
            vj_font_render_osd_panel_lines(info->osd, frame, osd_text, placement, osd_lines);
        else
            vj_font_render_osd_status(info->osd, frame, (char*)osd_text, placement);
    }

    free(owned_osd_text);
}

static inline size_t vj_output_hold_frame_size(const VJFrame *frame, int plane_sizes[4])
{
    plane_sizes[0] = frame->len;
    plane_sizes[1] = frame->uv_len;
    plane_sizes[2] = frame->uv_len;
    plane_sizes[3] = (frame->data[3] && frame->stride[3] > 0) ? frame->stride[3] * frame->height : 0;

    return (size_t)plane_sizes[0] +
           (size_t)plane_sizes[1] +
           (size_t)plane_sizes[2] +
           (size_t)plane_sizes[3];
}

static inline int vj_output_hold_ensure_buffer(performer_t *p, size_t need)
{
    if(p->output_hold_buffer && p->output_hold_buflen >= need)
        return 1;

    uint8_t *buf = (uint8_t*) vj_malloc(need);
    if(!buf) {
        veejay_msg(VEEJAY_MSG_ERROR, "HOLD: Unable to allocate final output freeze buffer");
        return 0;
    }

    if(p->output_hold_buffer)
        free(p->output_hold_buffer);

    p->output_hold_buffer = buf;
    p->output_hold_buflen = need;
    return 1;
}

static inline void vj_output_hold_planes(performer_t *p, const int plane_sizes[4], uint8_t *planes[4])
{
    planes[0] = p->output_hold_buffer;
    planes[1] = planes[0] + plane_sizes[0];
    planes[2] = planes[1] + plane_sizes[1];
    planes[3] = plane_sizes[3] > 0 ? (planes[2] + plane_sizes[2]) : NULL;
}

static inline void vj_perform_source_hold_tick(veejay_t *info)
{
    video_playback_setup *settings = info->settings;

    if(!atomic_load_int(&settings->hold_status))
        return;

    if(atomic_add_fetch_old_int(&settings->hold_pos, -1) <= 1)
        veejay_hold_frame(info, 0, 0);
}

static inline int vj_perform_output_hold_replay(veejay_t *info,
                                                performer_t *p,
                                                VJFrame *dst)
{
    video_playback_setup *s = info->settings;

    if(!s->hold_fx)
        return 0;

    if(s->output_hold_capture || !s->output_hold_ready ||
       !s->hold_fx_prev)
        return 0;

    int plane_sizes[4];
    size_t need = vj_output_hold_frame_size(dst, plane_sizes);
    if(need == 0 || !p->output_hold_buffer || p->output_hold_buflen < need) {
        s->output_hold_ready = 0;
        s->output_hold_capture = 1;
        return 0;
    }

    uint8_t *hold_planes[4];
    vj_output_hold_planes(p, plane_sizes, hold_planes);
    vj_frame_copy(hold_planes, dst->data, plane_sizes);

    return 1;
}

static inline void vj_perform_output_hold_update(veejay_t *info, performer_t *p, VJFrame *dst)
{
    video_playback_setup *s = info->settings;

    if(!s->hold_fx) {
        s->hold_fx_prev = 0;
        s->output_hold_capture = 0;
        return;
    }

    int plane_sizes[4];
    size_t need = vj_output_hold_frame_size(dst, plane_sizes);
    if(need == 0 || !vj_output_hold_ensure_buffer(p, need)) {
        s->output_hold_capture = 0;
        s->output_hold_ready = 0;
        s->hold_fx_prev = 0;
        return;
    }

    uint8_t *hold_planes[4];
    vj_output_hold_planes(p, plane_sizes, hold_planes);

    const int capture = s->output_hold_capture ||
                        !s->output_hold_ready ||
                        !s->hold_fx_prev;

    if(capture) {
        vj_frame_copy(dst->data, hold_planes, plane_sizes);
        s->output_hold_capture = 0;
        s->output_hold_ready = 1;
        s->hold_fx_prev = 1;
    }
    else {
        vj_frame_copy(hold_planes, dst->data, plane_sizes);
    }
}


static  void    vj_perform_finish_chain( veejay_t *info,performer_t *p,VJFrame *frame, int sample_id, int source_type )
{
    int result = 0;

    if(source_type == VJ_PLAYBACK_MODE_TAG )
    {
        result = vj_perform_post_chain_tag(info,p, frame, sample_id);
    }
    else if(source_type == VJ_PLAYBACK_MODE_SAMPLE )
    {
        result = vj_perform_post_chain_sample(info,p, frame, sample_id);
    }

    if( result ) {
        p->pvar_.follow_run = result;
    }
}

typedef struct {
    char status_buffer[2048];
    char more_buffer[2048];
    char audio_buffer[2048];
    char *owned_text;
    const char *text;
    const char *more_text;
    int placement;
    int lines;
    int more_lines;
    int audio_lines;
} vj_perform_output_osd_t;

static void vj_perform_output_osd_collect(veejay_t *info,
                                          video_playback_setup *settings,
                                          vj_perform_output_osd_t *osd)
{
    veejay_memset(osd, 0, sizeof(*osd));

    if(!settings->composite)
        return;

#ifdef HAVE_SDL
    if(info->use_osd == 2) {
        osd->owned_text = vj_perform_print_credits(info);
        osd->text = osd->owned_text;
        osd->placement = 1;
    }
    else if(info->use_osd == 1) {
        osd->lines = vj_perform_osd_status(info,
                                           osd->status_buffer,
                                           sizeof(osd->status_buffer));
        if(osd->lines > 0)
            osd->text = osd->status_buffer;
#ifdef HAVE_JACK
        osd->audio_lines = vj_perform_audio_clock_osd_status(
            info, osd->audio_buffer, sizeof(osd->audio_buffer));
#endif
    }
    else if(info->use_osd == 3 && info->composite) {
        osd->placement = 1;
        osd->owned_text = viewport_get_my_help(composite_get_vp(info->composite));
        osd->text = osd->owned_text;
        osd->more_lines = vj_perform_osd_status(info,
                                                osd->more_buffer,
                                                sizeof(osd->more_buffer));
        if(osd->more_lines > 0)
            osd->more_text = osd->more_buffer;
    }
#else
    (void)info;
#endif
}

static void vj_perform_output_osd_render(veejay_t *info,
                                         VJFrame *frame,
                                         const vj_perform_output_osd_t *osd)
{
    if(osd->audio_lines > 0)
        vj_font_render_osd_panel_lines(info->osd, frame,
                                       (char*)osd->audio_buffer,
                                       1, osd->audio_lines);

    if(osd->text) {
        if(osd->lines > 0)
            vj_font_render_osd_panel_lines(info->osd, frame,
                                           (char*)osd->text,
                                           osd->placement, osd->lines);
        else
            vj_font_render_osd_status(info->osd, frame,
                                      (char*)osd->text, osd->placement);
    }

    if(osd->more_text) {
        if(osd->more_lines > 0)
            vj_font_render_osd_panel_lines(info->osd, frame,
                                           (char*)osd->more_text,
                                           0, osd->more_lines);
        else
            vj_font_render_osd_status(info->osd, frame,
                                      (char*)osd->more_text, 0);
    }
}

static void vj_perform_handle_composite_input(veejay_t *info,
                                               performer_t *p,
                                               video_playback_setup *settings)
{
    if(!settings->composite)
        return;

    uint8_t *pri[4] = {
        p->primary_buffer[0]->Y,
        p->primary_buffer[0]->Cb,
        p->primary_buffer[0]->Cr,
        p->primary_buffer[0]->alpha
    };


    if(composite_event(info->composite, pri,
                       info->uc->mouse[0], info->uc->mouse[1], info->uc->mouse[2],
                       vj_perform_get_width(info), vj_perform_get_height(info),
                       info->homedir, info->uc->playback_mode, info->uc->sample_id)) {
#ifdef HAVE_SDL
        if(info->video_out == VIDEO_OUT_SDL)
            vj_sdl_grab(info->sdl, 0);
#endif
    }
}

static void vj_perform_compose_output_frame(veejay_t *info,
                                             performer_t *p,
                                             VJFrame *frame,
                                             video_playback_setup *settings,
                                             const vj_perform_output_osd_t *osd)
{
    uint8_t *pri[4] = {
        p->primary_buffer[0]->Y,
        p->primary_buffer[0]->Cb,
        p->primary_buffer[0]->Cr,
        p->primary_buffer[0]->alpha
    };

    if(!settings->composite) {
        vj_perform_output_osd_render(info, frame, osd);
        return;
    }

    VJFrame out;
    veejay_memcpy(&out, frame, sizeof(VJFrame));
    const int curfmt = out.format;
    if(out.ssm)
        out.format = (info->pixel_format == FMT_422F) ? PIX_FMT_YUVJ444P : PIX_FMT_YUV444P;

    if(!frame->ssm) {
        chroma_supersample(settings->sample_mode, frame, pri);
        vj_perform_set_444(frame);
    }

    composite_process(info->composite, &out, frame,
                      settings->composite, frame->format);

    VJFrame *draw = composite_get_draw_buffer(info->composite);
    if(draw)
        vj_perform_output_osd_render(info, draw, osd);

    if(!composite_copy_output_frame(info->composite, frame, settings->composite))
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to commit composite output frame");

    if(frame->ssm) {
        frame->uv_len = frame->uv_width * frame->uv_height;
        frame->format = curfmt;
    }
}

static void vj_perform_apply_mouse_tools(veejay_t *info,
                                         performer_t *p,
                                         VJFrame *frame,
                                         video_playback_setup *settings)
{
    if(settings->composite || info->uc->mouse[0] <= 0 || info->uc->mouse[1] <= 0)
        return;

    const int mouse_x = vj_perform_clampi(info->uc->mouse[0], 0, frame->width - 1);
    const int mouse_y = vj_perform_clampi(info->uc->mouse[1], 0, frame->height - 1);

    uint8_t *pri[4] = {
        p->primary_buffer[0]->Y,
        p->primary_buffer[0]->Cb,
        p->primary_buffer[0]->Cr,
        p->primary_buffer[0]->alpha
    };

    if(info->uc->mouse[2] == 1) {
        uint8_t y, u, v, r, g, b;
        y = pri[0][mouse_y * frame->width + mouse_x];
        if(frame->ssm == 1) {
            u = pri[1][mouse_y * frame->width + mouse_x];
            v = pri[2][mouse_y * frame->width + mouse_x];
        }
        else {
            u = pri[1][mouse_y * frame->uv_width + (mouse_x >> 1)];
            v = pri[2][mouse_y * frame->uv_width + (mouse_x >> 1)];
        }

        r = y + (1.370705f * (v - 128));
        g = y - (0.698001f * (v - 128)) - (0.337633f * (u - 128));
        b = y + (1.732446f * (u - 128));

        if(info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
            int pos = sample_get_selected_entry(info->uc->sample_id);
            int fx_id = sample_get_effect(info->uc->sample_id, pos);
            if(vje_has_rgbkey(fx_id)) {
                sample_set_effect_arg(info->uc->sample_id, pos, 1, r);
                sample_set_effect_arg(info->uc->sample_id, pos, 2, g);
                sample_set_effect_arg(info->uc->sample_id, pos, 3, b);
                veejay_msg(VEEJAY_MSG_INFO, "Selected RGB color #%02x%02x%02x", r, g, b);
            }
        }
        else if(info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG) {
            int pos = vj_tag_get_selected_entry(info->uc->sample_id);
            int fx_id = vj_tag_get_effect(info->uc->sample_id, pos);
            if(vje_has_rgbkey(fx_id)) {
                vj_tag_set_effect_arg(info->uc->sample_id, pos, 1, r);
                vj_tag_set_effect_arg(info->uc->sample_id, pos, 2, g);
                vj_tag_set_effect_arg(info->uc->sample_id, pos, 3, b);
                veejay_msg(VEEJAY_MSG_INFO, "Selected RGB color #%02x%02x%02x", r, g, b);
            }
        }
    }

    if(info->uc->mouse[2] == 2)
        info->uc->drawmode = !info->uc->drawmode;

    if(info->uc->mouse[2] == 0 && info->uc->drawmode) {
        int x1 = mouse_x - info->uc->drawsize;
        int y1 = mouse_y - info->uc->drawsize;
        int x2 = mouse_x + info->uc->drawsize;
        int y2 = mouse_y + info->uc->drawsize;

        x1 = vj_perform_clampi(x1, 0, frame->width - 1);
        y1 = vj_perform_clampi(y1, 0, frame->height - 1);
        x2 = vj_perform_clampi(x2, 0, frame->width - 1);
        y2 = vj_perform_clampi(y2, 0, frame->height - 1);

        for(unsigned int j = (unsigned int)x1; j < (unsigned int)x2; j++)
            pri[0][y1 * frame->width + j] = 0xff - pri[0][y1 * frame->width + j];

        for(unsigned int i = (unsigned int)y1; i < (unsigned int)y2; i++) {
            pri[0][i * frame->width + x1] = 0xff - pri[0][i * frame->width + x1];
            pri[0][i * frame->width + x2] = 0xff - pri[0][i * frame->width + x2];
        }

        for(unsigned int j = (unsigned int)x1; j < (unsigned int)x2; j++)
            pri[0][y2 * frame->width + j] = 0xff - pri[0][y2 * frame->width + j];
    }
}

static void vj_perform_finish_render(veejay_t *info,
                                     performer_t *p,
                                     VJFrame *frame,
                                     video_playback_setup *settings)
{
    vj_perform_output_osd_t osd;

    vj_perform_handle_composite_input(info, p, settings);
    vj_perform_output_osd_collect(info, settings, &osd);
    const uint64_t composite_start = vj_perf_now_ns();
    vj_perform_compose_output_frame(info, p, frame, settings, &osd);
    vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_COMPOSITE,
                   composite_start, vj_perf_now_ns());
    vj_perform_apply_mouse_tools(info, p, frame, settings);

    free(osd.owned_text);
}

static  void    vj_perform_render_font( veejay_t *info, video_playback_setup *settings, VJFrame *frame )
{
#ifdef HAVE_FREETYPE
    long long cur_frame = atomic_load_long_long(&settings->current_frame_num);
    int n = vj_font_norender( info->font, cur_frame );
    if( n > 0 )
    {
        if( !frame->ssm )
        {
            chroma_supersample(
                settings->sample_mode,
                frame,
                frame->data );
            vj_perform_set_444(frame);
        }
        vj_font_render( info->font, frame , cur_frame );
    }
#endif
}

static  void    vj_perform_record_frame( veejay_t *info )
{
    if( info->settings->offline_record )
    {
        vj_perform_record_offline_tag_frame(info);
    }

    if( info->seq->active && info->seq->rec_id > 0 ) {
        vj_perform_record_sample_frame(info,info->seq->rec_id, 0);
    }
    else {

        if(info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG && info->settings->tag_record )
            vj_perform_record_tag_frame(info);
        else if (info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE && info->settings->sample_record )
            vj_perform_record_sample_frame(info, info->uc->sample_id,0 );
    }
}

void    vj_perform_record_video_frame(veejay_t *info)
{
    performer_global_t *g = (performer_global_t*) info->performer;
    performer_t *p = g->A;
    if( p->pvar_.enc_active )
        vj_perform_record_frame(info);
}

void vj_perform_reset_transition(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    performer_global_t *g = (performer_global_t*) info->performer;
    performer_t *A = g->A;
    performer_t *B = g->B;

    const int seq_transition =
        info->seq &&
        info->seq->active &&
        settings->transition.seq_bank >= 0 &&
        settings->transition.seq_bank < VJ_SEQUENCE_BANKS &&
        settings->transition.seq_index >= 0 &&
        settings->transition.seq_index < MAX_SEQUENCES;

    settings->transition.shape = -1;
    settings->transition.skip_audio_edge = 1;

    atomic_store_int(&settings->transition.active, 0);
    atomic_store_long_long(&settings->transition.start, 0);
    atomic_store_long_long(&settings->transition.end, 0);

    if (info->audio != NO_AUDIO) {
        atomic_store_int(&A->audio_edge->pending_edge, AUDIO_EDGE_NONE);
        atomic_store_int(&B->audio_edge->pending_edge, AUDIO_EDGE_NONE);
    }

    if (settings->transition.next_type == VJ_PLAYBACK_MODE_SAMPLE &&
        settings->transition.next_id > 0 &&
        !seq_transition)
    {
        sample_b_t *sb = &A->sample_b;
        long long sample_b_pos = atomic_load_long_long(&sb->offset);
        long long start_pos = atomic_load_long_long(&sb->start);

        sample_set_resume_override(
            settings->transition.next_id,
            sample_b_pos + start_pos
        );
    }

    settings->transition.next_id = 0;
    settings->transition.next_type = 0;
    settings->transition.seq_bank = -1;
    settings->transition.seq_index = -1;

    veejay_memset(&A->sample_b, 0, sizeof(sample_b_t));
    veejay_memset(&B->sample_b, 0, sizeof(sample_b_t));
}

static void vj_perform_end_transition(veejay_t *info, int mode, int sample)
{
    video_playback_setup *settings = info->settings;

    if (!settings->transition.ready)
        return;

    int target_mode = vj_seq_type_to_playback_mode(mode);
    int target_id = sample;
    int target_bank = settings->transition.seq_bank;
    int target_slot = settings->transition.seq_index;

    if (!vj_perform_sequence_transition_still_valid(info)) {
#ifdef HAVE_DEBUG_SEQUENCER
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[SEQ] stale completed transition ignored bank=%d slot=%d next=%d",
                   target_bank,
                   target_slot,
                   settings->transition.next_id);
#endif
        vj_perform_reset_transition(info);
        settings->transition.ready = 0;
        return;
    }

    if (info->seq->active &&
        target_bank >= 0 &&
        target_bank < VJ_SEQUENCE_BANKS &&
        target_slot >= 0 &&
        target_slot < MAX_SEQUENCES &&
        info->seq->banks[target_bank].samples[target_slot].sample_id > 0)
    {
        target_mode = vj_seq_type_to_playback_mode(
            info->seq->banks[target_bank].samples[target_slot].type
        );

        target_id = info->seq->banks[target_bank].samples[target_slot].sample_id;
        vj_perform_sequence_set_current(info, target_bank, target_slot);
    }

    vj_perform_reset_transition(info);

    veejay_change_playback_mode(info, target_mode, target_id);

    settings->transition.ready = 0;
}

int vj_perform_transition_sample(veejay_t *info, VJFrame *srcA, VJFrame *srcB)
{
    video_playback_setup *settings = info->settings;
    const int playback_speed =
        atomic_load_int(&settings->current_playback_speed);

    long long cur_frame = atomic_load_long_long(&settings->current_frame_num);

    long long start = atomic_load_long_long(&settings->transition.start);
    long long end = atomic_load_long_long(&settings->transition.end);

    if (playback_speed > 0) {
        settings->transition.timecode =
            (cur_frame - start) /
            (double)(end - start);
    }
    else if (playback_speed < 0) {
        settings->transition.timecode =
            (start - cur_frame) /
            (double)(start - end);
    }

    if (settings->transition.timecode < 0.0 ||
        settings->transition.timecode > 1.0)
    {
        veejay_msg(0,
                   "invalid transition timecode: frame %lld, transition %lld - %lld",
                   cur_frame,
                   start,
                   end);
        return 0;
    }

    if (!srcA->ssm) {
        chroma_supersample(settings->sample_mode, srcA, srcA->data);
        vj_perform_set_444(srcA);
    }

    if (!srcB->ssm) {
        chroma_supersample(settings->sample_mode, srcB, srcB->data);
        vj_perform_set_444(srcB);
    }

    settings->transition.ready = shapewipe_process(
        settings->transition.ptr,
        srcA,
        srcB,
        settings->transition.timecode,
        settings->transition.shape,
        0,
        1,
        1
    );

    vj_perform_end_transition(info,
                              settings->transition.next_type,
                              settings->transition.next_id);

    return 1;
}

static void vj_perform_queue_fx_entry( veejay_t *info, int sample_id, int entry_id, sample_eff_chain *entry, performer_t *p, VJFrame *a, VJFrame *b,const int is_sample )
{
    if(entry->clear) {
        p->frame_buffer[entry_id]->alpha_valid = 0;
        entry->clear = 0;
    }

    if(is_sample) {
        vj_perform_apply_secundary( info, p, sample_id, entry->channel, entry->source_type, entry_id, a, b,
                p->frame_buffer[ entry_id ]->P0,
                p->frame_buffer[ entry_id ]->P1,
                1, &p->frame_buffer[entry_id]->alpha_valid);
    }
    else {
        vj_perform_apply_secundary_tag( info, p, entry->channel, entry->source_type, entry_id, a, b,
                p->frame_buffer[ entry_id ]->P0,
                p->frame_buffer[ entry_id ]->P1,
                0, &p->frame_buffer[entry_id]->alpha_valid);
    }

}

static int vj_perform_chain_self_references_sample(sample_eff_chain **chain,
                                                    int sample_id)
{
    if(!chain || sample_id <= 0)
        return 0;

    for(int i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
        sample_eff_chain *entry = chain[i];
        if(entry && entry->e_flag && entry->effect_id > 0 &&
           entry->source_type == VJ_TAG_TYPE_NONE &&
           entry->channel == sample_id &&
           vje_get_extra_frame(entry->effect_id))
            return 1;
    }
    return 0;
}

static int vj_perform_sample_snapshot_needed(veejay_t *info,
                                              sample_eff_chain **local_chain,
                                              int sample_id)
{
    if(vj_perform_chain_self_references_sample(local_chain, sample_id))
        return 1;
    if(info->global_chain && info->global_chain->enabled &&
       vj_perform_chain_self_references_sample(info->global_chain->fx_chain,
                                               sample_id))
        return 1;
    if(info->multitrack_chain && info->multitrack_chain->enabled &&
       vj_perform_chain_self_references_sample(info->multitrack_chain->fx_chain,
                                               sample_id))
        return 1;
    return 0;
}

static void vj_perform_sample_diag_count_chain(sample_eff_chain **chain,
                                               int *active,
                                               int *extra,
                                               int *secondary)
{
    int active_local = 0;
    int extra_local = 0;
    int secondary_local = 0;

    if(chain) {
        for(int i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
            sample_eff_chain *entry = chain[i];
            if(!entry || !entry->e_flag || entry->effect_id <= 0)
                continue;
            active_local++;
            if(vje_get_extra_frame(entry->effect_id)) {
                extra_local++;
                if(entry->channel > 0)
                    secondary_local++;
            }
        }
    }

    if(active) *active = active_local;
    if(extra) *extra = extra_local;
    if(secondary) *secondary = secondary_local;
}

static void vj_perform_sample_diag_chain(veejay_t *info,
                                         sample_eff_chain **local_chain,
                                         int sample_id,
                                         long long frame_num,
                                         int snapshot_needed)
{
    static _Thread_local uint64_t last_log_ns = 0;
    static _Thread_local int last_sample_id = -1;
    const uint64_t now_ns = vj_perf_now_ns();
    const uint64_t interval_ns = vj_perform_sample_diag_interval_ns();
    int local_active = 0;
    int local_extra = 0;
    int local_secondary = 0;
    int global_active = 0;
    int global_extra = 0;
    int global_secondary = 0;
    int multitrack_active = 0;
    int multitrack_extra = 0;
    int multitrack_secondary = 0;

    if(!vj_perform_sample_diag_enabled())
        return;
    if(last_sample_id == sample_id && last_log_ns != 0 &&
       now_ns - last_log_ns < interval_ns)
        return;

    vj_perform_sample_diag_count_chain(local_chain,
                                       &local_active,
                                       &local_extra,
                                       &local_secondary);
    if(info->global_chain)
        vj_perform_sample_diag_count_chain(info->global_chain->fx_chain,
                                           &global_active,
                                           &global_extra,
                                           &global_secondary);
    if(info->multitrack_chain)
        vj_perform_sample_diag_count_chain(info->multitrack_chain->fx_chain,
                                           &multitrack_active,
                                           &multitrack_extra,
                                           &multitrack_secondary);

    veejay_msg(VEEJAY_MSG_INFO,
               "[PLAYBACK-DIAG][CHAIN] sample=%d frame=%lld local=%d/%d/%d global=%d:%d/%d/%d multitrack=%d:%d/%d/%d snapshot=%d transition=%d",
               sample_id,
               frame_num,
               local_active,
               local_extra,
               local_secondary,
               info->global_chain ? info->global_chain->enabled : 0,
               global_active,
               global_extra,
               global_secondary,
               info->multitrack_chain ? info->multitrack_chain->enabled : 0,
               multitrack_active,
               multitrack_extra,
               multitrack_secondary,
               snapshot_needed,
               atomic_load_int(&info->settings->transition.active) &&
                   atomic_load_int(&info->settings->transition.global_state));

    last_sample_id = sample_id;
    last_log_ns = now_ns;
}

int vj_perform_queue_video_frames(veejay_t *info, VJFrame *frame, VJFrame *frame2, performer_t *p, const int sample_id, const int mode, long frame_num)
{
    sample_eff_chain **fx_chain = NULL;
    int trace = vj_perform_ssm_debug_enabled() && vj_perform_ssm_debug_periodic(frame_num);

    if(trace)
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[PERF-SSM] queue-begin frame=%ld sample=%d mode=%s chain_id=%d out_buf=%d frame1_ssm=%s frame2_ssm=%s primary_ssm=%s",
                   frame_num,
                   sample_id,
                   vj_perform_trace_mode_name(mode),
                   p->chain_id,
                   info->out_buf,
                   frame ? vj_perform_trace_ssm_name(frame->ssm) : "-",
                   frame2 ? vj_perform_trace_ssm_name(frame2->ssm) : "-",
                   vj_perform_trace_ssm_name(p->primary_buffer[0]->ssm));

    p->primary_buffer[0]->ssm = 0;
    vj_perform_source_cache_reset(p);

    if(info->settings->clear_alpha) {
        for(int i = 0; i < PRIMARY_FRAMES; i++)
            p->primary_buffer[i]->alpha_valid = 0;
    }

    for(int i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
        p->frame_buffer[i]->ssm = 0;
        if(info->settings->clear_alpha)
            p->frame_buffer[i]->alpha_valid = 0;
    }

    veejay_memcpy( p->tmp1, frame, sizeof(VJFrame));

    p->tmp1->data[0] = p->primary_buffer[0]->Y;
    p->tmp1->data[1] = p->primary_buffer[0]->Cb;
    p->tmp1->data[2] = p->primary_buffer[0]->Cr;
    p->tmp1->data[3] = p->primary_buffer[0]->alpha;

    int is_sample = (mode == VJ_PLAYBACK_MODE_SAMPLE);
    const uint64_t decode_start = vj_perf_now_ns();

    if(mode != VJ_PLAYBACK_MODE_TAG ) {
        vj_perform_plain_fill_buffer(info,p, p->tmp1, sample_id,mode, frame_num);
        p->primary_buffer[0]->ssm = p->tmp1->ssm;
        if(trace)
            vj_perform_trace_frame_state("queue-primary-filled", sample_id, mode, -1, -1, p->tmp1, p->primary_buffer[0]);
        if( is_sample )
            fx_chain = sample_get_effect_chain( sample_id );
    }
    else {
        vj_perform_tag_fill_buffer(info, p, p->tmp1, sample_id);
        p->primary_buffer[0]->ssm = p->tmp1->ssm;
        if(trace)
            vj_perform_trace_frame_state("queue-primary-filled", sample_id, mode, -1, -1, p->tmp1, p->primary_buffer[0]);
        fx_chain = vj_tag_get_effect_chain( sample_id );
    }
    vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_DECODE,
                   decode_start, vj_perf_now_ns());

    const int sample_snapshot_needed =
        is_sample && vj_perform_sample_snapshot_needed(info,
                                                       fx_chain,
                                                       sample_id);
    if(is_sample)
        vj_perform_sample_diag_chain(info,
                                     fx_chain,
                                     sample_id,
                                     frame_num,
                                     sample_snapshot_needed);

    if(sample_snapshot_needed) {
        const uint64_t snapshot_start = vj_perf_now_ns();
        vj_perform_sample_source_cache_store(p, sample_id, p->tmp1, p->primary_buffer[0]->alpha_valid);
        vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_SAMPLE_SNAPSHOT,
                       snapshot_start, vj_perf_now_ns());
    }

    if( fx_chain != NULL )
    {
        veejay_memcpy( p->tmp2, frame2, sizeof(VJFrame));

        if( info->uc->take_bg && p->chain_id == 0 ) {
            vjert_update( fx_chain, p->tmp1 );
        }

        for( int c = 0; c < SAMPLE_MAX_EFFECTS; c ++ ) {
            sample_eff_chain *entry = fx_chain[c];
            if( entry->e_flag == 0 || entry->effect_id <= 0 )
                continue;

            if( vje_get_extra_frame( entry->effect_id ) ) {
                p->tmp2->data[0] = p->frame_buffer[c]->Y;
                p->tmp2->data[1] = p->frame_buffer[c]->Cb;
                p->tmp2->data[2] = p->frame_buffer[c]->Cr;
                p->tmp2->data[3] = p->frame_buffer[c]->alpha;
                if(trace)
                    vj_perform_trace_chain_entry("queue-secondary-before",
                                                 frame_num,
                                                 sample_id,
                                                 mode,
                                                 c,
                                                 entry,
                                                 vje_get_subformat(entry->effect_id),
                                                 1,
                                                 p->tmp1,
                                                 p->tmp2,
                                                 entry->source_type,
                                                 entry->channel,
                                                 entry->is_rendering);
                vj_perform_queue_fx_entry( info, sample_id, c, entry, p, p->tmp1, p->tmp2, is_sample );
                p->frame_buffer[c]->ssm = p->tmp2->ssm;
                if(trace)
                    vj_perform_trace_chain_entry("queue-secondary-after",
                                                 frame_num,
                                                 sample_id,
                                                 mode,
                                                 c,
                                                 entry,
                                                 vje_get_subformat(entry->effect_id),
                                                 1,
                                                 p->tmp1,
                                                 p->tmp2,
                                                 entry->source_type,
                                                 entry->channel,
                                                 entry->is_rendering);
            }
        }
    }

    if( info->uc->take_bg == 1 ) {
        info->uc->take_bg = 0;
    }

    if(trace)
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[PERF-SSM] queue-end frame=%ld sample=%d mode=%s primary_ssm=%s tmp1_ssm=%s out_buf=%d",
                   frame_num,
                   sample_id,
                   vj_perform_trace_mode_name(mode),
                   vj_perform_trace_ssm_name(p->primary_buffer[0]->ssm),
                   vj_perform_trace_ssm_name(p->tmp1->ssm),
                   info->out_buf);

    return 1;
}

void vj_perform_render_video_frames(veejay_t *info, performer_t *p, vjp_kf *effect_info, const int sample_id, const int source_type, VJFrame *a, VJFrame *b, VJFrameInfo *topinfo, vjp_kf *setup)
{
    video_playback_setup *settings = info->settings;
    performer_global_t *g = (performer_global_t*) info->performer;

    int is444 = 0;
    int safe_ff = p->pvar_.follow_fade;
    int safe_fv = p->pvar_.fade_value;

    veejay_memset( &(p->pvar_), 0, sizeof(varcache_t));

    p->pvar_.follow_fade = safe_ff;
    p->pvar_.fade_value = safe_fv;
    p->pvar_.fade_entry = -1;

    int cur_out = info->out_buf;

    long long cur_frame;
    if(source_type == VJ_PLAYBACK_MODE_PLAIN)
        cur_frame = (a && a->frame_num >= 0) ?
                    a->frame_num :
                    atomic_load_long_long(&settings->master_frame_num);
    else
        cur_frame = vj_perform_transport_frame(info);
    long long max_frame = atomic_load_long_long(&settings->max_frame_num);
    long long min_frame = atomic_load_long_long(&settings->min_frame_num);

    topinfo->timecode = cur_frame;
    vj_perform_frame_from_ssm(a, p->primary_buffer[0]->ssm);
    vj_perform_set_422(b);
    a->timecode = cur_frame / (double)(max_frame - min_frame);

    a->data[0] = p->primary_buffer[0]->Y;
    a->data[1] = p->primary_buffer[0]->Cb;
    a->data[2] = p->primary_buffer[0]->Cr;
    a->data[3] = p->primary_buffer[0]->alpha;

    int trace = vj_perform_ssm_debug_enabled() && vj_perform_ssm_debug_periodic(cur_frame);
    if(trace)
    {
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[PERF-SSM] render-begin frame=%lld sample=%d mode=%s chain_id=%d cur_out=%d primary_ssm=%s a_ssm=%s b_ssm=%s aY=%p bY=%p",
                   cur_frame,
                   sample_id,
                   vj_perform_trace_mode_name(source_type),
                   p->chain_id,
                   cur_out,
                   vj_perform_trace_ssm_name(p->primary_buffer[0]->ssm),
                   vj_perform_trace_ssm_name(a->ssm),
                   vj_perform_trace_ssm_name(b->ssm),
                   (void *)a->data[0],
                   (void *)b->data[0]);
        vj_perform_trace_frame_state("render-primary", sample_id, source_type, -1, -1, a, p->primary_buffer[0]);
    }

    if(source_type == VJ_PLAYBACK_MODE_TAG &&
       p->stream_source_cache_valid &&
       p->stream_source_cache_id == sample_id)
        vj_perform_cache_put_frame(p, sample_id, source_type, p->stream_source_cache);
    else if(source_type == VJ_PLAYBACK_MODE_SAMPLE &&
            p->sample_source_cache_valid &&
            p->sample_source_cache_id == sample_id)
        vj_perform_cache_put_frame(p, sample_id, source_type, p->sample_source_cache);
    else
        vj_perform_cache_put_frame(p, sample_id, source_type, p->primary_buffer[0]);

    switch (source_type)
    {
        case VJ_PLAYBACK_MODE_SAMPLE:

            sample_var( sample_id,
                        &(p->pvar_.type),
                        &(p->pvar_.fader_active),
                        &(p->pvar_.fx_status),
                        &(p->pvar_.enc_active),
                        &(p->pvar_.active),
                        &(p->pvar_.fade_method),
                        &(p->pvar_.fade_entry),
                        &(p->pvar_.fade_alpha));

            if( (info->seq->active && info->seq->rec_id) || info->settings->offline_record )
                p->pvar_.enc_active = 1;

            if(trace)
                veejay_msg(VEEJAY_MSG_DEBUG,
                           "[PERF-SSM] render-sample-state frame=%lld sample=%d fx_status=%d global=%d fader=%d fade_entry=%d fade_alpha=%d primary_ssm=%s",
                           cur_frame,
                           sample_id,
                           p->pvar_.fx_status,
                           info->global_chain ? info->global_chain->enabled : 0,
                           p->pvar_.fader_active,
                           p->pvar_.fade_entry,
                           p->pvar_.fade_alpha,
                           vj_perform_trace_ssm_name(a->ssm));

            sample_eff_chain **beat_local_chain = sample_get_effect_chain(sample_id);

            if(info->global_chain && info->global_chain->enabled)
                vj_perform_global_chain_sync(info, info->global_chain, sample_id, source_type);

#ifdef HAVE_JACK
            vj_perform_audio_beat_apply_render_chains(
                info,
                sample_id,
                source_type,
                p->chain_id,
                beat_local_chain,
                p->pvar_.fx_status);
#endif

            sample_info *si = sample_get(sample_id);
            if(si) {
                if( info->global_chain->enabled == 1) {
                    if(p->pvar_.fx_status) vj_perform_sample_complete_buffers(info,p, effect_info, &is444, a, b, sample_id, source_type,setup, si->effect_chain, si);
                    vj_perform_global_chain_sync(info, info->global_chain, sample_id, source_type);
                    vj_perform_sample_complete_buffers(info,p, effect_info, &is444, a, b, sample_id, source_type, setup,info->global_chain->fx_chain, si);
                } else if(info->global_chain->enabled == 2) {
                    vj_perform_global_chain_sync(info, info->global_chain, sample_id, source_type);
                    vj_perform_sample_complete_buffers(info,p, effect_info, &is444, a, b, sample_id, source_type, setup,info->global_chain->fx_chain, si);
                    if(p->pvar_.fx_status) vj_perform_sample_complete_buffers(info,p, effect_info, &is444, a, b, sample_id, source_type,setup, si->effect_chain, si);
                } else {
                    if(p->pvar_.fx_status) vj_perform_sample_complete_buffers(info,p, effect_info, &is444, a, b, sample_id, source_type,setup, si->effect_chain, si);
                }
            }

            vj_perform_finish_chain(info, p, a, sample_id, source_type);

            vj_perform_multitrack_transition_tick(info);
            vj_perform_multitrack_render(info, p, effect_info, &is444,
                                         a, b, sample_id, source_type, setup);

            break;

        case VJ_PLAYBACK_MODE_PLAIN:

            if( info->settings->offline_record )
                p->pvar_.enc_active = 1;

            vj_perform_multitrack_transition_tick(info);
            vj_perform_multitrack_render(info, p, effect_info, &is444,
                                         a, b, sample_id, source_type, setup);
            break;
        case VJ_PLAYBACK_MODE_TAG:

            vj_tag_var( sample_id,
                        &(p->pvar_.type),
                        &(p->pvar_.fader_active),
                        &(p->pvar_.fx_status),
                        &(p->pvar_.enc_active),
                        &(p->pvar_.active),
                        &(p->pvar_.fade_method),
                        &(p->pvar_.fade_entry),
                        &(p->pvar_.fade_alpha));

            if( (info->seq->active && info->seq->rec_id) || info->settings->offline_record )
                p->pvar_.enc_active = 1;

            if(trace)
                veejay_msg(VEEJAY_MSG_DEBUG,
                           "[PERF-SSM] render-tag-state frame=%lld tag=%d fx_status=%d global=%d fader=%d fade_entry=%d fade_alpha=%d primary_ssm=%s",
                           cur_frame,
                           sample_id,
                           p->pvar_.fx_status,
                           info->global_chain ? info->global_chain->enabled : 0,
                           p->pvar_.fader_active,
                           p->pvar_.fade_entry,
                           p->pvar_.fade_alpha,
                           vj_perform_trace_ssm_name(a->ssm));

            sample_eff_chain **beat_tag_chain = vj_tag_get_effect_chain(sample_id);

            if(info->global_chain && info->global_chain->enabled)
                vj_perform_global_chain_sync(info, info->global_chain, sample_id, source_type);

#ifdef HAVE_JACK
            vj_perform_audio_beat_apply_render_chains(
                info,
                sample_id,
                source_type,
                p->chain_id,
                beat_tag_chain,
                p->pvar_.fx_status);
#endif

            vj_tag *tag = vj_tag_get( sample_id );
            if(tag) {
                if( info->global_chain->enabled == 1) {
                    if(p->pvar_.fx_status ) vj_perform_tag_complete_buffers(info,p, effect_info, &is444, a, b, sample_id, source_type, setup,tag->effect_chain, tag);
                    vj_perform_global_chain_sync(info, info->global_chain, sample_id, source_type);
                    vj_perform_tag_complete_buffers(info,p, effect_info, &is444, a, b, sample_id, source_type, setup,info->global_chain->fx_chain, tag);

                } else if(info->global_chain->enabled == 2) {
                    vj_perform_global_chain_sync(info, info->global_chain, sample_id, source_type);
                    vj_perform_tag_complete_buffers(info,p, effect_info, &is444, a, b, sample_id, source_type, setup,info->global_chain->fx_chain, tag);
                    if(p->pvar_.fx_status ) vj_perform_tag_complete_buffers(info,p, effect_info, &is444, a, b, sample_id, source_type, setup,tag->effect_chain, tag);
                } else {
                    if(p->pvar_.fx_status ) vj_perform_tag_complete_buffers(info,p, effect_info, &is444, a, b, sample_id, source_type, setup,tag->effect_chain, tag);
                }
            }

            vj_perform_finish_chain(info, p, a, sample_id, source_type);

            vj_perform_multitrack_transition_tick(info);
            vj_perform_multitrack_render(info, p, effect_info, &is444,
                                         a, b, sample_id, source_type, setup);

            break;
        default:
            break;
    }

    if(trace)
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[PERF-SSM] render-end frame=%lld sample=%d mode=%s a_ssm=%s primary_ssm=%s is444_hint=%d out_buf_before_restore=%d cur_out=%d",
                   cur_frame,
                   sample_id,
                   vj_perform_trace_mode_name(source_type),
                   vj_perform_trace_ssm_name(a->ssm),
                   vj_perform_trace_ssm_name(p->primary_buffer[0]->ssm),
                   is444,
                   info->out_buf,
                   cur_out);

    info->out_buf = cur_out;

    if( info->settings->feedback && info->settings->feedback_stage == 1 )
    {
        int idx = info->out_buf;
        uint8_t *dst[4] = {
            p->primary_buffer[idx]->Y,
            p->primary_buffer[idx]->Cb,
            p->primary_buffer[idx]->Cr,
            p->primary_buffer[idx]->alpha };

        vj_perform_copy3( dst,g->feedback_buffer, a->len, a->uv_len, a->stride[3] * a->height  );

        info->settings->feedback_stage = 2;
    }
}
#define FP_S    14
#define FP_M    (1 << FP_S)
#define FP_HALF (1 << (FP_S - 1))

static void vj_perform_color_vibrancy(uint8_t *U, uint8_t *V, const int len, int vib)
{
    const float gain = 0.50f + ((float)vib / 255.0f) * 1.30f;
    const int32_t gain_fp = (int32_t)(gain * FP_M);


    const int32_t diff = (gain_fp > FP_M) ? (gain_fp - FP_M) : (FP_M - gain_fp);
    if (diff < 164) return;

    uint8_t *restrict pu = U;
    uint8_t *restrict pv = V;

    for (int i = 0; i < len; i++)
    {
        int u = pu[i] - 128;
        int v = pv[i] - 128;

        u = (u * gain_fp + FP_HALF) >> FP_S;
        v = (v * gain_fp + FP_HALF) >> FP_S;

        pu[i] = (uint8_t)(u + 128);
        pv[i] = (uint8_t)(v + 128);
    }
}


#ifndef VJ_AUDIO_BEAT_ACTION_BREAK_BEAT
#define VJ_AUDIO_BEAT_ACTION_BREAK_BEAT 4
#endif

static inline int vj_scene_q15_from_255(double v)
{
    if(v <= 0.0)
        return 0;
    if(v >= 255.0)
        return 32767;
    return (int)((v * (32767.0 / 255.0)) + 0.5);
}

static inline int vj_perform_breakbeat_scene_active(video_playback_setup *settings)
{
#ifdef HAVE_JACK
    if(!settings)
        return 0;

    if(!atomic_load_int(&settings->audio_beat.enabled))
        return 0;

    {
        int action = vj_audio_beat_get_action(&settings->audio_beat);
        return action == VJ_AUDIO_BEAT_ACTION_BREAK_BEAT ||
               action == VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX;
    }
#else
    (void)settings;
    return 0;
#endif
}

static void vj_perform_scene_detect_idle(video_playback_setup *settings)
{
    vj_scene_detect_t *sd;

    if(!settings)
        return;

    sd = &settings->scene_detect;
    sd->prev_ready = 0;
    atomic_store_int(&sd->valid, 0);
    atomic_store_int(&sd->hard_cut, 0);
    atomic_store_int(&sd->cut_score_q15, 0);
    atomic_store_int(&sd->diff_q15, 0);
    atomic_store_int(&sd->scene_age_frames, 0);
    atomic_store_long_long(&sd->last_cut_frame, -1);
}

static void vj_perform_scene_detect_frame(video_playback_setup *settings, VJFrame *frame, long long frame_num)
{
    vj_scene_detect_t *sd;
    const uint8_t *Y;
    uint8_t cur[VJ_SCENE_ANALYSIS_MAX_PIXELS];
    int w;
    int h;
    int len;
    int aw;
    int ah;
    int count;
    int stride;
    double sum = 0.0;

    if(!settings || !frame || !frame->data[0] || frame->width <= 0 || frame->height <= 0 || frame->len <= 0)
        return;

    if(!vj_perform_breakbeat_scene_active(settings))
    {
        vj_perform_scene_detect_idle(settings);
        return;
    }

    sd = &settings->scene_detect;
    Y = frame->data[0];
    w = frame->width;
    h = frame->height;
    len = frame->len;
    stride = (frame->stride[0] > 0 && frame->stride[0] * h <= len) ? frame->stride[0] : w;

    if(w >= h)
    {
        aw = VJ_SCENE_ANALYSIS_MAX_SIDE;
        ah = (h * VJ_SCENE_ANALYSIS_MAX_SIDE + (w / 2)) / w;
    }
    else
    {
        ah = VJ_SCENE_ANALYSIS_MAX_SIDE;
        aw = (w * VJ_SCENE_ANALYSIS_MAX_SIDE + (h / 2)) / h;
    }

    if(aw < 8)
        aw = 8;
    else if(aw > VJ_SCENE_ANALYSIS_MAX_SIDE)
        aw = VJ_SCENE_ANALYSIS_MAX_SIDE;

    if(ah < 8)
        ah = 8;
    else if(ah > VJ_SCENE_ANALYSIS_MAX_SIDE)
        ah = VJ_SCENE_ANALYSIS_MAX_SIDE;

    count = aw * ah;
    if(count > VJ_SCENE_ANALYSIS_MAX_PIXELS)
        count = VJ_SCENE_ANALYSIS_MAX_PIXELS;

    for(int y = 0; y < ah; y++)
    {
        int sy = ((y * 2 + 1) * h) / (ah * 2);
        if(sy >= h)
            sy = h - 1;

        for(int x = 0; x < aw; x++)
        {
            int sx = ((x * 2 + 1) * w) / (aw * 2);
            int idx;
            uint8_t v;

            if(sx >= w)
                sx = w - 1;

            idx = sy * stride + sx;
            if(idx < 0)
                idx = 0;
            else if(idx >= len)
                idx = len - 1;

            v = Y[idx];
            cur[(y * aw) + x] = v;
            sum += (double)v;
        }
    }

    if(sd->prev_ready &&
       atomic_load_int(&sd->analysis_w) == aw &&
       atomic_load_int(&sd->analysis_h) == ah)
    {
        double diff_sum = 0.0;
        double prev_sum = 0.0;
        double mean;
        double prev_mean;
        double mean_delta;
        double diff;
        double texture_diff;
        double ema;
        double var;
        double sigma;
        double floor_v;
        double threshold;
        double score_norm;
        int age;
        int hard_cut;
        int scene_id;
        int score_q15;

        for(int i = 0; i < count; i++)
        {
            int d = (int)cur[i] - (int)sd->prev[i];
            if(d < 0)
                d = -d;
            diff_sum += (double)d;
            prev_sum += (double)sd->prev[i];
        }

        mean = sum / (double)count;
        prev_mean = prev_sum / (double)count;
        mean_delta = mean >= prev_mean ? mean - prev_mean : prev_mean - mean;
        diff = diff_sum / (double)count;
        texture_diff = diff - (mean_delta * 0.62);
        if(texture_diff < 0.0)
            texture_diff = 0.0;

        ema = sd->diff_ema;
        var = sd->diff_var;
        if(ema <= 0.001)
        {
            ema = texture_diff;
            var = 16.0;
        }

        if(var < 4.0)
            var = 4.0;

        sigma = sqrt(var);
        floor_v = ema * 1.35 + 2.0;
        threshold = ema + sigma * 4.20 + 4.0;
        if(threshold < 14.0)
            threshold = 14.0;
        if(threshold < floor_v + 6.0)
            threshold = floor_v + 6.0;

        age = atomic_load_int(&sd->scene_age_frames);
        scene_id = atomic_load_int(&sd->scene_id);
        if(scene_id <= 0)
            scene_id = 1;

        hard_cut = age >= 2 &&
                   diff >= 16.0 &&
                   texture_diff > threshold &&
                   texture_diff > ema * 1.42;

        if(texture_diff <= floor_v)
            score_norm = 0.0;
        else
            score_norm = (texture_diff - floor_v) / (threshold - floor_v);

        if(score_norm < 0.0)
            score_norm = 0.0;
        else if(score_norm > 1.0)
            score_norm = 1.0;

        score_q15 = (int)(score_norm * 32767.0 + 0.5);

        if(hard_cut)
        {
            scene_id++;
            age = 0;
            score_q15 = 32767;
            atomic_store_long_long(&sd->last_cut_frame, frame_num);
        }
        else
        {
            age++;
            if(age < 0)
                age = 0;
        }

        {
            double alpha = hard_cut ? 0.012 : 0.035;
            double d = texture_diff - ema;
            ema += alpha * d;
            var = (1.0 - alpha) * (var + alpha * d * d);
            if(var < 4.0)
                var = 4.0;
        }

        sd->diff_ema = ema;
        sd->diff_var = var;
        sd->mean_ema = sd->mean_ema <= 0.001 ? mean : (sd->mean_ema * 0.96 + mean * 0.04);

        atomic_store_int(&sd->scene_id, scene_id);
        atomic_store_int(&sd->scene_age_frames, age);
        atomic_store_int(&sd->hard_cut, hard_cut);
        atomic_store_int(&sd->cut_score_q15, score_q15);
        atomic_store_int(&sd->diff_q15, vj_scene_q15_from_255(texture_diff));
        atomic_store_int(&sd->mean_q15, vj_scene_q15_from_255(mean));
    }
    else
    {
        int scene_id = atomic_load_int(&sd->scene_id);
        if(scene_id <= 0)
            scene_id = 1;

        sd->diff_ema = 0.0;
        sd->diff_var = 16.0;
        sd->mean_ema = sum / (double)count;

        atomic_store_int(&sd->scene_id, scene_id);
        atomic_store_int(&sd->scene_age_frames, 0);
        atomic_store_int(&sd->hard_cut, 0);
        atomic_store_int(&sd->cut_score_q15, 0);
        atomic_store_int(&sd->diff_q15, 0);
        atomic_store_int(&sd->mean_q15, vj_scene_q15_from_255(sd->mean_ema));
        atomic_store_long_long(&sd->last_cut_frame, -1);
    }

    veejay_memcpy(sd->prev, cur, (size_t)count);
    sd->prev_ready = 1;
    atomic_store_int(&sd->analysis_w, aw);
    atomic_store_int(&sd->analysis_h, ah);
    atomic_store_long_long(&sd->frame, frame_num);
    atomic_store_int(&sd->valid, 1);
}


#ifdef HAVE_JACK
#endif

int vj_perform_queue_video_frame(veejay_t *info, VJFrame *dst)
{
    performer_global_t *g = (performer_global_t*) info->performer;
    video_playback_setup *settings = info->settings;
    performer_t *p = g->A;

    if(vj_perform_output_hold_replay(info, p, dst)) {
        if(vj_perform_record_presented_video_frame(info, dst))
            vj_perform_record_video_frame(info);
        vj_perform_source_hold_tick(info);
        return 1;
    }

#ifdef HAVE_JACK
    {
        static int ab_queue_seq = 0;
        int ab_mode = info->uc ? info->uc->playback_mode : -1;

        if(vj_perform_audio_beat_playmode_has_fx_chain(ab_mode))
        {
            ab_queue_seq++;


        }
    }
#endif



    const uint64_t source_start = vj_perf_now_ns();
    vj_perform_sample_tick_reset(g);

    /*
     * current_frame_num is the transport/audio producer cursor.  With JACK it
     * is allowed to move in 0/2 steps as the audio producer waits for ring
     * buffer space; that is queue bookkeeping, not a video presentation
     * cadence.  The video producer derives its source request from
     * master_frame_num and publishes the resolved media frame in
     * dst->frame_num.  Honor that request for PLAIN playback so JACK period
     * quantisation cannot turn into repeated/skipped decoded frames.
     *
     * SAMPLE playback presents the cursor's moves from the sample clock
     * (vj_sclock_present), one per master tick, so loop modes, speed, frame
     * duplication and sequences keep the path the audio producer walks.
     * TAG takes its cursor from the same clock: a stream's picture comes
     * from its source, the cursor drives the stream's FX timeline.
     */
    long long cur_frame;
    long long render_frame;
    vj_sclock.presenting = 0;
    if(info->uc && (info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE ||
                    info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG)) {
        cur_frame = vj_sclock_present(info,
                                      atomic_load_long_long(&info->settings->current_frame_num));
        render_frame = cur_frame;
    }
    else {
        vj_sclock.valid = 0;
        vj_audio_mux_note_transport(info);
        cur_frame = atomic_load_long_long(&info->settings->current_frame_num);
        render_frame = cur_frame;
        if(info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_PLAIN)
            render_frame = (dst && dst->frame_num >= 0) ?
                           dst->frame_num :
                           atomic_load_long_long(&info->settings->master_frame_num);
    }
    int trace = vj_perform_ssm_debug_enabled() && vj_perform_ssm_debug_periodic(render_frame);

    if(info->uc && (info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE ||
                    info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG))
        atomic_store_long_long(&settings->fx_frame_num,
                               vj_perform_fx_transport_tick(info, info->uc->sample_id,
                                                            info->uc->playback_mode, cur_frame));
    else
        atomic_store_long_long(&settings->fx_frame_num, render_frame);

    if(trace)
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[PERF-SSM] frame-begin frame=%lld sample=%d mode=%s dst=%p dst_ssm=%s effect1=%p/%s effect2=%p/%s out_buf=%d",
                   render_frame,
                   info->uc ? info->uc->sample_id : -1,
                   info->uc ? vj_perform_trace_mode_name(info->uc->playback_mode) : "-",
                   (void *)dst,
                   dst ? vj_perform_trace_ssm_name(dst->ssm) : "-",
                   (void *)info->effect_frame1,
                   info->effect_frame1 ? vj_perform_trace_ssm_name(info->effect_frame1->ssm) : "-",
                   (void *)info->effect_frame2,
                   info->effect_frame2 ? vj_perform_trace_ssm_name(info->effect_frame2->ssm) : "-",
                   info->out_buf);

    vj_perform_queue_video_frames( info, info->effect_frame1, info->effect_frame2, g->A, info->uc->sample_id, info->uc->playback_mode, render_frame);

    if(info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_PLAIN)
        info->effect_frame1->frame_num = render_frame;

    int transition_enabled = atomic_load_int(&settings->transition.active) && atomic_load_int(&settings->transition.global_state);
    if (transition_enabled && !vj_perform_sequence_transition_still_valid(info)) {
#ifdef HAVE_DEBUG_SEQUENCER
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[SEQ] stale render transition dropped bank=%d slot=%d next=%d",
                   settings->transition.seq_bank,
                   settings->transition.seq_index,
                   settings->transition.next_id);
#endif
        vj_perform_reset_transition(info);
        transition_enabled = 0;
    }

    if (transition_enabled) {
        long long start = atomic_load_long_long(&settings->transition.start);
        long long end = atomic_load_long_long(&settings->transition.end);

        if (cur_frame < start || cur_frame > end)
            transition_enabled = 0;
    }

    if(transition_enabled) {
        sample_b_t *sb = &p->sample_b;
        long long sample_position = atomic_load_long_long(&sb->offset);
        long long start = atomic_load_long_long(&sb->start);

        sample_position += start;

        vj_perform_fx_transport_tick(info, info->settings->transition.next_id,
                                     info->settings->transition.next_type, sample_position);

        vj_perform_queue_video_frames( info,info->effect_frame3, info->effect_frame4, g->B, info->settings->transition.next_id, info->settings->transition.next_type, sample_position );
    }

    vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_SOURCE,
                   source_start, vj_perf_now_ns());

    const uint64_t fx_start = vj_perf_now_ns();
    if(!transition_enabled) {
        vj_perform_render_video_frames(info, g->A, info->effect_info, info->uc->sample_id, info->uc->playback_mode, info->effect_frame1, info->effect_frame2, info->effect_frame_info, info->effect_info );
        vj_perform_try_sequence(info);
        vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_FX,
                       fx_start, vj_perf_now_ns());
    }
    else
    {
        vj_perform_render_video_frames(info, g->A, info->effect_info, info->uc->sample_id, info->uc->playback_mode, info->effect_frame1, info->effect_frame2, info->effect_frame_info, info->effect_info );
        vj_perform_render_video_frames(info, g->B, info->effect_info2, info->settings->transition.next_id, info->settings->transition.next_type,
                info->effect_frame3, info->effect_frame4, info->effect_frame_info2, info->effect_info2 );
        vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_FX,
                       fx_start, vj_perf_now_ns());
        const uint64_t transition_start = vj_perf_now_ns();
        vj_perform_transition_sample( info, info->effect_frame1, info->effect_frame3 );
        vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_TRANSITION,
                       transition_start, vj_perf_now_ns());
    }

    const uint64_t osd_start = vj_perf_now_ns();
    vj_perform_scene_detect_frame(settings, info->effect_frame1, render_frame);
    vj_geometry_process(info->effect_frame1->data[0],
                        info->effect_frame1->width,
                        info->effect_frame1->height,
                        info->effect_frame1->stride[0] > 0 ? info->effect_frame1->stride[0] : info->effect_frame1->width);

    vj_perform_render_font( info, settings, info->effect_frame1);

    if(!settings->composite)
        vj_perform_render_osd( info, settings, info->effect_frame1 );
    vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_OSD,
                   osd_start, vj_perf_now_ns());

    const uint64_t preview_start = vj_perf_now_ns();
    vj_perform_capture_pre_projection_preview(info, info->effect_frame1);
    vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_PREVIEW_SNAPSHOT,
                   preview_start, vj_perf_now_ns());
    vj_perform_finish_render( info, g->A, info->effect_frame1, settings );

    if(trace)
        vj_perform_trace_frame_state("frame-after-finish-render",
                                     info->uc ? info->uc->sample_id : -1,
                                     info->uc ? info->uc->playback_mode : -1,
                                     -1,
                                     -1,
                                     info->effect_frame1,
                                     g->A->primary_buffer[0]);

    if( info->effect_frame1->ssm == 1 )
    {
        if(trace)
            veejay_msg(VEEJAY_MSG_DEBUG,
                       "[PERF-SSM] final-downsample-before frame=%lld effect1_y=%p uv_len=%d stride_uv=%d primary_holder_ssm=%s",
                       render_frame,
                       (void *)info->effect_frame1->data[0],
                       info->effect_frame1->uv_len,
                       info->effect_frame1->stride[1],
                       vj_perform_trace_ssm_name(g->A->primary_buffer[0]->ssm));
        chroma_subsample(settings->sample_mode,info->effect_frame1,info->effect_frame1->data);
        vj_perform_set_422(info->effect_frame1);
        vj_perform_set_422(info->effect_frame2);
        vj_perform_set_422(info->effect_frame3);
        vj_perform_set_422(info->effect_frame4);
        if(trace)
            veejay_msg(VEEJAY_MSG_DEBUG,
                       "[PERF-SSM] final-downsample-after frame=%lld effect1_y=%p uv_len=%d stride_uv=%d effect1_ssm=%s",
                       render_frame,
                       (void *)info->effect_frame1->data[0],
                       info->effect_frame1->uv_len,
                       info->effect_frame1->stride[1],
                       vj_perform_trace_ssm_name(info->effect_frame1->ssm));
    }

    g->A->primary_buffer[0]->ssm = info->effect_frame1->ssm;

    int col_vib = atomic_load_int(&settings->color_vibrance);
    vj_perform_color_vibrancy(info->effect_frame1->data[1], info->effect_frame1->data[2],info->effect_frame1->uv_len, col_vib);


    if(dst->len != info->effect_frame1->len || dst->uv_len != info->effect_frame1->uv_len) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[PERF] output queue frame size mismatch: src=%dx%d len=%d uv=%d ssm=%s dst=%dx%d len=%d uv=%d ssm=%s; frame dropped",
                   info->effect_frame1->width,
                   info->effect_frame1->height,
                   info->effect_frame1->len,
                   info->effect_frame1->uv_len,
                   vj_perform_trace_ssm_name(info->effect_frame1->ssm),
                   dst->width,
                   dst->height,
                   dst->len,
                   dst->uv_len,
                   vj_perform_trace_ssm_name(dst->ssm));
        return 0;
    }

    int strides[4] = {info->effect_frame1->len, info->effect_frame1->uv_len,info->effect_frame1->uv_len,0};
    uint8_t *input[4] = { info->effect_frame1->data[0], info->effect_frame1->data[1], info->effect_frame1->data[2], NULL };

    if(trace)
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[PERF-SSM] output-copy frame=%lld src_y=%p dst_y=%p src_ssm=%s dst_ssm=%s y_len=%d uv_len=%d out_buf=%d",
                   render_frame,
                   (void *)input[0],
                   dst ? (void *)dst->data[0] : NULL,
                   vj_perform_trace_ssm_name(info->effect_frame1->ssm),
                   dst ? vj_perform_trace_ssm_name(dst->ssm) : "-",
                   info->effect_frame1->len,
                   info->effect_frame1->uv_len,
                   info->out_buf);

    const uint64_t queue_copy_start = vj_perf_now_ns();
    vj_frame_copy( input, dst->data, strides );
    vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_QUEUE_COPY,
                   queue_copy_start, vj_perf_now_ns());

    if(info->uc && (info->uc->playback_mode == VJ_PLAYBACK_MODE_PLAIN || vj_sclock.presenting))
        dst->frame_num = render_frame;

    vj_perform_output_hold_update(info, p, dst);

    if(trace)
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[PERF-SSM] frame-end frame=%lld sample=%d mode=%s dst_y=%p dst_ssm=%s primary_holder_ssm=%s",
                   render_frame,
                   info->uc ? info->uc->sample_id : -1,
                   info->uc ? vj_perform_trace_mode_name(info->uc->playback_mode) : "-",
                   dst ? (void *)dst->data[0] : NULL,
                   dst ? vj_perform_trace_ssm_name(dst->ssm) : "-",
                   vj_perform_trace_ssm_name(g->A->primary_buffer[0]->ssm));

    if(vj_perform_record_presented_video_frame(info, dst)) {
        /* the frame rendered above: the cursor may have moved on since */
        atomic_store_long_long(&info->recording->video.source_frame, render_frame);
        vj_perform_record_video_frame(info);
    }

    vj_perform_source_hold_tick(info);

    return 1;
}

static int vj_perform_random_loop_ticks(veejay_t *info, int sample_id)
{
    int ticks = sample_get_frame_length(sample_id);

    if (ticks < 1) {
        int start = 0;
        int end = 0;
        int loop = 0;
        int speed = 0;

        if (sample_get_short_info(sample_id, &start, &end, &loop, &speed) == 0) {
            int span = 1 + abs(end - start);
            int abs_speed = abs(speed);

            if (abs_speed < 1)
                abs_speed = 1;

            ticks = span / abs_speed;

            if (ticks < 1)
                ticks = 1;

            int sfd = sample_get_framedup(sample_id);
            if (sfd > 1)
                ticks *= sfd;

            if (loop == 2)
                ticks *= 2;
        }
    }

    return ticks < 1 ? 1 : ticks;
}


static int vj_perform_pingpong_turn_needs_reanchor(veejay_t *info)
{
#ifdef HAVE_JACK
    if (info->audio != AUDIO_PLAY)
        return 0;

    video_playback_setup *settings = info->settings;

    if (!vj_audio_sync_is_enabled(&settings->audio_sync))
        return 0;

    const int sync_mode = atomic_load_int(&settings->audio_sync.mode);

    return vj_audio_sync_mode_is_control_only(sync_mode) ||
           vj_audio_sync_mode_is_tempo_follow(sync_mode) ||
           vj_audio_sync_mode_uses_transport_driven_playback(sync_mode);
#else
    (void)info;
    return 0;
#endif
}

static void vj_perform_set_pingpong_turn_speed(veejay_t *info, int new_speed)
{
    video_playback_setup *settings = info->settings;

    if (vj_perform_pingpong_turn_needs_reanchor(info)) {
        vj_perform_set_speed_beat_aware(info, new_speed, 1);
        return;
    }

    if (info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
        if (sample_set_speed(info->uc->sample_id, new_speed) != -1)
            atomic_store_int(&settings->current_playback_speed, new_speed);
    }
    else {
        atomic_store_int(&settings->current_playback_speed, new_speed);
    }

    atomic_store_int(&settings->audio_slice, 0);
}

static int vj_perform_maybe_publish_sequence_boundary(veejay_t *info,
                                                      int mode,
                                                      int id,
                                                      int seq_active,
                                                      int seq_transition_active,
                                                      long long cur_frame,
                                                      long long next_frame,
                                                      long long start,
                                                      long long end,
                                                      int speed,
                                                      int looptype,
                                                      int edge_type,
                                                      long long cur_slice,
                                                      long long max_sfd)
{
    video_playback_setup *settings = info->settings;

    int playback_ended = (mode == VJ_PLAYBACK_MODE_SAMPLE) ?
        sample_loop_dec(id) : vj_tag_loop_dec(id);

    const int pending_before = atomic_load_int(&settings->sequence_boundary);
    const int publish_boundary =
        seq_active &&
        !seq_transition_active &&
        playback_ended &&
        !pending_before;

    if (publish_boundary)
        atomic_store_int(&settings->sequence_boundary, 1);


    return playback_ended;
}

static int vj_perform_inc_frame_step(veejay_t *info, int num)
{
    video_playback_setup *settings = info->settings;
    const int transport_epoch_before = veejay_transport_epoch_get(info);
    const int mode = info->uc->playback_mode;
    const int seq_active = info->seq && info->seq->active;
    const int seq_transition_active =
        seq_active &&
        atomic_load_int(&settings->transition.active) &&
        atomic_load_int(&settings->transition.global_state);
    int looptype = 1;
    int speed = atomic_load_int(&settings->current_playback_speed);

    long long end = atomic_load_long_long(&settings->max_frame_num);
    long long start = atomic_load_long_long(&settings->min_frame_num);

    const int prev_dir = (speed < 0 ? -1 : speed > 0 ? 1 : 0);
    int cur_dir = prev_dir;

    if (mode == VJ_PLAYBACK_MODE_SAMPLE) {
        int s_start = 0;
        int s_end = 0;
        int s_loop = 0;
        int s_speed = 0;

        if (sample_get_short_info(info->uc->sample_id,
                                  &s_start,
                                  &s_end,
                                  &s_loop,
                                  &s_speed) != 0)
            return 0;

        start = s_start;
        end = s_end;
        looptype = s_loop;
        speed = s_speed;
        atomic_store_int(&settings->current_playback_speed, speed);
        cur_dir = (speed < 0) ? -1 : speed > 0 ? 1 : 0;
        num = speed;
    }
    else {
        looptype = 1;
        cur_dir = (speed < 0) ? -1 : speed > 0 ? 1 : 0;
        num = speed;

        if(mode == VJ_PLAYBACK_MODE_TAG && vj_tag_buffer_active(info->uc->sample_id)) {
            int duration = vj_tag_get_buffer_duration(info->uc->sample_id);
            if(duration < 1)
                duration = 1;
            start = 0;
            end = duration - 1;
            atomic_store_long_long(&settings->min_frame_num, start);
            atomic_store_long_long(&settings->max_frame_num, end);

            long long cur = atomic_load_long_long(&settings->current_frame_num);
            if(cur > end)
                atomic_store_long_long(&settings->current_frame_num, end);
            else if(cur < start)
                atomic_store_long_long(&settings->current_frame_num, start);
        }
    }

    if (speed == 0) {
        atomic_store_int(&settings->current_playback_speed, 0);
        settings->sequence_random_id = 0;
        settings->sequence_random_ticks_left = 0;
        return 0;
    }

    long long cur_slice = atomic_load_int(&settings->audio_slice);
    long long max_sfd = atomic_load_int(&settings->audio_slice_len);
    long long cur_frame = atomic_load_long_long(&settings->current_frame_num);
    long long next_frame = cur_frame + num;

    int edge_type = AUDIO_EDGE_NONE;
    int next_dir = cur_dir;
    int cycle_done = 0;

    if (mode == VJ_PLAYBACK_MODE_SAMPLE && looptype == 3) {
        const int sample_id = info->uc->sample_id;

        if (settings->sequence_random_id != sample_id ||
            settings->sequence_random_ticks_left <= 0)
        {
            settings->sequence_random_id = sample_id;
            settings->sequence_random_ticks_left =
                vj_perform_random_loop_ticks(info, sample_id);
        }

        settings->sequence_random_ticks_left--;

        if (settings->sequence_random_ticks_left <= 0) {
            cycle_done = 1;
            settings->sequence_random_ticks_left =
                vj_perform_random_loop_ticks(info, sample_id);
        }
    }
    else {
        settings->sequence_random_id = 0;
        settings->sequence_random_ticks_left = 0;
    }

    if (max_sfd > 1 && cur_slice < (max_sfd - 1)) {
        atomic_store_int(&settings->audio_slice, cur_slice + 1);

        if (cycle_done)
            atomic_add_fetch_old_int(&settings->fx_loop_edges, 1);

        if (cycle_done && mode != VJ_PLAYBACK_MODE_PLAIN) {
            vj_perform_maybe_publish_sequence_boundary(info,
                                                       mode,
                                                       info->uc->sample_id,
                                                       seq_active,
                                                       seq_transition_active,
                                                       cur_frame,
                                                       next_frame,
                                                       start,
                                                       end,
                                                       speed,
                                                       looptype,
                                                       edge_type,
                                                       cur_slice + 1,
                                                       max_sfd);
        }

        if(cycle_done && mode == VJ_PLAYBACK_MODE_SAMPLE)
            vj_perform_sample_diag_loop_edge(info,
                                             cur_frame,
                                             cur_frame,
                                             start,
                                             end,
                                             looptype,
                                             speed,
                                             prev_dir,
                                             cur_dir,
                                             AUDIO_EDGE_NONE,
                                             cur_slice + 1,
                                             max_sfd,
                                             seq_active,
                                             seq_transition_active,
                                             transport_epoch_before);

        return 1;
    }

    if (mode == VJ_PLAYBACK_MODE_SAMPLE && looptype == 3) {
        long long random_frame = vj_frame_rand(
            cur_frame,
            start,
            end,
            settings->master_frame_num
        );

        if (random_frame != cur_frame) {
            next_frame = random_frame;
            edge_type = AUDIO_EDGE_JUMP;
        }
        else {
            next_frame = cur_frame;
        }
    }
    else {
        if (next_frame > end) {
            switch (looptype) {
                case 2:
                    next_dir = -cur_dir;
                    speed = next_dir * abs(speed);
                    vj_perform_set_pingpong_turn_speed(info, speed);
                    next_frame = end;
                    edge_type = AUDIO_EDGE_DIRECTION;
                    cycle_done = 1;
                    break;

                case 1:
                    next_frame = start;
                    next_dir = 1;
                    edge_type = AUDIO_EDGE_RESET;
                    cycle_done = 1;
                    break;

                case 3:
                    next_frame = vj_frame_rand(
                        cur_frame,
                        start,
                        end,
                        settings->master_frame_num
                    );
                    edge_type = AUDIO_EDGE_JUMP;
                    break;

                default:
                    next_frame = end;
                    vj_perform_set_speed_beat_aware(info, 0, 1);
                    next_dir = 0;
                    edge_type = AUDIO_EDGE_SILENCE;
                    cycle_done = 1;
                    break;
            }
        }
        else if (next_frame < start) {
            switch (looptype) {
                case 2:
                    next_dir = -cur_dir;
                    speed = next_dir * abs(speed);
                    vj_perform_set_pingpong_turn_speed(info, speed);
                    next_frame = start;
                    edge_type = AUDIO_EDGE_DIRECTION;
                    cycle_done = 1;
                    break;

                case 1:
                    next_frame = end;
                    next_dir = -1;
                    edge_type = AUDIO_EDGE_JUMP;
                    cycle_done = 1;
                    break;

                case 3:
                    next_frame = vj_frame_rand(
                        cur_frame,
                        start,
                        end,
                        settings->master_frame_num
                    );
                    edge_type = AUDIO_EDGE_JUMP;
                    break;

                default:
                    next_frame = start;
                    vj_perform_set_speed_beat_aware(info, 0, 1);
                    next_dir = 0;
                    edge_type = AUDIO_EDGE_SILENCE;
                    cycle_done = 1;
                    break;
            }
        }

        if (edge_type == AUDIO_EDGE_NONE && speed != 0) {
            int expected_span = abs(speed);
            expected_span = (expected_span < 1) ? 1 : expected_span;

            long long moved = next_frame - cur_frame;
            moved = (moved < 0) ? -moved : moved;

            if (moved > expected_span)
                edge_type = AUDIO_EDGE_JUMP;
        }
    }

    if (next_dir != prev_dir)
        atomic_store_int(&settings->audio_direction_changed, 1);

    if (edge_type != AUDIO_EDGE_NONE) {
        if(veejay_transport_epoch_get(info) == transport_epoch_before)
            veejay_transport_epoch_bump(info);

        vj_perform_initiate_edge_change_ex(info, edge_type, prev_dir, next_dir);
    }

    if (cycle_done)
        atomic_add_fetch_old_int(&settings->fx_loop_edges, 1);

    if (mode != VJ_PLAYBACK_MODE_PLAIN && cycle_done) {
        vj_perform_maybe_publish_sequence_boundary(info,
                                                   mode,
                                                   info->uc->sample_id,
                                                   seq_active,
                                                   seq_transition_active,
                                                   cur_frame,
                                                   next_frame,
                                                   start,
                                                   end,
                                                   speed,
                                                   looptype,
                                                   edge_type,
                                                   cur_slice,
                                                   max_sfd);
    }

    if(mode == VJ_PLAYBACK_MODE_SAMPLE && cycle_done)
        vj_perform_sample_diag_loop_edge(info,
                                         cur_frame,
                                         next_frame,
                                         start,
                                         end,
                                         looptype,
                                         speed,
                                         prev_dir,
                                         next_dir,
                                         edge_type,
                                         cur_slice,
                                         max_sfd,
                                         seq_active,
                                         seq_transition_active,
                                         transport_epoch_before);

    atomic_store_long_long(&settings->current_frame_num, next_frame);

#ifdef HAVE_JACK
    /* every edge of the sample loop re-seats a WAV route at the landing
       frame (veejay_audio_sync_route_tick); after the frame is stored */
    if (mode == VJ_PLAYBACK_MODE_SAMPLE &&
        edge_type != AUDIO_EDGE_NONE &&
        edge_type != AUDIO_EDGE_SILENCE)
        atomic_add_fetch_old_int(&settings->audio_wav_reseat_seq, 1);
#endif
    vj_audio_mux_note_advance(next_frame,
                              mode == VJ_PLAYBACK_MODE_SAMPLE &&
                              edge_type != AUDIO_EDGE_NONE &&
                              edge_type != AUDIO_EDGE_SILENCE);

    if (max_sfd > 1)
        atomic_store_int(&settings->audio_slice, 0);

    if (mode == VJ_PLAYBACK_MODE_SAMPLE)
        vj_perform_rand_update(info);

    return 1;
}

/* one move of the transport cursor, logged for the sample clock */
void vj_perform_inc_frame(veejay_t *info, int num)
{
    const int epoch_before = vj_sclock_mapping(info->settings, NULL, -1);

    atomic_add_fetch_old_int(&vj_sclock.busy, 1);
    if(vj_perform_inc_frame_step(info, num))
        vj_sclock_log(info, epoch_before);
    atomic_add_fetch_old_int(&vj_sclock.busy, 1);
}

static int vj_perform_pick_random_sample(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    const int highest = sample_highest_valid_id();
    const int current =
        (info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) ?
        info->uc->sample_id : 0;
    int candidates = 0;

    for(int id = 1; id <= highest; id++) {
        if(sample_exists(id) && id != current)
            candidates++;
    }

    if(candidates == 0)
        return sample_exists(current) ? current : 0;

    int pick = (int) vj_frame_rand(
        settings->master_frame_num,
        0,
        candidates - 1,
        settings->randplayer.seed++);

    for(int id = 1; id <= highest; id++) {
        if(!sample_exists(id) || id == current)
            continue;

        if(pick-- == 0)
            return id;
    }

    return 0;
}

void    vj_perform_randomize(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    if(settings->randplayer.mode == RANDMODE_INACTIVE)
        return;

    if( settings->randplayer.seed == 0 )
        settings->randplayer.seed = (unsigned long long) time(NULL);

    int take_n = vj_perform_pick_random_sample(info);
    int min_delay = 1;
    int max_delay = 0;

    if(take_n <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "No samples to randomize");
        settings->randplayer.mode = RANDMODE_INACTIVE;
        settings->randplayer.next_id = 0;
        settings->randplayer.min_delay = 0;
        settings->randplayer.max_delay = 0;
        return;
    }

    int remaining = sample_get_remaining_frames(take_n);

    if (remaining < min_delay)
        remaining = min_delay;

    if( settings->randplayer.timer == RANDTIMER_FRAME )
    {
        max_delay = vj_frame_rand(
            take_n,
            min_delay,
            remaining,
            settings->randplayer.seed ++ );
    }
    else
    {
        max_delay = remaining;
    }

    settings->randplayer.max_delay = max_delay;
    settings->randplayer.min_delay = min_delay;

    veejay_msg(VEEJAY_MSG_INFO, "Sample randomizer triggers in %d frame periods", max_delay);

    settings->randplayer.next_id = take_n;
    settings->randplayer.next_mode = VJ_PLAYBACK_MODE_SAMPLE;

}

int vj_perform_rand_update(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    if(settings->randplayer.mode == RANDMODE_INACTIVE)
        return 0;
    if(settings->randplayer.mode == RANDMODE_SAMPLE)
    {
        int step = abs(atomic_load_int(&settings->current_playback_speed));
        if(step < 1)
            step = 1;

        settings->randplayer.max_delay -= step;
        if(settings->randplayer.max_delay <= 0 )
            vj_perform_randomize(info);
        return 1;
    }
    return 0;
}
