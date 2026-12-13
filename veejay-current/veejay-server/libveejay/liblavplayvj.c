/* liblavplayvj - an extended librarified Linux Audio Video playback/Editing
 * VJ'fied by	Niels Elburg <nwelburg@gmail.com>
 *
 *
 * libveejay - a librarified Linux Audio Video PLAYback
 *
 * Copyright (C) 2000 Rainer Johanni <Rainer@Johanni.de>
 * Extended by:   Gernot Ziegler  <gz@lysator.liu.se>
 *                Ronald Bultje   <rbultje@ronald.bitfreak.net>
 *              & many others
 *
 * A library for playing back MJPEG video via software MJPEG
 * decompression (using SDL) 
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
#include <limits.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <pwd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/resource.h>
#include <poll.h>
#include <sys/wait.h>
#include <sys/signal.h>
#include <sys/statfs.h>
#include <sys/sysinfo.h>
#include <time.h>
#include <math.h>
#include "jpegutils.h"
#include "vj-event.h"
#ifndef X_DISPLAY_MISSING
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#endif
#ifdef HAVE_FREETYPE
#include <libveejay/vj-font.h>
#endif
#ifndef X_DISPLAY_MISSING
#include <libveejay/x11misc.h>
#endif
#ifdef HAVE_SYS_SOUNDCARD_H
#include <sys/soundcard.h>
#endif
#include <veejaycore/defs.h>
#include <veejaycore/vj-msg.h>
#include <veejaycore/vjmem.h>
#include <veejaycore/atomic.h>
#include <libveejay/vj-geometry.h>
#include <libvje/vje.h>
#include <libsubsample/subsample.h>
#include <libveejay/vj-misc.h>
#include <libveejay/vj-perform.h>
#include <libveejay/vj-plug.h>
#include <libveejay/vj-lib.h>
#include <libveejay/vj-sdl.h>
#include <libel/vj-avcodec.h>
#include <libel/pixbuf.h>
#include <veejaycore/avcommon.h>
#include <veejaycore/vj-client.h>
#include <libveejay/audioscratcher.h>
#ifdef HAVE_JACK
#include <libveejay/vj-jack.h>
#include <libveejay/vj-audio-sync.h>
#include <libveejay/vj-audio-beat.h>
#endif
#include <libveejay/vj-audio-wav.h>
#include <libveejay/vj-audio-peaks.h>
#include <libveejay/vj-audio-dynamics.h>
#include <libveejay/vj-audio-mux.h>
#include <veejaycore/yuvconv.h>
#include <libveejay/vj-composite.h>
#include <libveejay/vj-viewport.h>
#include <libveejay/vj-OSC.h>
#include <libveejay/vj-split.h>
#include <libveejay/vj-perf.h>
#include <libveejay/vj-output-graph.h>
#include <libveejay/vj-macro.h>
#include <libveejay/vjkf.h>
#include <libveejay/vj-share.h>
#include <libplugger/plugload.h>
#include <libstream/vj-vloopback.h>
#include <veejaycore/vims.h>

#ifndef VIMS_EDITLIST_MOVE_RANGE
#define VIMS_EDITLIST_MOVE_RANGE 454
#endif
#include <sched.h>
#include <libveejay/vj-shm.h>
#include <pthread.h>
#include <signal.h>
#include <veejaycore/mpegconsts.h>
#include <veejaycore/mpegtimecode.h>
#include <libstream/vj-tag.h>
#include <libstream/vj-net.h>
#include <libstream/vj-ndi.h>
#include "libveejay.h"
#include <veejaycore/mjpeg_types.h>
#include "vj-perform.h"
#include <veejaycore/vj-server.h>
#ifdef HAVE_SDL
#include <SDL2/SDL.h>
#endif

#ifdef STRICT_CHECKING
#include <assert.h>
#endif

#ifdef HAVE_V4L2
#include <libstream/vj-vloopback.h>
#endif

/* On some systems MAP_FAILED seems to be missing */
#ifndef MAP_FAILED
#define MAP_FAILED ( (caddr_t) -1 )
#endif
#define HZ 100
#define VJ_DYNAMIC_FPS_MIN 1.0f
#define VJ_DYNAMIC_FPS_MAX 240.0f
#define VJ_DYNAMIC_ALLOC_MIN_FPS 1.0
#define VJ_OUTPUT_PREVIEW_DEMAND_TTL_MS 1000LL
#include <libel/vj-el.h>

#include <libvje/libvje.h>
#include <libvje/effects/shapewipe.h>

#include <libvje/omp-compat.h>

#define VALUE_NOT_FILLED -10000

#ifndef VJ_TRACK_ALIGN_SETTLED_BACKWARD_SNAP_BLOCK_MS
#define VJ_TRACK_ALIGN_SETTLED_BACKWARD_SNAP_BLOCK_MS 1000
#endif
#ifndef VJ_TRACK_ALIGN_SNAP_CONSUME_MIN_CONF
#define VJ_TRACK_ALIGN_SNAP_CONSUME_MIN_CONF 60
#endif
#ifndef VJ_TRACK_ALIGN_SNAP_CONSUME_COOLDOWN_MS
#define VJ_TRACK_ALIGN_SNAP_CONSUME_COOLDOWN_MS 700L
#endif
#ifndef VJ_TRACK_ALIGN_SNAP_CONSUME_SERVO_MIN_CONF
#define VJ_TRACK_ALIGN_SNAP_CONSUME_SERVO_MIN_CONF 58
#endif
#ifndef VJ_TRACK_ALIGN_SNAP_CONSUME_SERVO_COOLDOWN_MS
#define VJ_TRACK_ALIGN_SNAP_CONSUME_SERVO_COOLDOWN_MS 450L
#endif
#ifndef VJ_TRACK_ALIGN_AUDIO_GUARD_BACKWARD_MS
#define VJ_TRACK_ALIGN_AUDIO_GUARD_BACKWARD_MS 72L
#endif
#ifndef VJ_TRACK_ALIGN_AUDIO_GUARD_FORWARD_MS
#define VJ_TRACK_ALIGN_AUDIO_GUARD_FORWARD_MS 36L
#endif
#ifndef VJ_TRACK_ALIGN_AUDIO_GUARD_MAX_MS
#define VJ_TRACK_ALIGN_AUDIO_GUARD_MAX_MS 480L
#endif

#ifndef VJ_TEMPO_BRIDGE_REVERSE_REANCHOR_MIN_BLOCKS
#define VJ_TEMPO_BRIDGE_REVERSE_REANCHOR_MIN_BLOCKS 2.0
#endif
#ifndef VJ_TEMPO_BRIDGE_REVERSE_REANCHOR_JITTER_FLOOR_MS
#define VJ_TEMPO_BRIDGE_REVERSE_REANCHOR_JITTER_FLOOR_MS 8.0
#endif
#ifndef VJ_TEMPO_BRIDGE_REVERSE_REANCHOR_COOLDOWN_MS
#define VJ_TEMPO_BRIDGE_REVERSE_REANCHOR_COOLDOWN_MS 220L
#endif

#ifndef VJ_WAV_PLAIN_LOCK_MIN_CONF
#define VJ_WAV_PLAIN_LOCK_MIN_CONF 82
#endif
#ifndef VJ_WAV_PLAIN_LOCK_START_WINDOW_MS
#define VJ_WAV_PLAIN_LOCK_START_WINDOW_MS 250
#endif

#ifndef VJ_SAMPLE_AUDIO_SYNC_START_HARDCUT_PREROLL_FRAMES
#define VJ_SAMPLE_AUDIO_SYNC_START_HARDCUT_PREROLL_FRAMES 2
#endif

#ifndef VJ_AUDIO_PRODUCER_QUEUE_LOW_WATER_FRACTION
#define VJ_AUDIO_PRODUCER_QUEUE_LOW_WATER_FRACTION 0.35
#endif
#ifndef VJ_AUDIO_PRODUCER_QUEUE_MIN_LOW_WATER_MS
#define VJ_AUDIO_PRODUCER_QUEUE_MIN_LOW_WATER_MS 4.0
#endif
#ifndef VJ_AUDIO_PRODUCER_QUEUE_MAX_LOW_WATER_MS
#define VJ_AUDIO_PRODUCER_QUEUE_MAX_LOW_WATER_MS 18.0
#endif
#ifndef VJ_AUDIO_PRODUCER_QUEUE_MAX_SLEEP_FRACTION
#define VJ_AUDIO_PRODUCER_QUEUE_MAX_SLEEP_FRACTION 0.85
#endif
#ifndef VJ_AUDIO_PRODUCER_QUEUE_MAX_SLEEP_MS
#define VJ_AUDIO_PRODUCER_QUEUE_MAX_SLEEP_MS 30.0
#endif

#ifndef VJ_AUDIO_PRODUCER_LIVE_LOW_WATER_FRACTION
#define VJ_AUDIO_PRODUCER_LIVE_LOW_WATER_FRACTION 0.50
#endif
#ifndef VJ_AUDIO_PRODUCER_LIVE_TARGET_FRACTION
#define VJ_AUDIO_PRODUCER_LIVE_TARGET_FRACTION 1.25
#endif
#ifndef VJ_AUDIO_PRODUCER_LIVE_HIGH_WATER_FRACTION
#define VJ_AUDIO_PRODUCER_LIVE_HIGH_WATER_FRACTION 2.25
#endif
#ifndef VJ_AUDIO_PRODUCER_LIVE_UNDER_SLEEP_FRACTION
#define VJ_AUDIO_PRODUCER_LIVE_UNDER_SLEEP_FRACTION 0.25
#endif
#ifndef VJ_AUDIO_PRODUCER_LIVE_STEADY_SLEEP_FRACTION
#define VJ_AUDIO_PRODUCER_LIVE_STEADY_SLEEP_FRACTION 0.75
#endif
#ifndef VJ_AUDIO_PRODUCER_LIVE_HIGH_SLEEP_FRACTION
#define VJ_AUDIO_PRODUCER_LIVE_HIGH_SLEEP_FRACTION 1.00
#endif
#ifndef VJ_AUDIO_PRODUCER_LIVE_MIN_SLEEP_MS
#define VJ_AUDIO_PRODUCER_LIVE_MIN_SLEEP_MS 3.0
#endif
#ifndef VJ_AUDIO_PRODUCER_LIVE_MAX_SLEEP_MS
#define VJ_AUDIO_PRODUCER_LIVE_MAX_SLEEP_MS 42.0
#endif
#ifndef VJ_AUDIO_PRODUCER_PACE_BUDGET_LOG_MS
#define VJ_AUDIO_PRODUCER_PACE_BUDGET_LOG_MS 650L
#endif

extern void vj_osc_set_veejay_t(veejay_t *t);
extern void GoMultiCast(const char *groupname);
 
#ifdef HAVE_SDL
extern int vj_event_single_fire(void *ptr, SDL_Event event, int pressed);
#endif

static	veejay_t	*veejay_instance_ = NULL;
static int veejay_recovery_in_progress_ = 0;
static int veejay_recovery_complete_ = 0;

void veejay_set_instance(veejay_t *info)
{
    veejay_instance_ = info;
}

#ifdef HAVE_JACK
#ifndef VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX
#define VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX 3
#endif
#ifndef VJ_AUDIO_BEAT_ACTION_BREAK_BEAT
#define VJ_AUDIO_BEAT_ACTION_BREAK_BEAT 4
#endif

static inline int veejay_audio_beat_action_is_breakbeat(int action)
{
    return action == VJ_AUDIO_BEAT_ACTION_BREAK_BEAT ||
           action == VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX;
}

static int veejay_audio_sync_thread_cli_disabled_ = 0;
static int veejay_audio_beat_thread_cli_disabled_ = 0;

void veejay_audio_sync_thread_set_enabled(int enabled)
{
    __sync_lock_test_and_set(&veejay_audio_sync_thread_cli_disabled_, enabled ? 0 : 1);
}

void veejay_audio_beat_thread_set_enabled(int enabled)
{
    __sync_lock_test_and_set(&veejay_audio_beat_thread_cli_disabled_, enabled ? 0 : 1);
}
#endif


static void veejay_playback_close(veejay_t *info);
static const char *veejay_instance_role_name(int role);
typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    int users;
    int writer;
} veejay_ndi_sender_gate_t;

static veejay_ndi_sender_gate_t veejay_ndi_sender_gate = {
    .mutex = PTHREAD_MUTEX_INITIALIZER,
    .cond = PTHREAD_COND_INITIALIZER
};

static vj_ndi_sender *veejay_ndi_sender_acquire(veejay_t *info)
{
    pthread_mutex_lock(&veejay_ndi_sender_gate.mutex);
    while(veejay_ndi_sender_gate.writer)
        pthread_cond_wait(&veejay_ndi_sender_gate.cond,
                          &veejay_ndi_sender_gate.mutex);
    vj_ndi_sender *sender = (vj_ndi_sender*)info->ndi_sender;
    veejay_ndi_sender_gate.users++;
    pthread_mutex_unlock(&veejay_ndi_sender_gate.mutex);
    return sender;
}

static void veejay_ndi_sender_release(vj_ndi_sender *sender)
{
    (void)sender;
    pthread_mutex_lock(&veejay_ndi_sender_gate.mutex);
    if(veejay_ndi_sender_gate.users > 0)
        veejay_ndi_sender_gate.users--;
    if(veejay_ndi_sender_gate.users == 0)
        pthread_cond_broadcast(&veejay_ndi_sender_gate.cond);
    pthread_mutex_unlock(&veejay_ndi_sender_gate.mutex);
}

static void veejay_ndi_sender_wait_for_readers_locked(void)
{
    veejay_ndi_sender_gate.writer = 1;
    while(veejay_ndi_sender_gate.users > 0)
        pthread_cond_wait(&veejay_ndi_sender_gate.cond,
                          &veejay_ndi_sender_gate.mutex);
}

static void veejay_ndi_sender_finish_write_locked(void)
{
    veejay_ndi_sender_gate.writer = 0;
    pthread_cond_broadcast(&veejay_ndi_sender_gate.cond);
}
static int veejay_output_capture_pre_projection(veejay_t *info, VJFrame *mapped);
static VJFrame *veejay_output_apply_projection(veejay_t *info, VJFrame *mapped);
static VJFrame *veejay_output_apply_pattern_projection(veejay_t *info, VJFrame *pattern);
void veejay_output_request_pre_projection_preview(veejay_t *info);
void *veejay_output_lock_pre_projection_preview_frame(veejay_t *info, VJFrame *frame);
void veejay_output_unlock_pre_projection_preview_frame(void *token);
int veejay_output_switch_source(veejay_t *info, const char *host, int port);
int veejay_output_switch_source_shm(veejay_t *info, int port, int32_t key);
int veejay_output_disconnect_source(veejay_t *info);
#ifdef HAVE_SDL
static int veejay_sdl_output_sync_owner(veejay_t *info);
#endif



int veejay_get_state(veejay_t *info) {
	video_playback_setup *settings = (video_playback_setup*)info->settings;

	return atomic_load_int(&settings->state);
}

int veejay_set_yuv_range(veejay_t *info)
{
    if(info->pixel_format == FMT_422||info->pixel_format == FMT_444) {
        vje_set_pixel_range(235, 240, 16, 16);
        veejay_msg(VEEJAY_MSG_DEBUG, "YUV pixel range set to limited (16-235 / 16-240)");
        return 0;
    }

    vje_set_pixel_range(255, 255, 0, 0);
    veejay_msg(VEEJAY_MSG_DEBUG, "Using full-range YUV (luma 0-255, chroma 0-255)");
    return 1;
}

static void veejay_free_frame_buffer(VJFrame *f)
{
    if(f) {
        free(f->data[0]);
        free(f);
    }
}

static	VJFrame *veejay_allocate_frame_buffer(veejay_t *info) {
	VJFrame *buf = yuv_yuv_template( NULL,NULL,NULL, info->video_output_width, info->video_output_height, vj_to_pixfmt(info->pixel_format) );
	if(!buf)
		return NULL;
	buf->fps = info->settings->output_fps;
	size_t padding = 256;
	size_t len = sizeof(uint8_t) * ( buf->len + buf->uv_len + buf->uv_len);
	uint8_t *plane = (uint8_t*)vj_malloc( len + padding );
	if(!plane) {
		free(buf);
		return NULL;
	}


	buf->data[0] = plane;
	buf->data[1] = plane + buf->len;
	buf->data[2] = plane + buf->len + buf->uv_len;
	buf->data[3] = NULL; 

	return buf;
}

static inline double monotonic_now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static inline long long monotonic_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ((long long)ts.tv_sec * 1000LL) + ((long long)ts.tv_nsec / 1000000LL);
}

static inline long long realtime_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ((long long)ts.tv_sec * 1000000LL) +
           ((long long)ts.tv_nsec / 1000LL);
}

static inline int vj_clampi(int v, int lo, int hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline double vj_clampd(double v, double lo, double hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline long vj_clampl(long v, long lo, long hi)
{
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

typedef struct
{
    int enabled;
    int interval_ms;
} veejay_sample_diag_config_t;

typedef struct
{
    uint64_t window_start_ns;
    uint64_t last_note_ns;
    uint64_t process_cpu_start_ns;
    uint64_t thread_cpu_start_ns;
    uint64_t cycles;
    uint64_t control_ns;
    uint64_t pace_ns;
    uint64_t reserve_ns;
    uint64_t render_ns;
    uint64_t render_max_ns;
    uint64_t work_ns;
    uint64_t work_max_ns;
    uint64_t queue_failures;
    uint64_t render_failures;
    vj_perf_snapshot perf;
    vj_el_cache_stats cache;
    int perf_valid;
    int cache_valid;
    int sample_id;
    int playback_mode;
    double last_clock_delta_s;
} veejay_sample_video_diag_t;

typedef struct
{
    uint64_t window_start_ns;
    uint64_t last_note_ns;
    uint64_t thread_cpu_start_ns;
    uint64_t cycles;
    uint64_t cycle_ns;
    uint64_t cycle_max_ns;
    uint64_t blocked_ns;
    int sample_id;
    int playback_mode;
} veejay_sample_thread_diag_t;

typedef struct
{
    uint64_t window_start_ns;
    uint64_t last_note_ns;
    uint64_t thread_cpu_start_ns;
    uint64_t loops;
    uint64_t total_ns;
    uint64_t total_max_ns;
    uint64_t decode_ns;
    uint64_t decode_max_ns;
    uint64_t write_ns;
    uint64_t write_max_ns;
    uint64_t pace_ns;
    uint64_t retries;
    uint64_t waits;
    uint64_t zero_writes;
    uint64_t short_writes;
    int sample_id;
    int playback_mode;
    int needed;
    int decoded;
    int written;
} veejay_sample_audio_diag_t;

static pthread_once_t veejay_sample_diag_once_ = PTHREAD_ONCE_INIT;
static veejay_sample_diag_config_t veejay_sample_diag_config_ = { 0, 1000 };

static void veejay_sample_diag_config_init(void)
{
    const char *enabled = getenv("VEEJAY_PLAYBACK_DIAG");
    const char *interval = getenv("VEEJAY_PLAYBACK_DIAG_MS");

    if(!enabled || !*enabled)
        enabled = getenv("VEEJAY_SAMPLE_LOOP_DIAG");
    if(!interval || !*interval)
        interval = getenv("VEEJAY_SAMPLE_LOOP_DIAG_MS");

    if(enabled && *enabled && strcmp(enabled, "0") != 0 &&
       strcmp(enabled, "false") != 0 && strcmp(enabled, "off") != 0)
        veejay_sample_diag_config_.enabled = 1;

    if(interval && *interval) {
        char *end = NULL;
        long value = strtol(interval, &end, 10);
        if(end != interval && *end == '\0') {
            if(value < 250)
                value = 250;
            else if(value > 10000)
                value = 10000;
            veejay_sample_diag_config_.interval_ms = (int)value;
        }
    }
}

static int veejay_sample_diag_enabled(void)
{
    pthread_once(&veejay_sample_diag_once_, veejay_sample_diag_config_init);
    return veejay_sample_diag_config_.enabled;
}

static uint64_t veejay_sample_diag_interval_ns(void)
{
    pthread_once(&veejay_sample_diag_once_, veejay_sample_diag_config_init);
    return (uint64_t)veejay_sample_diag_config_.interval_ms * 1000000ULL;
}

static uint64_t veejay_sample_diag_clock_ns(clockid_t clock_id)
{
    struct timespec ts;
    if(clock_gettime(clock_id, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static uint64_t veejay_sample_diag_thread_cpu_ns(void)
{
#ifdef CLOCK_THREAD_CPUTIME_ID
    return veejay_sample_diag_clock_ns(CLOCK_THREAD_CPUTIME_ID);
#else
    return 0;
#endif
}

static uint64_t veejay_sample_diag_process_cpu_ns(void)
{
#ifdef CLOCK_PROCESS_CPUTIME_ID
    return veejay_sample_diag_clock_ns(CLOCK_PROCESS_CPUTIME_ID);
#else
    return 0;
#endif
}

static uint64_t veejay_sample_diag_delta_u64(uint64_t current, uint64_t previous)
{
    return current >= previous ? current - previous : current;
}

static double veejay_sample_diag_ms(uint64_t ns)
{
    return (double)ns / 1000000.0;
}

static double veejay_sample_diag_avg_ms(uint64_t total_ns, uint64_t count)
{
    return count ? veejay_sample_diag_ms(total_ns) / (double)count : 0.0;
}

static const char *veejay_sample_diag_mode_name(int mode)
{
    switch(mode) {
        case VJ_PLAYBACK_MODE_PLAIN:  return "plain";
        case VJ_PLAYBACK_MODE_SAMPLE: return "sample";
        case VJ_PLAYBACK_MODE_TAG:    return "tag";
        default:                      return "other";
    }
}

static double veejay_sample_diag_stage_avg_ms(const vj_perf_snapshot *current,
                                              const vj_perf_snapshot *previous,
                                              vj_perf_stage_t stage,
                                              uint64_t *count_out)
{
    uint64_t count;
    uint64_t total;

    if(count_out)
        *count_out = 0;
    if(!current || !previous || stage < 0 || stage >= VJ_PERF_STAGE_COUNT)
        return 0.0;

    count = veejay_sample_diag_delta_u64(current->stage[stage].count,
                                         previous->stage[stage].count);
    total = veejay_sample_diag_delta_u64(current->stage[stage].total_ns,
                                         previous->stage[stage].total_ns);
    if(count_out)
        *count_out = count;
    return veejay_sample_diag_avg_ms(total, count);
}

static double veejay_sample_diag_stage_per_cycle_ms(
    const vj_perf_snapshot *current,
    const vj_perf_snapshot *previous,
    vj_perf_stage_t stage,
    uint64_t cycles)
{
    uint64_t total;

    if(!current || !previous || stage < 0 || stage >= VJ_PERF_STAGE_COUNT ||
       cycles == 0)
        return 0.0;

    total = veejay_sample_diag_delta_u64(current->stage[stage].total_ns,
                                         previous->stage[stage].total_ns);
    return veejay_sample_diag_avg_ms(total, cycles);
}

static void veejay_sample_diag_queue_counts(video_playback_setup *settings,
                                            int *free_count,
                                            int *reserved_count,
                                            int *filled_count,
                                            int *render_count)
{
    int free_local = 0;
    int reserved_local = 0;
    int filled_local = 0;
    int render_local = 0;

    if(settings) {
        pthread_mutex_lock(&settings->mutex);
        for(int i = 0; i < VIDEO_QUEUE_LEN; i++) {
            switch(settings->states[i]) {
                case BUFFER_FREE:      free_local++; break;
                case BUFFER_RESERVED:  reserved_local++; break;
                case BUFFER_FILLED:    filled_local++; break;
                case BUFFER_IN_RENDER: render_local++; break;
                default: break;
            }
        }
        pthread_mutex_unlock(&settings->mutex);
    }

    if(free_count) *free_count = free_local;
    if(reserved_count) *reserved_count = reserved_local;
    if(filled_count) *filled_count = filled_local;
    if(render_count) *render_count = render_local;
}

static void veejay_sample_video_diag_reset(veejay_sample_video_diag_t *diag,
                                           veejay_t *info,
                                           int sample_id,
                                           int playback_mode,
                                           uint64_t now_ns)
{
    if(!diag)
        return;

    memset(diag, 0, sizeof(*diag));
    diag->sample_id = sample_id;
    diag->playback_mode = playback_mode;
    diag->window_start_ns = now_ns;
    diag->last_note_ns = now_ns;
    diag->process_cpu_start_ns = veejay_sample_diag_process_cpu_ns();
    diag->thread_cpu_start_ns = veejay_sample_diag_thread_cpu_ns();
    if(info && info->perf)
        diag->perf_valid = vj_perf_snapshot_read((vj_perf_context*)info->perf,
                                                 &diag->perf);
    diag->cache_valid = vj_cache_get_stats(&diag->cache);
}

static void veejay_sample_video_diag_note(veejay_t *info,
                                          veejay_sample_video_diag_t *diag,
                                          uint64_t now_ns,
                                          uint64_t control_ns,
                                          uint64_t pace_ns,
                                          uint64_t reserve_ns,
                                          uint64_t render_ns,
                                          uint64_t work_ns,
                                          int queue_failure,
                                          int render_failure,
                                          double clock_delta_s)
{
    vj_perf_snapshot perf_now;
    vj_el_cache_stats cache_now;
    const uint64_t interval_ns = veejay_sample_diag_interval_ns();
    int sample_id;
    int playback_mode;

    if(!info->uc || !diag ||
       !veejay_sample_diag_enabled())
        return;

    playback_mode = info->uc->playback_mode;
    if(playback_mode != VJ_PLAYBACK_MODE_PLAIN &&
       playback_mode != VJ_PLAYBACK_MODE_SAMPLE)
        return;
    sample_id = playback_mode == VJ_PLAYBACK_MODE_SAMPLE ?
                info->uc->sample_id : 0;
    if(diag->window_start_ns == 0 || diag->sample_id != sample_id ||
       diag->playback_mode != playback_mode ||
       (diag->last_note_ns > 0 && now_ns - diag->last_note_ns > interval_ns * 5ULL))
        veejay_sample_video_diag_reset(diag, info, sample_id,
                                       playback_mode, now_ns);

    diag->last_note_ns = now_ns;
    diag->cycles++;
    diag->control_ns += control_ns;
    diag->pace_ns += pace_ns;
    diag->reserve_ns += reserve_ns;
    diag->render_ns += render_ns;
    diag->work_ns += work_ns;
    if(render_ns > diag->render_max_ns)
        diag->render_max_ns = render_ns;
    if(work_ns > diag->work_max_ns)
        diag->work_max_ns = work_ns;
    if(queue_failure)
        diag->queue_failures++;
    if(render_failure)
        diag->render_failures++;
    diag->last_clock_delta_s = clock_delta_s;

    if(now_ns - diag->window_start_ns < interval_ns)
        return;

    const uint64_t wall_ns = now_ns - diag->window_start_ns;
    const uint64_t process_cpu_now = veejay_sample_diag_process_cpu_ns();
    const uint64_t thread_cpu_now = veejay_sample_diag_thread_cpu_ns();
    const uint64_t process_cpu_ns =
        veejay_sample_diag_delta_u64(process_cpu_now, diag->process_cpu_start_ns);
    const uint64_t thread_cpu_ns =
        veejay_sample_diag_delta_u64(thread_cpu_now, diag->thread_cpu_start_ns);
    const double process_duty = wall_ns ? (100.0 * (double)process_cpu_ns / (double)wall_ns) : 0.0;
    const double thread_duty = wall_ns ? (100.0 * (double)thread_cpu_ns / (double)wall_ns) : 0.0;
    const double cycle_rate = wall_ns ?
        ((double)diag->cycles * 1000000000.0 / (double)wall_ns) : 0.0;
    const double expected_rate = info->settings->spvf > 0.0 ?
        (1.0 / info->settings->spvf) : 0.0;
    int start = 0;
    int end = 0;
    int loop = 0;
    int speed = atomic_load_int(&info->settings->current_playback_speed);
    int sfd = playback_mode == VJ_PLAYBACK_MODE_SAMPLE ?
              sample_get_framedup(sample_id) :
              atomic_load_int(&info->settings->audio_slice_len);
    int q_free = 0;
    int q_reserved = 0;
    int q_filled = 0;
    int q_render = 0;

    if(playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        (void)sample_get_short_info(sample_id, &start, &end, &loop, &speed);
    else {
        start = (int)atomic_load_long_long(&info->settings->min_frame_num);
        end = (int)atomic_load_long_long(&info->settings->max_frame_num);
        loop = 1;
    }
    if(sfd < 1)
        sfd = 1;
    veejay_sample_diag_queue_counts(info->settings,
                                    &q_free, &q_reserved, &q_filled, &q_render);

    veejay_msg(VEEJAY_MSG_INFO,
               "[PLAYBACK-DIAG][VIDEO] mode=%s sample=%d frame=%lld tick=%lld range=%d..%d loop=%d speed=%d sfd=%d window=%.1fms cycles=%llu rate=%.2f/%.2ffps process_cpu=%.1f%% producer_cpu=%.1f%% render=%.3f/%.3fms work=%.3f/%.3fms control=%.3fms pace=%.3fms reserve=%.3fms failures=%llu/%llu clock_delta=%+.3fms omp=%d queue=%d/%d/%d/%d",
               veejay_sample_diag_mode_name(playback_mode),
               sample_id,
               atomic_load_long_long(&info->settings->current_frame_num),
               atomic_load_long_long(&info->settings->master_frame_num),
               start, end, loop, speed, sfd,
               veejay_sample_diag_ms(wall_ns),
               (unsigned long long)diag->cycles,
               cycle_rate,
               expected_rate,
               process_duty,
               thread_duty,
               veejay_sample_diag_avg_ms(diag->render_ns, diag->cycles),
               veejay_sample_diag_ms(diag->render_max_ns),
               veejay_sample_diag_avg_ms(diag->work_ns, diag->cycles),
               veejay_sample_diag_ms(diag->work_max_ns),
               veejay_sample_diag_avg_ms(diag->control_ns, diag->cycles),
               veejay_sample_diag_avg_ms(diag->pace_ns, diag->cycles),
               veejay_sample_diag_avg_ms(diag->reserve_ns, diag->cycles),
               (unsigned long long)diag->queue_failures,
               (unsigned long long)diag->render_failures,
               diag->last_clock_delta_s * 1000.0,
               omp_get_max_threads(),
               q_free, q_reserved, q_filled, q_render);

    memset(&perf_now, 0, sizeof(perf_now));
    if(info->perf && diag->perf_valid &&
       vj_perf_snapshot_read((vj_perf_context*)info->perf, &perf_now)) {
        uint64_t source_count = 0;
        uint64_t decode_count = 0;
        uint64_t fx_count = 0;
        uint64_t render_count = 0;
        uint64_t present_count = 0;
        uint64_t texture_lock_count = 0;
        uint64_t texture_update_count = 0;
        const double source_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_SOURCE, &source_count);
        const double decode_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_DECODE, &decode_count);
        const double fx_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_FX, &fx_count);
        const double transition_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_TRANSITION, NULL);
        const double composite_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_COMPOSITE, NULL);
        const double osd_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_OSD, NULL);
        const double snapshot_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_SAMPLE_SNAPSHOT, NULL);
        const double preview_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_PREVIEW_SNAPSHOT, NULL);
        const double copy_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_QUEUE_COPY, NULL);
        const double renderer_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_RENDERER_TOTAL, &render_count);
        const double pack_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_SDL_PACK, NULL);
        const double upload_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_SDL_UPLOAD, NULL);
        const double texture_lock_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_SDL_TEXTURE_LOCK, &texture_lock_count);
        const double texture_unlock_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_SDL_TEXTURE_UNLOCK, NULL);
        const double texture_update_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_SDL_TEXTURE_UPDATE, &texture_update_count);
        const double render_copy_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_SDL_RENDER_COPY, NULL);
        const double present_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_PRESENT_BLOCK, &present_count);
        const double queue_wait_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_QUEUE_WAIT, NULL);
        const double sync_wait_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_SYNC_WAIT, NULL);
        const double audio_decode_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_AUDIO_DECODE, NULL);
        const double audio_write_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_AUDIO_WRITE, NULL);
        const double audio_pace_ms = veejay_sample_diag_stage_avg_ms(&perf_now, &diag->perf, VJ_PERF_STAGE_AUDIO_PACE, NULL);
        const uint64_t drops = veejay_sample_diag_delta_u64(perf_now.dropped_frames,
                                                            diag->perf.dropped_frames);
        const uint64_t replacements = veejay_sample_diag_delta_u64(perf_now.replaced_frames,
                                                                   diag->perf.replaced_frames);

        veejay_msg(VEEJAY_MSG_INFO,
                   "[PLAYBACK-DIAG][STAGES] mode=%s sample=%d source=%.3fms(%llu) decode=%.3fms(%llu) fx=%.3fms(%llu) transition=%.3fms composite=%.3fms osd=%.3fms snapshot=%.3fms preview=%.3fms copy=%.3fms renderer=%.3fms(%llu) sdl_pack=%.3fms upload=%.3fms lock=%.3fms(%llu) unlock=%.3fms update=%.3fms(%llu) render_copy=%.3fms present_block=%.3fms(%llu) queue_wait=%.3fms sync_wait=%.3fms drops=%llu replace=%llu",
                   veejay_sample_diag_mode_name(playback_mode),
                   sample_id,
                   source_ms, (unsigned long long)source_count,
                   decode_ms, (unsigned long long)decode_count,
                   fx_ms, (unsigned long long)fx_count,
                   transition_ms, composite_ms, osd_ms,
                   snapshot_ms, preview_ms, copy_ms,
                   renderer_ms, (unsigned long long)render_count,
                   pack_ms, upload_ms,
                   texture_lock_ms, (unsigned long long)texture_lock_count,
                   texture_unlock_ms,
                   texture_update_ms, (unsigned long long)texture_update_count,
                   render_copy_ms,
                   present_ms, (unsigned long long)present_count,
                   queue_wait_ms, sync_wait_ms,
                   (unsigned long long)drops,
                   (unsigned long long)replacements);

        char sdl_renderer_name[64];
        const char *sdl_upload_path =
            texture_lock_count && texture_update_count ? "mixed" :
            texture_lock_count ? "direct-lock" :
            texture_update_count ? "update" : "idle";
        snprintf(sdl_renderer_name, sizeof(sdl_renderer_name), "%s",
                 "unavailable");
#ifdef HAVE_SDL
        if(info->sdl) {
            int sdl_direct_lock_disabled = 0;
            snprintf(sdl_renderer_name, sizeof(sdl_renderer_name), "%s",
                     "unknown");
            (void)vj_sdl_get_backend(info->sdl,
                                     sdl_renderer_name,
                                     sizeof(sdl_renderer_name),
                                     &sdl_direct_lock_disabled);
            veejay_msg(VEEJAY_MSG_INFO,
                       "[PLAYBACK-DIAG][DISPLAY-HW] mode=%s sample=%d renderer=%s upload_path=%s direct_lock_disabled=%d lock=%.3fms unlock=%.3fms update=%.3fms render_copy=%.3fms present=%.3fms",
                       veejay_sample_diag_mode_name(playback_mode),
                       sample_id,
                       sdl_renderer_name,
                       sdl_upload_path,
                       sdl_direct_lock_disabled,
                       texture_lock_ms,
                       texture_unlock_ms,
                       texture_update_ms,
                       render_copy_ms,
                       present_ms);
        }
#endif

        if(playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
            const char *candidate = "no-single-stage";
            double candidate_ms = 0.0;
            double cache_hit_rate = 0.0;
            vj_el_cache_stats classifier_cache;
            const double source_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_SOURCE,
                                                       diag->cycles);
            const double decode_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_DECODE,
                                                       diag->cycles);
            const double fx_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_FX,
                                                       diag->cycles);
            const double transition_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_TRANSITION,
                                                       diag->cycles);
            const double composite_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_COMPOSITE,
                                                       diag->cycles);
            const double osd_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_OSD,
                                                       diag->cycles);
            const double snapshot_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_SAMPLE_SNAPSHOT,
                                                       diag->cycles);
            const double preview_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_PREVIEW_SNAPSHOT,
                                                       diag->cycles);
            const double copy_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_QUEUE_COPY,
                                                       diag->cycles);
            const double pack_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_SDL_PACK,
                                                       diag->cycles);
            const double upload_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_SDL_UPLOAD,
                                                       diag->cycles);
            const double texture_lock_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_SDL_TEXTURE_LOCK,
                                                       diag->cycles);
            const double texture_unlock_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_SDL_TEXTURE_UNLOCK,
                                                       diag->cycles);
            const double texture_update_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_SDL_TEXTURE_UPDATE,
                                                       diag->cycles);
            const double render_copy_frame_ms =
                veejay_sample_diag_stage_per_cycle_ms(&perf_now, &diag->perf,
                                                       VJ_PERF_STAGE_SDL_RENDER_COPY,
                                                       diag->cycles);
            double source_other_ms = source_frame_ms - decode_frame_ms -
                                     snapshot_frame_ms;
            double upload_other_ms = upload_frame_ms -
                                     texture_lock_frame_ms -
                                     texture_unlock_frame_ms -
                                     texture_update_frame_ms -
                                     render_copy_frame_ms;
            double unattributed_ms;

            if(source_other_ms < 0.0)
                source_other_ms = 0.0;
            if(upload_other_ms < 0.0)
                upload_other_ms = 0.0;

            if(decode_frame_ms > candidate_ms) {
                candidate = "video-decode";
                candidate_ms = decode_frame_ms;
            }
            if(source_other_ms > candidate_ms) {
                candidate = "sample-source/secondary-fetch";
                candidate_ms = source_other_ms;
            }
            if(fx_frame_ms > candidate_ms) {
                candidate = "sample-fx-chain";
                candidate_ms = fx_frame_ms;
            }
            if(transition_frame_ms > candidate_ms) {
                candidate = "sample-transition";
                candidate_ms = transition_frame_ms;
            }
            if(composite_frame_ms > candidate_ms) {
                candidate = "projection/composite";
                candidate_ms = composite_frame_ms;
            }
            if(osd_frame_ms > candidate_ms) {
                candidate = "osd/scene-analysis";
                candidate_ms = osd_frame_ms;
            }
            if(snapshot_frame_ms > candidate_ms) {
                candidate = "sample-source-snapshot";
                candidate_ms = snapshot_frame_ms;
            }
            if(preview_frame_ms > candidate_ms) {
                candidate = "preview-snapshot";
                candidate_ms = preview_frame_ms;
            }
            if(copy_frame_ms > candidate_ms) {
                candidate = "final-queue-copy";
                candidate_ms = copy_frame_ms;
            }
            if(pack_frame_ms > candidate_ms) {
                candidate = "sdl-yuv-pack";
                candidate_ms = pack_frame_ms;
            }
            if(texture_lock_frame_ms > candidate_ms) {
                candidate = "sdl-texture-lock/vulkan-sensitive";
                candidate_ms = texture_lock_frame_ms;
            }
            if(texture_unlock_frame_ms > candidate_ms) {
                candidate = "sdl-texture-unlock/vulkan-sensitive";
                candidate_ms = texture_unlock_frame_ms;
            }
            if(texture_update_frame_ms > candidate_ms) {
                candidate = "sdl-texture-update";
                candidate_ms = texture_update_frame_ms;
            }
            if(render_copy_frame_ms > candidate_ms) {
                candidate = "sdl-render-copy";
                candidate_ms = render_copy_frame_ms;
            }
            if(upload_other_ms > candidate_ms) {
                candidate = "sdl-upload-other";
                candidate_ms = upload_other_ms;
            }
            memset(&classifier_cache, 0, sizeof(classifier_cache));
            if(diag->cache_valid && vj_cache_get_stats(&classifier_cache)) {
                const uint64_t classifier_hits =
                    veejay_sample_diag_delta_u64(classifier_cache.hits,
                                                 diag->cache.hits);
                const uint64_t classifier_misses =
                    veejay_sample_diag_delta_u64(classifier_cache.misses,
                                                 diag->cache.misses);
                if(classifier_hits + classifier_misses > 0)
                    cache_hit_rate = 100.0 * (double)classifier_hits /
                                     (double)(classifier_hits + classifier_misses);
                if(strncmp(candidate, "video-decode", 12) == 0 &&
                   classifier_misses > classifier_hits)
                    candidate = "video-decode/cache-misses";
            }

            const double budget_ms = perf_now.budget_ns > 0 ?
                                     veejay_sample_diag_ms(perf_now.budget_ns) :
                                     (info->settings->spvf * 1000.0);
            const double render_avg_ms =
                veejay_sample_diag_avg_ms(diag->render_ns, diag->cycles);
            const double nonproducer_cpu = process_duty > thread_duty ?
                                           process_duty - thread_duty : 0.0;
            const int sdl_is_vulkan =
                strstr(sdl_renderer_name, "vulkan") != NULL ||
                strstr(sdl_renderer_name, "Vulkan") != NULL ||
                strstr(sdl_renderer_name, "VULKAN") != NULL;
            unattributed_ms = render_avg_ms - source_frame_ms - fx_frame_ms -
                              transition_frame_ms - composite_frame_ms -
                              osd_frame_ms - preview_frame_ms - copy_frame_ms;
            if(unattributed_ms < 0.0)
                unattributed_ms = 0.0;
            if(unattributed_ms > candidate_ms) {
                candidate = "unattributed-producer-work";
                candidate_ms = unattributed_ms;
            }

            if(diag->queue_failures || diag->render_failures) {
                candidate = "video-queue-or-render-failure";
                candidate_ms = 0.0;
            }
            else if(expected_rate > 0.0 &&
                    cycle_rate > expected_rate * 1.15) {
                candidate = "sample-producer-rate-overrun";
                candidate_ms = render_avg_ms;
            }
            else if(process_duty >= 100.0 && nonproducer_cpu >= 50.0 &&
                    sdl_is_vulkan &&
                    (texture_lock_count || texture_update_count ||
                     render_count || present_count)) {
                candidate = "vulkan-renderer/driver-worker-cpu";
                candidate_ms = upload_frame_ms;
            }
            else if(process_duty >= 100.0 && nonproducer_cpu >= 50.0 &&
                    strncmp(candidate, "sdl-", 4) == 0)
                candidate = "sdl-renderer/driver-worker-cpu";
            else if(process_duty >= 100.0 && nonproducer_cpu >= 50.0 &&
                    strcmp(candidate, "sample-fx-chain") == 0)
                candidate = "sample-fx-chain/worker-cpu";
            else if(process_duty >= 100.0 && nonproducer_cpu >= 50.0 &&
                    strncmp(candidate, "video-decode", 12) == 0)
                candidate = "video-decode/worker-or-driver-cpu";
            else if(process_duty >= 100.0 &&
                    omp_get_max_threads() > 1 &&
                    thread_duty < 60.0 &&
                    render_avg_ms < budget_ms * 0.60 &&
                    candidate_ms < budget_ms * 0.25) {
                candidate = "parallel/background-worker-cpu";
                candidate_ms = render_avg_ms;
            }

            veejay_msg(process_duty >= 100.0 ?
                           VEEJAY_MSG_WARNING : VEEJAY_MSG_INFO,
                       "[PLAYBACK-DIAG][BOTTLENECK] mode=sample sample=%d candidate=%s candidate_time=%.3fms/frame budget=%.3fms rate=%.2f/%.2ffps process_cpu=%.1f%% producer_thread_cpu=%.1f%% other_threads_cpu=%.1f%% osd_render=%.3fms frame_cost[source=%.3f decode=%.3f source_other=%.3f fx=%.3f snapshot=%.3f copy=%.3f unattributed=%.3f sdl=%.3f/%.3f] renderer=%s upload_path=%s present_wait=%.3fms cache_hit=%.1f%% audio_check=%.3f/%.3f/%.3fms",
                       sample_id,
                       candidate,
                       candidate_ms,
                       budget_ms,
                       cycle_rate,
                       expected_rate,
                       process_duty,
                       thread_duty,
                       nonproducer_cpu,
                       render_avg_ms,
                       source_frame_ms,
                       decode_frame_ms,
                       source_other_ms,
                       fx_frame_ms,
                       snapshot_frame_ms,
                       copy_frame_ms,
                       unattributed_ms,
                       pack_frame_ms,
                       upload_frame_ms,
                       sdl_renderer_name,
                       sdl_upload_path,
                       present_ms,
                       cache_hit_rate,
                       audio_decode_ms,
                       audio_write_ms,
                       audio_pace_ms);
        }
    }

    memset(&cache_now, 0, sizeof(cache_now));
    if(diag->cache_valid && vj_cache_get_stats(&cache_now)) {
        const uint64_t requests = veejay_sample_diag_delta_u64(cache_now.requests, diag->cache.requests);
        const uint64_t hits = veejay_sample_diag_delta_u64(cache_now.hits, diag->cache.hits);
        const uint64_t misses = veejay_sample_diag_delta_u64(cache_now.misses, diag->cache.misses);
        const uint64_t admissions = veejay_sample_diag_delta_u64(cache_now.admissions, diag->cache.admissions);
        const uint64_t bypasses = veejay_sample_diag_delta_u64(cache_now.bypasses, diag->cache.bypasses);
        const uint64_t evictions = veejay_sample_diag_delta_u64(cache_now.evictions, diag->cache.evictions);
        const uint64_t purges = veejay_sample_diag_delta_u64(cache_now.purges, diag->cache.purges);
        const double hit_rate = (hits + misses) ?
            (100.0 * (double)hits / (double)(hits + misses)) : 0.0;

        veejay_msg(VEEJAY_MSG_INFO,
                   "[PLAYBACK-DIAG][CACHE] mode=%s sample=%d requests=%llu hits=%llu misses=%llu hit_rate=%.1f%% admissions=%llu bypasses=%llu evictions=%llu purges=%llu resident=%ld/%ld owners=%ld",
                   veejay_sample_diag_mode_name(playback_mode),
                   sample_id,
                   (unsigned long long)requests,
                   (unsigned long long)hits,
                   (unsigned long long)misses,
                   hit_rate,
                   (unsigned long long)admissions,
                   (unsigned long long)bypasses,
                   (unsigned long long)evictions,
                   (unsigned long long)purges,
                   cache_now.size,
                   cache_now.usable_capacity,
                   cache_now.owner_count);
    }

    veejay_sample_video_diag_reset(diag, info, sample_id,
                                   playback_mode, now_ns);
}

static void veejay_sample_thread_diag_note(veejay_t *info,
                                           veejay_sample_thread_diag_t *diag,
                                           const char *role,
                                           uint64_t now_ns,
                                           uint64_t cycle_ns,
                                           uint64_t blocked_ns)
{
    const uint64_t interval_ns = veejay_sample_diag_interval_ns();
    int sample_id;
    int playback_mode;

    if(!info->uc || !diag || !role ||
       !veejay_sample_diag_enabled())
        return;

    playback_mode = info->uc->playback_mode;
    if(playback_mode != VJ_PLAYBACK_MODE_PLAIN &&
       playback_mode != VJ_PLAYBACK_MODE_SAMPLE)
        return;
    sample_id = playback_mode == VJ_PLAYBACK_MODE_SAMPLE ?
                info->uc->sample_id : 0;
    if(diag->window_start_ns == 0 || diag->sample_id != sample_id ||
       diag->playback_mode != playback_mode ||
       (diag->last_note_ns > 0 && now_ns - diag->last_note_ns > interval_ns * 5ULL)) {
        memset(diag, 0, sizeof(*diag));
        diag->sample_id = sample_id;
        diag->playback_mode = playback_mode;
        diag->window_start_ns = now_ns;
        diag->thread_cpu_start_ns = veejay_sample_diag_thread_cpu_ns();
    }

    diag->last_note_ns = now_ns;
    diag->cycles++;
    diag->cycle_ns += cycle_ns;
    diag->blocked_ns += blocked_ns;
    if(cycle_ns > diag->cycle_max_ns)
        diag->cycle_max_ns = cycle_ns;

    if(now_ns - diag->window_start_ns >= interval_ns) {
        const uint64_t wall_ns = now_ns - diag->window_start_ns;
        const uint64_t cpu_now = veejay_sample_diag_thread_cpu_ns();
        const uint64_t cpu_ns = veejay_sample_diag_delta_u64(cpu_now,
                                                             diag->thread_cpu_start_ns);
        const double duty = wall_ns ? (100.0 * (double)cpu_ns / (double)wall_ns) : 0.0;

        veejay_msg(VEEJAY_MSG_INFO,
                   "[PLAYBACK-DIAG][%s] mode=%s sample=%d window=%.1fms cycles=%llu thread_cpu=%.1f%% cycle=%.3f/%.3fms blocked=%.3fms",
                   role,
                   veejay_sample_diag_mode_name(playback_mode),
                   sample_id,
                   veejay_sample_diag_ms(wall_ns),
                   (unsigned long long)diag->cycles,
                   duty,
                   veejay_sample_diag_avg_ms(diag->cycle_ns, diag->cycles),
                   veejay_sample_diag_ms(diag->cycle_max_ns),
                   veejay_sample_diag_avg_ms(diag->blocked_ns, diag->cycles));

        memset(diag, 0, sizeof(*diag));
        diag->sample_id = sample_id;
        diag->playback_mode = playback_mode;
        diag->window_start_ns = now_ns;
        diag->last_note_ns = now_ns;
        diag->thread_cpu_start_ns = cpu_now;
    }
}

static void veejay_sample_audio_diag_note(veejay_t *info,
                                          veejay_sample_audio_diag_t *diag,
                                          uint64_t now_ns,
                                          uint64_t total_ns,
                                          uint64_t decode_ns,
                                          uint64_t write_ns,
                                          uint64_t pace_ns,
                                          int retries,
                                          int waits,
                                          int zero_writes,
                                          int short_writes,
                                          int needed,
                                          int decoded,
                                          int written)
{
    const uint64_t interval_ns = veejay_sample_diag_interval_ns();
    int sample_id;
    int playback_mode;

    if(!info->uc || !diag ||
       !veejay_sample_diag_enabled())
        return;

    playback_mode = info->uc->playback_mode;
    if(playback_mode != VJ_PLAYBACK_MODE_PLAIN &&
       playback_mode != VJ_PLAYBACK_MODE_SAMPLE)
        return;
    sample_id = playback_mode == VJ_PLAYBACK_MODE_SAMPLE ?
                info->uc->sample_id : 0;
    if(diag->window_start_ns == 0 || diag->sample_id != sample_id ||
       diag->playback_mode != playback_mode ||
       (diag->last_note_ns > 0 && now_ns - diag->last_note_ns > interval_ns * 5ULL)) {
        memset(diag, 0, sizeof(*diag));
        diag->sample_id = sample_id;
        diag->playback_mode = playback_mode;
        diag->window_start_ns = now_ns;
        diag->thread_cpu_start_ns = veejay_sample_diag_thread_cpu_ns();
    }

    diag->last_note_ns = now_ns;
    diag->loops++;
    diag->total_ns += total_ns;
    diag->decode_ns += decode_ns;
    diag->write_ns += write_ns;
    diag->pace_ns += pace_ns;
    diag->retries += retries > 0 ? (uint64_t)retries : 0;
    diag->waits += waits > 0 ? (uint64_t)waits : 0;
    diag->zero_writes += zero_writes > 0 ? (uint64_t)zero_writes : 0;
    diag->short_writes += short_writes > 0 ? (uint64_t)short_writes : 0;
    if(total_ns > diag->total_max_ns) diag->total_max_ns = total_ns;
    if(decode_ns > diag->decode_max_ns) diag->decode_max_ns = decode_ns;
    if(write_ns > diag->write_max_ns) diag->write_max_ns = write_ns;
    diag->needed = needed;
    diag->decoded = decoded;
    diag->written = written;

    if(now_ns - diag->window_start_ns >= interval_ns) {
        const uint64_t wall_ns = now_ns - diag->window_start_ns;
        const uint64_t cpu_now = veejay_sample_diag_thread_cpu_ns();
        const uint64_t cpu_ns = veejay_sample_diag_delta_u64(cpu_now,
                                                             diag->thread_cpu_start_ns);
        const double duty = wall_ns ? (100.0 * (double)cpu_ns / (double)wall_ns) : 0.0;

        veejay_msg(VEEJAY_MSG_INFO,
                   "[PLAYBACK-DIAG][AUDIO] mode=%s sample=%d frame=%lld window=%.1fms loops=%llu thread_cpu=%.1f%% total=%.3f/%.3fms decode=%.3f/%.3fms write=%.3f/%.3fms pace=%.3fms retries=%llu waits=%llu write_err=%llu/%llu io=%d/%d/%d qdepth=%dms sleep=%dms",
                   veejay_sample_diag_mode_name(playback_mode),
                   sample_id,
                   atomic_load_long_long(&info->settings->current_frame_num),
                   veejay_sample_diag_ms(wall_ns),
                   (unsigned long long)diag->loops,
                   duty,
                   veejay_sample_diag_avg_ms(diag->total_ns, diag->loops),
                   veejay_sample_diag_ms(diag->total_max_ns),
                   veejay_sample_diag_avg_ms(diag->decode_ns, diag->loops),
                   veejay_sample_diag_ms(diag->decode_max_ns),
                   veejay_sample_diag_avg_ms(diag->write_ns, diag->loops),
                   veejay_sample_diag_ms(diag->write_max_ns),
                   veejay_sample_diag_avg_ms(diag->pace_ns, diag->loops),
                   (unsigned long long)diag->retries,
                   (unsigned long long)diag->waits,
                   (unsigned long long)diag->zero_writes,
                   (unsigned long long)diag->short_writes,
                   diag->needed,
                   diag->decoded,
                   diag->written,
                   atomic_load_int(&info->settings->audio_osd.last_qdepth_ms),
                   atomic_load_int(&info->settings->audio_osd.last_sleep_ms));

        memset(diag, 0, sizeof(*diag));
        diag->sample_id = sample_id;
        diag->playback_mode = playback_mode;
        diag->window_start_ns = now_ns;
        diag->last_note_ns = now_ns;
        diag->thread_cpu_start_ns = cpu_now;
    }
}

static inline double vj_runtime_master_clock_now_s(veejay_t *info,
                                                   int *uses_audio_clock)
{
    double master_s = 0.0;

    if(uses_audio_clock)
        *uses_audio_clock = 0;

    if(info->ndi_follow_clock && info->uc &&
       info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG &&
       info->uc->sample_id > 0 &&
       vj_tag_get_ndi_clock(info->uc->sample_id, &master_s, NULL))
        return master_s;

#ifdef HAVE_JACK
    if(info->audio == AUDIO_PLAY) {
        video_playback_setup *settings = info->settings;

        /*
         * The audio producer's played-frame counter advances once per JACK
         * process period.  Keep that counter for audio queue accounting, but
         * do not expose its staircase as the video presentation clock.
         */
        master_s = vj_jack_get_clock_time();
        if(master_s <= 0.0)
            master_s = atomic_load_double(&settings->audio_master_s);
        if(master_s <= 0.0)
            master_s = atomic_load_double(&settings->audio_start_offset);

        if(master_s > 0.0) {
            if(uses_audio_clock)
                *uses_audio_clock = 1;
            /* the master limiter delays what is heard by its look-ahead:
               the picture follows */
            return master_s - vj_audio_dyn_latency_s();
        }
    }
#else
    (void)info;
#endif

    return monotonic_now_s();
}

static inline void vj_runtime_publish_audio_clocks(video_playback_setup *settings,
                                                   double hardware_s,
                                                   double queued_s)
{
    double anchor_s;

    anchor_s = atomic_load_double(&settings->audio_start_offset);

    if(hardware_s <= 0.0)
        hardware_s = anchor_s;
    if(queued_s <= 0.0)
        queued_s = hardware_s;

    if(hardware_s > 0.0 && queued_s < hardware_s)
        queued_s = hardware_s;

    atomic_store_double(&settings->audio_master_s, hardware_s);
    atomic_store_double(&settings->audio_queued_s, queued_s);
}


#ifdef HAVE_JACK
static void veejay_track_align_arm_audio_guard(video_playback_setup *settings,
                                               long long now_ms,
                                               int delta_frames,
                                               double media_fps,
                                               const char *reason)
{
    (void)now_ms;

    if(!settings || delta_frames >= -1)
        return;

    if(media_fps <= 0.0)
        media_fps = 25.0;

    atomic_store_long_long(&settings->track_align_audio_guard_until_ms, 0);
    atomic_store_int(&settings->track_align_force_audio_edge_reset, 0);

    const int abs_delta = -delta_frames;
    const double snap_ms = ((double)abs_delta * 1000.0) / media_fps;
    const int guard_ms = vj_clampi((int)(snap_ms + 0.5),
                                   VJ_TRACK_ALIGN_AUDIO_GUARD_BACKWARD_MS,
                                   VJ_TRACK_ALIGN_AUDIO_GUARD_MAX_MS);
    const int guard_blocks = vj_clampi((int)(((double)guard_ms * media_fps / 1000.0) + 0.999),
                                       1,
                                       8);
    const int audio_source = atomic_load_int(&settings->record_audio_source);
    const int sync_mode = atomic_load_int(&settings->audio_sync.mode);
    const int mute = atomic_load_int(&settings->audio_mute);

    vj_perform_audio_source_transition_guard_ex(guard_blocks,
                                                reason ? reason : "track-align-backward-snap",
                                                audio_source,
                                                audio_source,
                                                sync_mode,
                                                mute);
}

#endif

static inline float vj_runtime_clamp_fps(float fps)
{
    return (fps < VJ_DYNAMIC_FPS_MIN) ? VJ_DYNAMIC_FPS_MIN :
           ((fps > VJ_DYNAMIC_FPS_MAX) ? VJ_DYNAMIC_FPS_MAX : fps);
}

static inline double vj_runtime_spvf_from_fps(float fps)
{
    fps = vj_runtime_clamp_fps(fps);

    int fps_2dp = (int)(fps * 100.0f + 0.5f);

    switch (fps_2dp) {
        case 2398:
            return 1001.0 / 24000.0;
        case 2997:
            return 1001.0 / 30000.0;
        case 5994:
            return 1001.0 / 60000.0;
        default:
            return 1.0 / (double) fps;
    }
}


#ifdef HAVE_JACK
static inline double vj_runtime_tempo_follow_correction(video_playback_setup *settings)
{
    int mode;
    int state;
    double correction;
    double max_corr;

    mode = atomic_load_int(&settings->audio_sync.mode);
    if(mode != VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW)
        return 1.0;

    if(!vj_audio_sync_is_enabled(&settings->audio_sync))
        return 1.0;

    state = atomic_load_int(&settings->audio_sync.bridge_state);
    if(state != VJ_AUDIO_SYNC_BRIDGE_STATE_LOCKED &&
       state != VJ_AUDIO_SYNC_BRIDGE_STATE_HOLD)
        return 1.0;

    correction = settings->audio_sync.bridge_last_correction;
    if(correction < 0.25 || correction > 4.0)
        return 1.0;

    max_corr = (double)atomic_load_int(&settings->audio_sync.max_correction_pct) / 100.0;
    if(max_corr < 0.0)
        max_corr = 0.0;
    else if(max_corr > 0.25)
        max_corr = 0.25;

    if(max_corr <= 0.0)
        return 1.0;

    if(correction < 1.0 - max_corr)
        correction = 1.0 - max_corr;
    else if(correction > 1.0 + max_corr)
        correction = 1.0 + max_corr;

    return correction;
}
#endif
static inline double vj_runtime_effective_spvf(video_playback_setup *settings)
{
    double spvf;

    spvf = settings->spvf;
    if(spvf <= 0.0)
        spvf = 1.0 / 25.0;

#ifdef HAVE_JACK
    {
        double tempo_follow = vj_runtime_tempo_follow_correction(settings);
        if(tempo_follow > 0.25 && tempo_follow < 4.0)
            spvf /= tempo_follow;
    }
#endif

    if(spvf <= 0.0)
        spvf = 1.0 / 25.0;

    return spvf;
}

static inline double vj_runtime_target_time_s(video_playback_setup *settings, long long frame)
{
    double epoch_s = atomic_load_double(&settings->fps_epoch_s);
    long long epoch_frame = atomic_load_long_long(&settings->fps_epoch_frame);
    double spvf = vj_runtime_effective_spvf(settings);

    if (epoch_s <= 0.0) {
        double anchor = atomic_load_double(&settings->audio_start_offset);
        epoch_s = (anchor > 0.0) ? anchor : monotonic_now_s();
    }

    return epoch_s + ((double)(frame - epoch_frame) * spvf);
}

static void vj_runtime_reanchor_clock(veejay_t *info,
                                      long long frame,
                                      const char *reason)
{
    video_playback_setup *settings;
    double master_s;
    long long master_frame;
    long long requested_frame;
    long long anchor_frame;
    int using_audio_clock = 0;

    settings = info->settings;

    if(frame < 0)
        frame = atomic_load_long_long(&settings->current_frame_num);
    if(frame < 0)
        frame = 0;

    requested_frame = frame;

    master_frame = atomic_load_long_long(&settings->master_frame_num);
    master_s = vj_runtime_master_clock_now_s(info, &using_audio_clock);

    anchor_frame = (master_frame >= 0) ? master_frame : requested_frame;

    /*
     * When the video clock is on time, it keeps its phase: the next tick
     * keeps its time and the frames already queued stay valid.  Anchoring
     * the next tick at 'now' instead would pull it forward by up to a frame
     * period, so two ticks render back to back and the picture repeats a
     * frame at every speed change (and at every ping-pong turn in the sync
     * modes that re-anchor there).  A clock that is more than a frame off
     * is still pulled to 'now'.
     */
    if(master_frame >= 0 && atomic_load_double(&settings->fps_epoch_s) > 0.0) {
        const double spvf = vj_runtime_effective_spvf(settings);
        const double tick_s = vj_runtime_target_time_s(settings, master_frame);

        if(tick_s >= master_s - spvf && tick_s <= master_s + 1.5 * spvf) {
            atomic_store_double(&settings->fps_epoch_s, tick_s);
            atomic_store_long_long(&settings->fps_epoch_frame, master_frame);
            return;
        }
    }

    atomic_store_double(&settings->fps_epoch_s, master_s);
    atomic_store_long_long(&settings->fps_epoch_frame, anchor_frame);
    __atomic_add_fetch(&settings->video_present_epoch, 1, __ATOMIC_RELEASE);
}

static void vj_runtime_update_frame_fps(veejay_t *info, float fps)
{
    video_playback_setup *settings = info->settings;

    if (info->effect_frame1) info->effect_frame1->fps = fps;
    if (info->effect_frame2) info->effect_frame2->fps = fps;
    if (info->effect_frame3) info->effect_frame3->fps = fps;
    if (info->effect_frame4) info->effect_frame4->fps = fps;

    for (int i = 0; i < VIDEO_QUEUE_LEN; i++) {
        if (settings->buffers[i])
            settings->buffers[i]->fps = fps;
    }
}

static inline void
vj_spin_until_absolute_deadline(const struct timespec *deadline,
                                double pause_cost_ns)
{
    struct timespec now;

    long long deadline_ns =
        (long long)deadline->tv_sec * 1000000000LL + deadline->tv_nsec;

    long long pause_ns = (long long)pause_cost_ns;
    if(pause_ns <= 0)
        pause_ns = 1;

    const long long pause_ns_x2 = pause_ns * 2;

    for (;;) {

        clock_gettime(CLOCK_MONOTONIC, &now);

        long long now_ns =
            (long long)now.tv_sec * 1000000000LL + now.tv_nsec;

        long long remaining_ns = deadline_ns - now_ns;

        if (remaining_ns <= 0)
            break;

        int spin_batch = (remaining_ns > (pause_ns_x2 * 128)) ?
                         128 : (int)(remaining_ns / pause_ns_x2);
        if(spin_batch < 1)
            spin_batch = 1;

        for (int i = 0; i < spin_batch; ++i) {
#if defined(__i386__) || defined(__x86_64__)
            __builtin_ia32_pause();
#elif defined(__arm__) || defined(__aarch64__)
            __asm__ volatile("yield");
#endif
        }
    }
}

void usleep_accurate(long long usec, video_playback_setup *settings)
{
    if (usec <= 0) return;

    struct timespec start, deadline;
    clock_gettime(CLOCK_MONOTONIC, &start);

    const long long target_ns    = usec * 1000LL;
    const long long threshold_ns =
        atomic_load_long_long(&settings->clock_overshoot);

    const long long target_sec  = target_ns / 1000000000LL;
    const long long target_rem  = target_ns - target_sec * 1000000000LL;

    deadline.tv_sec  = start.tv_sec + target_sec;
    deadline.tv_nsec = start.tv_nsec + target_rem;
    if (deadline.tv_nsec >= 1000000000LL) {
        deadline.tv_nsec -= 1000000000LL;
        deadline.tv_sec++;
    }

    if (target_ns > threshold_ns) {
        const long long sleep_ns = target_ns - threshold_ns;

        const long long sleep_sec = sleep_ns / 1000000000LL;
        const long long sleep_rem = sleep_ns - sleep_sec * 1000000000LL;

        struct timespec req = { .tv_sec = sleep_sec, .tv_nsec = sleep_rem };
        struct timespec rem;

        while (nanosleep(&req, &rem) == -1) {
            if(errno != EINTR )
                break;
            if (atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP) return;
            req = rem;
        }
    }

    vj_spin_until_absolute_deadline(
        &deadline, atomic_load_double(&settings->pause_cost_ns));
}

static inline void usleep_hybrid(long long usec, video_playback_setup *settings)
{
    if (usec <= 0)
        return;

    struct timespec now, deadline;
    clock_gettime(CLOCK_MONOTONIC, &now);

    long long target_ns = usec * 1000LL;

    deadline.tv_sec  = now.tv_sec  + target_ns / 1000000000LL;
    deadline.tv_nsec = now.tv_nsec + target_ns % 1000000000LL;

    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_nsec -= 1000000000L;
        deadline.tv_sec++;
    }

    while (clock_nanosleep(CLOCK_MONOTONIC,
                           TIMER_ABSTIME,
                           &deadline,
                           NULL) == EINTR)
    {
        if (atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP)
            return;
    }
}


static void veejay_seek(veejay_t *info, int speed, int max_sfd)
{
    video_playback_setup *settings =
        (video_playback_setup *)info->settings;

    atomic_store_int(&settings->audio_slice, 0);
    atomic_store_int(&settings->audio_slice_len, max_sfd);
    atomic_store_int(&settings->audio_flush_request, 1);
}


#ifdef HAVE_JACK
static int veejay_audio_sync_activate_sample_profile(veejay_t *info, int sample_id, long current_frame, int force);
static void veejay_audio_sync_leave_external_playback(veejay_t *info);
static void veejay_audio_sync_route_tick(veejay_t *info);
static void veejay_audio_sync_route_resume(veejay_t *info, int sample_id);
static void veejay_audio_sync_route_borrow(veejay_t *info);

/*
 * Serializes the code that hands the audio sync engine between the global
 * audio commands and the sample routes: the VIMS thread (sample select,
 * seeks, route and global audio commands) and the audio producer (route
 * follow, arming at the switch frame). Recursive: arming re-enters through
 * the release and activate helpers. The producer only tries the lock in
 * its per block route follow and does that work the next block when busy.
 */
static pthread_mutex_t veejay_audio_route_mutex;
static pthread_once_t veejay_audio_route_mutex_once = PTHREAD_ONCE_INIT;

static void veejay_audio_route_mutex_init(void)
{
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&veejay_audio_route_mutex, &attr);
    pthread_mutexattr_destroy(&attr);
}

static void veejay_audio_route_lock(void)
{
    pthread_once(&veejay_audio_route_mutex_once, veejay_audio_route_mutex_init);
    pthread_mutex_lock(&veejay_audio_route_mutex);
}

static int veejay_audio_route_trylock(void)
{
    pthread_once(&veejay_audio_route_mutex_once, veejay_audio_route_mutex_init);
    return pthread_mutex_trylock(&veejay_audio_route_mutex) == 0;
}

static void veejay_audio_route_unlock(void)
{
    pthread_mutex_unlock(&veejay_audio_route_mutex);
}

static long veejay_audio_route_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + (long)(ts.tv_nsec / 1000000L);
}
static int veejay_audio_sync_current_sample_profile_mode(veejay_t *info, int *sample_id, int *source, int *profile);
int veejay_audio_sync_set_external_jack(veejay_t *info, int mode, int channels);

static int veejay_sample_audio_sync_mode_to_vj_mode(int mode)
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

static int veejay_sample_audio_sync_mode_is_track_align(int mode)
{
    return mode == SAMPLE_AUDIO_SYNC_TRACK_ALIGN;
}
static int veejay_track_align_current_clip_active(veejay_t *info)
{
    video_playback_setup *settings;



    settings = info->settings;

    if(!vj_audio_sync_is_enabled(&settings->audio_sync))
        return 0;
    if(atomic_load_int(&settings->audio_sync.mode) != VJ_AUDIO_SYNC_MODE_TRACK_ALIGN)
        return 0;
    if(vj_audio_sync_get_target_mode(&settings->audio_sync) != VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP)
        return 0;

    return 1;
}

static double veejay_track_align_media_fps(veejay_t *info)
{
    editlist *el = NULL;

    if(info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        el = sample_get_editlist(info->uc->sample_id);
    if(!el)
        el = info->current_edit_list ? info->current_edit_list : info->edit_list;

    if(el && el->video_fps > 0.0)
        return (double)el->video_fps;
    if(info->settings && info->settings->output_fps > 0.0f)
        return (double)info->settings->output_fps;

    return 25.0;
}

static double veejay_track_align_transport_fps(veejay_t *info)
{
    video_playback_setup *settings;
    double fps;

    settings = info->settings;
    fps = (double)settings->output_fps;
    if(fps <= 0.0) {
        double media_fps = veejay_track_align_media_fps(info);
        double runtime_rate = atomic_load_double(&settings->runtime_playback_rate);

        if(runtime_rate <= 0.0)
            runtime_rate = 1.0;

        fps = media_fps * runtime_rate;
    }

    return vj_clampd(fps, 1.0, 240.0);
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

static int veejay_track_align_current_sfd(veejay_t *info);

static int veejay_track_align_fps_close(double fps, double source_fps)
{
    double tol;
    double diff;

    if(source_fps <= 0.0)
        source_fps = 25.0;
    if(fps <= 0.0)
        return 0;

    diff = fabs(fps - source_fps);
    tol = vj_clampd(source_fps * VJ_TRACK_ALIGN_NORMAL_FPS_REL_TOL,
                    VJ_TRACK_ALIGN_NORMAL_FPS_ABS_TOL,
                    VJ_TRACK_ALIGN_NORMAL_FPS_MAX_TOL);

    return diff <= tol;
}

static int veejay_track_align_current_sfd(veejay_t *info)
{
    video_playback_setup *settings;
    int sfd = 1;

    settings = info->settings;

    if(info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
        int id = info->uc->sample_id;
        if(id >= 0)
            sfd = sample_get_framedup(id);
    }
    else {
        sfd = settings->sfd > 0 ? settings->sfd : info->sfd;
    }

    if(sfd <= 0)
        sfd = 1;

    return sfd;
}

static int veejay_track_align_is_normal_values(veejay_t *info,
                                               int speed,
                                               int sfd,
                                               double fps)
{
    double source_fps;

    if(!veejay_track_align_current_clip_active(info))
        return 0;

    if(speed != 1)
        return 0;

    if(sfd > 1)
        return 0;

    source_fps = veejay_track_align_media_fps(info);
    return veejay_track_align_fps_close(fps, source_fps);
}

static int veejay_track_align_is_normal_transport(veejay_t *info)
{
    video_playback_setup *settings;



    settings = info->settings;
    return veejay_track_align_is_normal_values(info,
                                               atomic_load_int(&settings->current_playback_speed),
                                               veejay_track_align_current_sfd(info),
                                               veejay_track_align_transport_fps(info));
}

static double veejay_track_align_audio_now_s(video_playback_setup *settings)
{
    double audio_s;

    if(!settings)
        return monotonic_now_s();

    audio_s = atomic_load_double(&settings->audio_master_s);
    if(audio_s <= 0.0)
        audio_s = monotonic_now_s();

    return audio_s;
}

static void veejay_track_align_integrate_linear_active(veejay_t *info, const char *reason)
{
    video_playback_setup *settings;
    double now_audio_s;
    double anchor_audio_s;
    double source_fps;
    double elapsed_s;
    double frames_accum;

    settings = info->settings;
    if(!atomic_load_int(&settings->track_align_linear_active))
        return;

    now_audio_s = veejay_track_align_audio_now_s(settings);
    anchor_audio_s = atomic_load_double(&settings->track_align_linear_anchor_audio_s);
    if(anchor_audio_s <= 0.0)
        anchor_audio_s = now_audio_s;

    source_fps = atomic_load_double(&settings->track_align_linear_segment_fps);
    if(source_fps <= 0.0)
        source_fps = veejay_track_align_media_fps(info);

    elapsed_s = vj_clampd(now_audio_s - anchor_audio_s, 0.0, 300.0);
    frames_accum = elapsed_s * source_fps;

    atomic_store_double(&settings->track_align_linear_frame_accum, frames_accum);
    atomic_store_double(&settings->track_align_linear_segment_audio_s, now_audio_s);
}

static void veejay_track_align_bump_reacquire(veejay_t *info, const char *reason)
{
    video_playback_setup *settings;
    int seq;

    if(!veejay_track_align_current_clip_active(info))
        return;

    settings = info->settings;
    vj_audio_sync_track_align_reset_acquisition(&settings->audio_sync);
    seq = atomic_load_int(&settings->track_align_reacquire_seq) + 1;
    atomic_store_int(&settings->track_align_reacquire_seq, seq);

}

static void veejay_track_align_note_position_discontinuity(veejay_t *info,
                                                           long long frame,
                                                           const char *reason)
{
    video_playback_setup *settings;
    double audio_s;
    double source_fps;
    int mode;
    int id;

    if(!veejay_track_align_current_clip_active(info))
        return;

    settings = info->settings;
    if(!atomic_load_int(&settings->track_align_linear_active))
        return;

    audio_s = veejay_track_align_audio_now_s(settings);
    source_fps = veejay_track_align_media_fps(info);
    mode = info->uc ? info->uc->playback_mode : -1;
    id = info->uc ? info->uc->sample_id : -1;

    atomic_store_long_long(&settings->track_align_linear_anchor_frame, frame);
    atomic_store_double(&settings->track_align_linear_anchor_audio_s, audio_s);
    atomic_store_double(&settings->track_align_linear_segment_audio_s, audio_s);
    atomic_store_double(&settings->track_align_linear_segment_fps, source_fps);
    atomic_store_double(&settings->track_align_linear_frame_accum, 0.0);
    atomic_store_int(&settings->track_align_linear_mode, mode);
    atomic_store_int(&settings->track_align_linear_id, id);

    veejay_track_align_bump_reacquire(info, reason ? reason : "position-jump");

}

static void veejay_track_align_note_departure(veejay_t *info, const char *reason)
{
    video_playback_setup *settings;
    long long frame;
    double audio_s;
    int mode;
    int id;

    if(!veejay_track_align_current_clip_active(info))
        return;

    settings = info->settings;
    frame = atomic_load_long_long(&settings->current_frame_num);
    if(frame < 0)
        frame = atomic_load_long_long(&settings->master_frame_num);
    if(frame < 0)
        frame = 0;

    audio_s = atomic_load_double(&settings->audio_master_s);
    if(audio_s <= 0.0)
        audio_s = monotonic_now_s();

    mode = info->uc ? info->uc->playback_mode : -1;
    id = info->uc ? info->uc->sample_id : -1;

    atomic_store_long_long(&settings->track_align_linear_anchor_frame, frame);
    atomic_store_double(&settings->track_align_linear_anchor_audio_s, audio_s);
    atomic_store_double(&settings->track_align_linear_segment_audio_s, audio_s);
    atomic_store_double(&settings->track_align_linear_segment_fps,
                        veejay_track_align_media_fps(info));
    atomic_store_double(&settings->track_align_linear_frame_accum, 0.0);
    atomic_store_int(&settings->track_align_linear_mode, mode);
    atomic_store_int(&settings->track_align_linear_id, id);
    atomic_store_int(&settings->track_align_linear_active, 1);

    veejay_track_align_bump_reacquire(info, reason ? reason : "depart-normal");

}

static void veejay_track_align_note_return(veejay_t *info, const char *reason)
{
    video_playback_setup *settings;
    long long anchor_frame;
    long long cur_frame;
    long long estimated;
    double anchor_audio_s;
    double now_audio_s;
    double elapsed_s;
    double fps;
    int mode;
    int id;
    int anchor_mode;
    int anchor_id;

    if(!veejay_track_align_current_clip_active(info))
        return;

    settings = info->settings;
    if(!atomic_load_int(&settings->track_align_linear_active)) {
        veejay_track_align_bump_reacquire(info, reason ? reason : "return-normal");
        return;
    }

    mode = info->uc ? info->uc->playback_mode : -1;
    id = info->uc ? info->uc->sample_id : -1;
    anchor_mode = atomic_load_int(&settings->track_align_linear_mode);
    anchor_id = atomic_load_int(&settings->track_align_linear_id);

    if(mode != anchor_mode || id != anchor_id) {
        atomic_store_int(&settings->track_align_linear_active, 0);
        veejay_track_align_bump_reacquire(info, "return-normal-new-clip");
        return;
    }

    anchor_frame = atomic_load_long_long(&settings->track_align_linear_anchor_frame);
    anchor_audio_s = atomic_load_double(&settings->track_align_linear_anchor_audio_s);

    veejay_track_align_integrate_linear_active(info, reason ? reason : "return-normal");

    now_audio_s = veejay_track_align_audio_now_s(settings);
    elapsed_s = now_audio_s - anchor_audio_s;
    if(elapsed_s < 0.0)
        elapsed_s = 0.0;
    if(elapsed_s > 300.0)
        elapsed_s = 300.0;

    fps = atomic_load_double(&settings->track_align_linear_segment_fps);
    if(fps <= 0.0)
        fps = veejay_track_align_media_fps(info);
    {
        double frames_accum = atomic_load_double(&settings->track_align_linear_frame_accum);
        if(frames_accum < 0.0)
            frames_accum = 0.0;
        estimated = anchor_frame + (long long)(frames_accum + 0.5);
    }
    cur_frame = atomic_load_long_long(&settings->current_frame_num);

    atomic_store_int(&settings->track_align_linear_active, 0);

    if(cur_frame < 0)
        cur_frame = estimated;

    if(estimated != cur_frame) {
        veejay_msg(VEEJAY_MSG_INFO,
                   "[TRACK-ALIGN] source-clock reanchor on normal playback: frame %lld -> %lld (elapsed=%.3fs source_fps=%.3f reason=%s)",
                   cur_frame,
                   estimated,
                   elapsed_s,
                   fps,
                   reason ? reason : "return-normal");
        veejay_track_align_arm_audio_guard(settings,
                                           monotonic_now_ms(),
                                           (int)(estimated - cur_frame),
                                           fps,
                                           "runtime-fps-reanchor");
        veejay_set_frame(info, (long)estimated);
    }

    veejay_track_align_bump_reacquire(info, reason ? reason : "return-normal");
}

static void veejay_track_align_note_normal_state(veejay_t *info,
                                                 int was_normal,
                                                 int is_normal,
                                                 const char *reason)
{
    if(was_normal && !is_normal)
        veejay_track_align_note_departure(info, reason ? reason : "depart-normal");
    else if(!was_normal && is_normal)
        veejay_track_align_note_return(info, reason ? reason : "return-normal");
}
#endif

static void	veejay_reset_el_buffer( veejay_t *info );

void veejay_change_state(veejay_t * info, int new_state)
{
	video_playback_setup *settings = info->settings;
	atomic_store_int(&settings->state, new_state);
}

/*
 * Recovery files are written next to their final name and renamed into place
 * once complete.  A crash, a hang killed by the crash watchdog or a full disk
 * while writing leaves a stray ".part" file, never a truncated recovery file
 * that a supervisor such as veejay-director would try to restart from.
 */
static int veejay_recovery_commit(const char *part, const char *final, int written)
{
    if(written && rename(part, final) == 0)
        return 1;
    (void) unlink(part);
    return 0;
}

int veejay_write_recovery_files(veejay_t *info)
{
    char recover_samples[PATH_MAX];
    char recover_edl[PATH_MAX];
    char part_samples[PATH_MAX + 8];
    char part_edl[PATH_MAX + 8];
    pid_t my_pid;
    int ns;
    int ne;
    int re = 0;
    int rs = 0;

    if(!info->homedir || !info->uc)
        return 0;

    if(__atomic_load_n(&veejay_recovery_complete_, __ATOMIC_ACQUIRE))
        return 3;

    if(__atomic_exchange_n(&veejay_recovery_in_progress_, 1, __ATOMIC_ACQ_REL))
        return 0;

    if(__atomic_load_n(&veejay_recovery_complete_, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&veejay_recovery_in_progress_, 0, __ATOMIC_RELEASE);
        return 3;
    }
    my_pid = getpid();

    ns = snprintf(recover_samples, sizeof(recover_samples),
                  "%s/recovery/recovery_samplelist_p%d.sl",
                  info->homedir, (int)my_pid);
    ne = snprintf(recover_edl, sizeof(recover_edl),
                  "%s/recovery/recovery_editlist_p%d.edl",
                  info->homedir, (int)my_pid);

    if(ne >= 0 && ne < (int)sizeof(recover_edl)) {
        snprintf(part_edl, sizeof(part_edl), "%s.part", recover_edl);
        re = veejay_recovery_commit(part_edl, recover_edl,
                                    veejay_save_all(info, part_edl, 0, -1));
    }
    else
        veejay_msg(VEEJAY_MSG_ERROR, "Recovery Editlist path is too long");

    if(ns >= 0 && ns < (int)sizeof(recover_samples)) {
        snprintf(part_samples, sizeof(part_samples), "%s.part", recover_samples);
        rs = veejay_recovery_commit(part_samples, recover_samples,
                                    sample_writeToFile(part_samples, info->composite, info->seq, info->font,
                                                       info->uc->sample_id, info->uc->playback_mode));
    } else {
        veejay_msg(VEEJAY_MSG_ERROR, "Recovery Samplelist path is too long");
    }

    if(rs)
        veejay_msg(VEEJAY_MSG_WARNING, "Saved Samplelist to %s", recover_samples);
    else
        veejay_msg(VEEJAY_MSG_WARNING, "Unable to save recovery Samplelist");

    if(re)
        veejay_msg(VEEJAY_MSG_WARNING, "Saved Editlist to %s", recover_edl);
    else
        veejay_msg(VEEJAY_MSG_WARNING, "Unable to save recovery Editlist");

    if(re && rs)
        __atomic_store_n(&veejay_recovery_complete_, 1, __ATOMIC_RELEASE);

    __atomic_store_n(&veejay_recovery_in_progress_, 0, __ATOMIC_RELEASE);
    return (re ? 1 : 0) | (rs ? 2 : 0);
}

void veejay_change_state_save(veejay_t *info, int new_state)
{
    if(new_state == LAVPLAY_STATE_STOP)
        (void) veejay_write_recovery_files(info);

    veejay_change_state(info, new_state);
}

static inline int playback_dir(int speed)
{
    return (speed > 0) ? 1 : ((speed < 0) ? -1 : 0);
}


VJ_LIB_LOCAL int veejay_video_queue_flush(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    int flushed = 0;

    pthread_mutex_lock(&settings->mutex);
    for (int i = 0; i < VIDEO_QUEUE_LEN; i++) {
        if (settings->states[i] == BUFFER_FILLED) {
            settings->states[i] = BUFFER_FREE;
            flushed++;
        }
    }
    if (flushed > 0)
        pthread_cond_signal(&settings->producer_wait_cv);
    pthread_mutex_unlock(&settings->mutex);

    return flushed;
}

void veejay_transport_epoch_bump(veejay_t *info)
{
    video_playback_setup *settings;
    int current;
    int next;

    settings = info->settings;
    current = __atomic_load_n(&settings->transport_epoch, __ATOMIC_RELAXED);

    do {
        next = (current + 1) & VJ_SEQUENCE_STATUS_TRANSPORT_EPOCH_BITS;
        if(next == 0)
            next = 1;
    } while(!__atomic_compare_exchange_n(&settings->transport_epoch,
                                         &current,
                                         next,
                                         0,
                                         __ATOMIC_RELAXED,
                                         __ATOMIC_RELAXED));
    veejay_video_queue_flush(info);
}

int veejay_transport_epoch_get(veejay_t *info)
{

    return atomic_load_int(&info->settings->transport_epoch);
}

static int veejay_video_mapping_publish(veejay_t *info, long long frame)
{
    video_playback_setup *settings;
    int current;
    int writing;
    int published;



    settings = info->settings;

    for(;;) {
        current = atomic_load_int(&settings->video_mapping_epoch);
        if(current & 1) {
#if defined(__i386__) || defined(__x86_64__)
            __builtin_ia32_pause();
#elif defined(__arm__) || defined(__aarch64__)
            __asm__ volatile("yield");
#endif
            continue;
        }

        writing = (current >= (INT_MAX - 2)) ? 1 : current + 1;
        if(__atomic_compare_exchange_n(&settings->video_mapping_epoch,
                                       &current,
                                       writing,
                                       0,
                                       __ATOMIC_ACQ_REL,
                                       __ATOMIC_ACQUIRE))
            break;
    }

    atomic_store_long_long(&settings->video_mapping_frame, frame);
    published = writing + 1;
    __atomic_store_n(&settings->video_mapping_epoch,
                     published,
                     __ATOMIC_RELEASE);
    return published;
}

static int veejay_video_mapping_snapshot(video_playback_setup *settings,
                                         long long *frame)
{
    int before;
    int after;
    long long target;

    if(!settings) {
        if(frame)
            *frame = 0;
        return 0;
    }

    for(;;) {
        before = atomic_load_int(&settings->video_mapping_epoch);
        if(before & 1)
            continue;
        target = atomic_load_long_long(&settings->video_mapping_frame);
        after = atomic_load_int(&settings->video_mapping_epoch);
        if(before == after && !(after & 1))
            break;
    }

    if(frame)
        *frame = target;
    return after;
}

extern int vj_event_exists(int id);

#define VJ_PATTERN_BANK_SAMPLE   (-1)
#define VJ_PATTERN_BANK_STREAM   (-2)
#define VJ_PATTERN_BANK_SEQUENCE (-3)
#define VJ_PATTERN_COLUMNS       8
#define VJ_PATTERN_ALL_COLUMNS   ((1u << VJ_PATTERN_COLUMNS) - 1u)
#define VJ_PATTERN_MAX_FRAMES    10000000
#define VJ_PATTERN_MESSAGE_MAX   256
#define VJ_PATTERN_TICK_DEDUP_MAX 32

typedef struct {
    int frame;
    int column;
    int vims_id;
    char *message;
} vj_pattern_event_t;

typedef struct {
    int bank;
    int slot;
    int sample_id;
    int sample_type;
    int loop_enabled;
    int loop_start;
    int loop_end;
    vj_pattern_event_t *events;
    int event_count;
    int event_capacity;
} vj_pattern_target_t;

typedef struct {
    int active;
    int bank;
    int slot;
    int frame;
    int source_frame;
    int paused;
    int seeked_while_paused;
    int transport_valid;
    unsigned int transport_epoch;
    int direction;
    int loop_type;
    int loops_remaining;
} vj_pattern_playback_state_t;

typedef struct {
    unsigned int compiled_revision;
    const char *compiled_data;
    size_t compiled_length;
    char compiled_format[VJ_SEQUENCE_PATTERN_FORMAT_MAX];
    unsigned int enabled_columns_mask;
    vj_pattern_target_t *targets;
    int target_count;
    int target_capacity;
    vj_pattern_playback_state_t source_state;
    vj_pattern_playback_state_t cell_state;
    vj_pattern_playback_state_t bank_state;
    unsigned int transport_epoch;
    int transport_valid;
    int bank_tick_valid;
    int bank_tick_bank;
    int bank_tick_slot;
    long long bank_tick_frame;
    int replaying;
    int master_missing_reported;
    int tick_transport_changed;
    int tick_transport_cutoff_frame;
    int tick_transport_reverse;
    int tick_transport_rebase;
    int tick_transport_mode;
    int tick_transport_source_id;
    int tick_dedup_count;
    int tick_dedup_ids[VJ_PATTERN_TICK_DEDUP_MAX];
    const char *tick_dedup_messages[VJ_PATTERN_TICK_DEDUP_MAX];
} vj_pattern_runtime_t;

static int vj_pattern_int_compare(const void *a, const void *b)
{
    const vj_pattern_event_t *ea = (const vj_pattern_event_t*)a;
    const vj_pattern_event_t *eb = (const vj_pattern_event_t*)b;

    if(ea->frame != eb->frame)
        return (ea->frame > eb->frame) - (ea->frame < eb->frame);
    return (ea->column > eb->column) - (ea->column < eb->column);
}

static void vj_pattern_state_reset(vj_pattern_playback_state_t *state)
{
    if(!state)
        return;

    memset(state, 0, sizeof(*state));
    state->bank = INT_MIN;
    state->slot = -1;
    state->frame = -1;
    state->source_frame = -1;
}

static void vj_pattern_target_clear(vj_pattern_target_t *target)
{
    if(!target)
        return;

    for(int i = 0; i < target->event_count; i++)
        free(target->events[i].message);
    free(target->events);
    memset(target, 0, sizeof(*target));
}

static void vj_pattern_runtime_clear_document(vj_pattern_runtime_t *runtime)
{
    if(!runtime)
        return;

    for(int i = 0; i < runtime->target_count; i++)
        vj_pattern_target_clear(&runtime->targets[i]);
    if(runtime->targets)
        free(runtime->targets);
    runtime->targets = NULL;
    runtime->target_count = 0;
    runtime->target_capacity = 0;
    runtime->enabled_columns_mask = VJ_PATTERN_ALL_COLUMNS;
}

static void vj_pattern_runtime_free(void *ptr)
{
    vj_pattern_runtime_t *runtime = (vj_pattern_runtime_t*)ptr;

    if(!runtime)
        return;

    vj_pattern_runtime_clear_document(runtime);
    free(runtime);
}

static vj_pattern_runtime_t *vj_pattern_runtime_get(sequencer_t *seq)
{
    vj_pattern_runtime_t *runtime;

    if(!seq)
        return NULL;

    runtime = (vj_pattern_runtime_t*)seq->vims_pattern_runtime;
    if(runtime)
        return runtime;

    runtime = (vj_pattern_runtime_t*)vj_calloc(sizeof(*runtime));
    if(!runtime)
        return NULL;

    runtime->compiled_revision = UINT_MAX;
    runtime->enabled_columns_mask = VJ_PATTERN_ALL_COLUMNS;
    runtime->bank_tick_bank = -1;
    runtime->bank_tick_slot = -1;
    vj_pattern_state_reset(&runtime->source_state);
    vj_pattern_state_reset(&runtime->cell_state);
    vj_pattern_state_reset(&runtime->bank_state);
    seq->vims_pattern_runtime = runtime;
    return runtime;
}

static int vj_pattern_base64_value(unsigned char c)
{
    if(c >= 'A' && c <= 'Z') return c - 'A';
    if(c >= 'a' && c <= 'z') return c - 'a' + 26;
    if(c >= '0' && c <= '9') return c - '0' + 52;
    if(c == '+') return 62;
    if(c == '/') return 63;
    return -1;
}

static unsigned char *vj_pattern_base64_decode(const char *text,
                                                size_t text_len,
                                                size_t *decoded_len)
{
    unsigned char *out;
    size_t padding = 0;
    size_t out_len;
    size_t oi = 0;

    if(decoded_len)
        *decoded_len = 0;
    if(!text || (text_len & 3u) != 0)
        return NULL;

    if(text_len > 0 && text[text_len - 1] == '=')
        padding++;
    if(text_len > 1 && text[text_len - 2] == '=')
        padding++;

    out_len = (text_len / 4u) * 3u;
    if(padding > out_len)
        return NULL;
    out_len -= padding;

    out = (unsigned char*)vj_malloc(out_len + 1u);
    if(!out)
        return NULL;

    for(size_t i = 0; i < text_len; i += 4u) {
        int v0 = vj_pattern_base64_value((unsigned char)text[i]);
        int v1 = vj_pattern_base64_value((unsigned char)text[i + 1]);
        int v2 = text[i + 2] == '=' ? 0 :
                 vj_pattern_base64_value((unsigned char)text[i + 2]);
        int v3 = text[i + 3] == '=' ? 0 :
                 vj_pattern_base64_value((unsigned char)text[i + 3]);
        const int last = (i + 4u == text_len);

        if(v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0 ||
           (!last && (text[i + 2] == '=' || text[i + 3] == '=')) ||
           (text[i + 2] == '=' && text[i + 3] != '=') ||
           (text[i + 2] == '=' && (v1 & 0x0f) != 0) ||
           (text[i + 3] == '=' && text[i + 2] != '=' && (v2 & 0x03) != 0))
        {
            free(out);
            return NULL;
        }

        if(oi < out_len)
            out[oi++] = (unsigned char)((v0 << 2) | (v1 >> 4));
        if(oi < out_len)
            out[oi++] = (unsigned char)((v1 << 4) | (v2 >> 2));
        if(oi < out_len)
            out[oi++] = (unsigned char)((v2 << 6) | v3);
    }

    out[out_len] = '\0';
    if(decoded_len)
        *decoded_len = out_len;
    return out;
}

static int vj_pattern_parse_int(const char *text, int *value)
{
    char *end = NULL;
    long parsed;

    if(!text || !*text || !value)
        return 0;

    errno = 0;
    parsed = strtol(text, &end, 10);
    if(errno || end == text || *end != '\0' || parsed < INT_MIN || parsed > INT_MAX)
        return 0;

    *value = (int)parsed;
    return 1;
}

static int vj_pattern_split_fields(char *line, char **fields, int max_fields)
{
    int count = 0;
    char *p = line;

    if(!line || !fields || max_fields < 1)
        return 0;

    fields[count++] = p;
    while(*p && count < max_fields) {
        if(*p == '\t') {
            *p = '\0';
            fields[count++] = p + 1;
        }
        p++;
    }

    return count;
}

static int vj_pattern_target_valid(int bank, int slot)
{
    if(bank == VJ_PATTERN_BANK_SAMPLE || bank == VJ_PATTERN_BANK_STREAM)
        return slot > 0;
    if(bank == VJ_PATTERN_BANK_SEQUENCE)
        return slot >= 0 && slot < VJ_SEQUENCE_BANKS;
    return bank >= 0 && bank < VJ_SEQUENCE_BANKS &&
           slot >= 0 && slot < MAX_SEQUENCES;
}

static int vj_pattern_id_in_list(int id, const int *ids, size_t count)
{
    for(size_t i = 0; i < count; i++)
        if(ids[i] == id)
            return 1;
    return 0;
}

static int vj_pattern_command_allowed(int id)
{
    static const int sequencer_ids[] = {
        VIMS_SEQUENCE_ADD, VIMS_SEQUENCE_DEL, VIMS_SEQUENCE_COPY,
        VIMS_SEQUENCE_QUEUE, VIMS_SEQUENCE_SELECT, VIMS_SEQUENCE_STATUS,
        VIMS_SEQUENCE_CLEAR_ALL, VIMS_SEQUENCE_TIMELINE,
        VIMS_SEQUENCE_PATTERN_GET, VIMS_SEQUENCE_PATTERN_SET,
        VIMS_SEQUENCE_PATTERN_CLEAR, VIMS_SEQUENCE_LIST,
        VIMS_SEQUENCE_LIST_ALL
    };
    static const int automation_ids[] = {
        VIMS_BUNDLE, VIMS_BUNDLE_ADD, VIMS_BUNDLE_DEL,
        VIMS_BUNDLE_FILE, VIMS_BUNDLE_SAVE, VIMS_BUNDLE_CAPTURE,
        VIMS_BUNDLE_START, VIMS_BUNDLE_END, VIMS_BUNDLE_ATTACH_KEY
    };
    static const int source_switch_ids[] = {
        VIMS_SAMPLE_SELECT, VIMS_STREAM_SELECT, VIMS_SET_MODE_AND_GO,
        VIMS_SET_PLAIN_MODE, VIMS_SAMPLE_RAND_START, VIMS_SAMPLE_RAND_STOP
    };
    static const int lifecycle_ids[] = {
        VIMS_SAMPLE_NEW, VIMS_SAMPLE_COPY, VIMS_SAMPLE_DEL,
        VIMS_SAMPLE_DEL_ALL, VIMS_SAMPLE_LOAD_SAMPLELIST,
        VIMS_SAMPLE_LOAD_SAMPLELIST_B64, VIMS_SAMPLE_SAVE_SAMPLELIST,
        VIMS_SAMPLE_SYNC_SAMPLELIST,
        VIMS_SAMPLE_SET_DESCRIPTION, VIMS_STREAM_DELETE,
        VIMS_STREAM_NEW_AVFORMAT, VIMS_STREAM_NEW_CALI,
        VIMS_STREAM_NEW_CLONE, VIMS_STREAM_NEW_COLOR,
        VIMS_STREAM_NEW_GENERATOR, VIMS_STREAM_NEW_MCAST,
        VIMS_STREAM_NEW_SHARED, VIMS_STREAM_NEW_UNICAST,
        VIMS_STREAM_NEW_V4L, VIMS_STREAM_NEW_Y4M,
        VIMS_STREAM_SET_BUFFER_LENGTH, VIMS_STREAM_SET_LENGTH
    };
    static const int project_ids[] = {
        VIMS_SAMPLE_SET_START, VIMS_SAMPLE_SET_END, VIMS_SAMPLE_SET_MARKER,
        VIMS_SAMPLE_SET_MARKER_START, VIMS_SAMPLE_SET_MARKER_END,
        VIMS_SAMPLE_CLEAR_MARKER, VIMS_SAMPLE_GROW_MARKER,
        VIMS_SAMPLE_SHRINK_MARKER, VIMS_EDITLIST_ADD,
        VIMS_EDITLIST_ADD_SAMPLE, VIMS_EDITLIST_COPY,
        VIMS_EDITLIST_CROP, VIMS_EDITLIST_CUT, VIMS_EDITLIST_DEL,
        VIMS_EDITLIST_PASTE_AT, VIMS_EDITLIST_MOVE_RANGE,
        VIMS_EDITLIST_SAVE, VIMS_EDITLIST_LOAD
    };
    static const int recording_ids[] = {
        VIMS_RECORD_DATAFORMAT, VIMS_RECORD_AUDIO_SOURCE,
        VIMS_SAMPLE_REC_START, VIMS_SAMPLE_REC_STOP,
        VIMS_STREAM_REC_START, VIMS_STREAM_REC_STOP,
        VIMS_STREAM_OFFLINE_REC_START, VIMS_STREAM_OFFLINE_REC_STOP,
        VIMS_VLOOPBACK_START, VIMS_VLOOPBACK_STOP, VIMS_SCREENSHOT,
        VIMS_V4L_CALI, VIMS_V4L_BLACKFRAME, VIMS_EFFECT_SET_BG,
        VIMS_OUTPUT_Y4M_START, VIMS_OUTPUT_Y4M_STOP
    };
    static const int fx_structure_ids[] = {
        VIMS_CHAIN_ENTRY_SWAP, VIMS_CHAIN_SET_ENTRY,
        VIMS_CHAIN_ENTRY_BEAT_PARAM, VIMS_CHAIN_ENTRY_BEAT_TOGGLE,
        VIMS_SAMPLE_KF_CLEAR, VIMS_SAMPLE_KF_RESET,
        VIMS_CHAIN_FOLLOW_FADE
    };
    static const int engine_ids[] = {
        VIMS_FULLSCREEN, VIMS_RESIZE_SDL_SCREEN, VIMS_DEBUG_LEVEL,
        VIMS_BEZERK, VIMS_MESSAGE_FORWARDING, VIMS_SYNC_CORRECTION,
        VIMS_VIDEO_SYNC_START, VIMS_VIDEO_TRANSITION_TAKE,
        VIMS_VIDEO_SYNC_ADJUST,
        VIMS_PROMOTION, VIMS_QUIT, VIMS_CLOSE, VIMS_SUSPEND,
        VIMS_OSD, VIMS_PREVIEW_BW
    };

    if(id <= 0 || id >= VIMS_MAX ||
       (id >= 400 && id < 500) ||
       (id >= VIMS_BUNDLE_START && id <= VIMS_BUNDLE_END))
        return 0;

    if(id == VIMS_VIDEO_TRANSITION_TAKE)
        return vj_event_exists(id);

    if(!vj_event_exists(id))
        return 0;
    if(vj_pattern_id_in_list(id, sequencer_ids, sizeof(sequencer_ids) / sizeof(sequencer_ids[0])) ||
       vj_pattern_id_in_list(id, automation_ids, sizeof(automation_ids) / sizeof(automation_ids[0])) ||
       vj_pattern_id_in_list(id, source_switch_ids, sizeof(source_switch_ids) / sizeof(source_switch_ids[0])) ||
       vj_pattern_id_in_list(id, lifecycle_ids, sizeof(lifecycle_ids) / sizeof(lifecycle_ids[0])) ||
       vj_pattern_id_in_list(id, project_ids, sizeof(project_ids) / sizeof(project_ids[0])) ||
       vj_pattern_id_in_list(id, recording_ids, sizeof(recording_ids) / sizeof(recording_ids[0])) ||
       vj_pattern_id_in_list(id, fx_structure_ids, sizeof(fx_structure_ids) / sizeof(fx_structure_ids[0])) ||
       vj_pattern_id_in_list(id, engine_ids, sizeof(engine_ids) / sizeof(engine_ids[0])))
        return 0;

    return 1;
}

static int vj_pattern_message_valid(const char *message,
                                    size_t message_len,
                                    int expected_id)
{
    char *end = NULL;
    long parsed;
    const char *semicolon;

    if(!message || message_len < 5 || message_len >= VJ_PATTERN_MESSAGE_MAX ||
       message[message_len] != '\0' || memchr(message, '\0', message_len) != NULL)
        return 0;

    while(message_len > 0 && (*message == ' ' || *message == '\t' ||
                              *message == '\r' || *message == '\n')) {
        message++;
        message_len--;
    }

    errno = 0;
    parsed = strtol(message, &end, 10);
    if(errno || end == message || *end != ':' || parsed != expected_id ||
       parsed < 0 || parsed > 9999 || !vj_pattern_command_allowed((int)parsed))
        return 0;

    semicolon = strchr(end + 1, ';');
    if(!semicolon || semicolon != message + message_len - 1)
        return 0;

    return strchr(semicolon + 1, ';') == NULL;
}

static vj_pattern_target_t *vj_pattern_target_find(vj_pattern_runtime_t *runtime,
                                                    int bank,
                                                    int slot,
                                                    int create)
{
    if(!runtime)
        return NULL;

    for(int i = 0; i < runtime->target_count; i++) {
        if(runtime->targets[i].bank == bank && runtime->targets[i].slot == slot)
            return &runtime->targets[i];
    }

    if(!create)
        return NULL;

    if(runtime->target_count >= runtime->target_capacity) {
        int new_capacity = runtime->target_capacity > 0 ? runtime->target_capacity * 2 : 16;
        vj_pattern_target_t *new_targets = (vj_pattern_target_t*)realloc(
            runtime->targets, sizeof(*new_targets) * (size_t)new_capacity);
        if(!new_targets)
            return NULL;
        memset(new_targets + runtime->target_capacity,
               0,
               sizeof(*new_targets) * (size_t)(new_capacity - runtime->target_capacity));
        runtime->targets = new_targets;
        runtime->target_capacity = new_capacity;
    }

    vj_pattern_target_t *target = &runtime->targets[runtime->target_count++];
    memset(target, 0, sizeof(*target));
    target->bank = bank;
    target->slot = slot;
    target->sample_id = -1;
    target->sample_type = -1;
    target->loop_start = -1;
    target->loop_end = -1;
    return target;
}

static int vj_pattern_target_add_event(vj_pattern_target_t *target,
                                       int frame,
                                       int column,
                                       int vims_id,
                                       char *message)
{
    if(!target || !message)
        return 0;

    for(int i = 0; i < target->event_count; i++) {
        if(target->events[i].frame == frame && target->events[i].column == column) {
            free(target->events[i].message);
            target->events[i].vims_id = vims_id;
            target->events[i].message = message;
            return 1;
        }
    }

    if(target->event_count >= target->event_capacity) {
        int new_capacity = target->event_capacity > 0 ? target->event_capacity * 2 : 16;
        vj_pattern_event_t *new_events = (vj_pattern_event_t*)realloc(
            target->events, sizeof(*new_events) * (size_t)new_capacity);
        if(!new_events)
            return 0;
        target->events = new_events;
        target->event_capacity = new_capacity;
    }

    vj_pattern_event_t *event = &target->events[target->event_count++];
    event->frame = frame;
    event->column = column;
    event->vims_id = vims_id;
    event->message = message;
    return 1;
}

static int vj_pattern_compile_document(sequencer_t *seq,
                                       vj_pattern_runtime_t *runtime)
{
    unsigned char *decoded = NULL;
    size_t decoded_len = 0;
    char *document;
    char *save = NULL;
    char *line;
    int accepted = 0;
    int rejected = 0;

#ifndef HAVE_DEBUG_VIMS_PATTERN
    (void)accepted;
    (void)rejected;
#endif

    if(!seq || !runtime)
        return 0;

    vj_pattern_runtime_clear_document(runtime);
    runtime->compiled_revision = seq->vims_pattern_revision;
    runtime->compiled_data = seq->vims_pattern_data;
    runtime->compiled_length = seq->vims_pattern_length;
    snprintf(runtime->compiled_format,
             sizeof(runtime->compiled_format),
             "%s",
             seq->vims_pattern_format);

    if(!seq->vims_pattern_data || seq->vims_pattern_length == 0)
        return 1;
    if(strcmp(seq->vims_pattern_format, "gvr-vims-pattern-b64-v1") != 0) {
#ifdef HAVE_DEBUG_VIMS_PATTERN
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[PATTERN] unsupported persisted format '%s' at revision %u",
                   seq->vims_pattern_format,
                   seq->vims_pattern_revision);
#endif
        return 0;
    }

    decoded = vj_pattern_base64_decode(seq->vims_pattern_data,
                                       seq->vims_pattern_length,
                                       &decoded_len);
    if(!decoded || decoded_len == 0 || decoded_len > VJ_SEQUENCE_PATTERN_DATA_MAX)
        goto fail;

    document = (char*)decoded;
    line = strtok_r(document, "\n", &save);
    if(!line ||
       (strcmp(line, "GVR-VIMS-PATTERN\t1") != 0 &&
        strcmp(line, "GVR-VIMS-PATTERN\t2") != 0 &&
        strcmp(line, "GVR-VIMS-PATTERN\t3") != 0))
        goto fail;

    while((line = strtok_r(NULL, "\n", &save)) != NULL) {
        char *fields[10];
        int count;

        if(*line == '\0')
            continue;

        count = vj_pattern_split_fields(line, fields, 10);
        if(count == 2 && strcmp(fields[0], "M") == 0) {
            int mask;
            if(vj_pattern_parse_int(fields[1], &mask))
                runtime->enabled_columns_mask = (unsigned int)mask & VJ_PATTERN_ALL_COLUMNS;
            continue;
        }

        if(count == 8 && strcmp(fields[0], "L") == 0) {
            int bank, slot, sample_id, sample_type, enabled, loop_start, loop_end;
            if(vj_pattern_parse_int(fields[1], &bank) &&
               vj_pattern_parse_int(fields[2], &slot) &&
               vj_pattern_parse_int(fields[3], &sample_id) &&
               vj_pattern_parse_int(fields[4], &sample_type) &&
               vj_pattern_parse_int(fields[5], &enabled) &&
               vj_pattern_parse_int(fields[6], &loop_start) &&
               vj_pattern_parse_int(fields[7], &loop_end) &&
               vj_pattern_target_valid(bank, slot) &&
               loop_start >= 0 && loop_end >= loop_start &&
               loop_end < VJ_PATTERN_MAX_FRAMES)
            {
                vj_pattern_target_t *target = vj_pattern_target_find(runtime, bank, slot, 1);
                if(target) {
                    target->sample_id = sample_id;
                    target->sample_type = sample_type;
                    target->loop_enabled = enabled ? 1 : 0;
                    target->loop_start = loop_start;
                    target->loop_end = loop_end;
                }
            }
            continue;
        }

        if(count == 10 && strcmp(fields[0], "E") == 0) {
            int bank, slot, sample_id, sample_type, frame, column, vims_id;
            size_t message_len = 0;
            unsigned char *message_data = NULL;
            char *message = NULL;

            int parse_ok = vj_pattern_parse_int(fields[1], &bank);
            if(parse_ok)
                parse_ok = vj_pattern_parse_int(fields[2], &slot);
            if(parse_ok)
                parse_ok = vj_pattern_parse_int(fields[3], &sample_id);
            if(parse_ok)
                parse_ok = vj_pattern_parse_int(fields[4], &sample_type);
            if(parse_ok)
                parse_ok = vj_pattern_parse_int(fields[5], &frame);
            if(parse_ok)
                parse_ok = vj_pattern_parse_int(fields[6], &column);
            if(parse_ok)
                parse_ok = vj_pattern_parse_int(fields[7], &vims_id);

            if(!parse_ok ||
               !vj_pattern_target_valid(bank, slot) ||
               frame < 0 || frame >= VJ_PATTERN_MAX_FRAMES ||
               column < 0 || column >= VJ_PATTERN_COLUMNS ||
               vims_id < 0 || vims_id > 9999)
            {
                rejected++;
                continue;
            }

            message_data = vj_pattern_base64_decode(fields[9],
                                                     strlen(fields[9]),
                                                     &message_len);
            if(!message_data ||
               !vj_pattern_message_valid((const char*)message_data,
                                         message_len,
                                         vims_id))
            {
#ifdef HAVE_DEBUG_VIMS_PATTERN
                veejay_msg(VEEJAY_MSG_DEBUG,
                           "[PATTERN] rejected VIMS %d at target %d/%d frame %d column %d",
                           vims_id,
                           bank,
                           slot,
                           frame,
                           column + 1);
#endif
                free(message_data);
                rejected++;
                continue;
            }

            message = (char*)message_data;
            vj_pattern_target_t *target = vj_pattern_target_find(runtime, bank, slot, 1);
            if(!target) {
                free(message);
                goto fail;
            }
            if(!vj_pattern_target_add_event(target,
                                            frame,
                                            column,
                                            vims_id,
                                            message))
            {
                free(message);
                goto fail;
            }

            target->sample_id = sample_id;
            target->sample_type = sample_type;
            accepted++;
        }
    }

    for(int i = 0; i < runtime->target_count; i++) {
        vj_pattern_target_t *target = &runtime->targets[i];
        if(target->event_count > 1)
            qsort(target->events,
                  (size_t)target->event_count,
                  sizeof(target->events[0]),
                  vj_pattern_int_compare);
    }

    free(decoded);
#ifdef HAVE_DEBUG_VIMS_PATTERN
    veejay_msg(VEEJAY_MSG_DEBUG,
               "[PATTERN] compiled revision %u: %d event%s in %d target%s, %d rejected",
               runtime->compiled_revision,
               accepted,
               accepted == 1 ? "" : "s",
               runtime->target_count,
               runtime->target_count == 1 ? "" : "s",
               rejected);
#endif
    return 1;

fail:
    free(decoded);
    vj_pattern_runtime_clear_document(runtime);
#ifdef HAVE_DEBUG_VIMS_PATTERN
    veejay_msg(VEEJAY_MSG_DEBUG,
               "[PATTERN] unable to compile persisted revision %u",
               seq->vims_pattern_revision);
#endif
    return 0;
}

static void vj_pattern_compile_if_needed(sequencer_t *seq,
                                         vj_pattern_runtime_t *runtime)
{
    if(!seq || !runtime)
        return;

    if(runtime->compiled_revision != seq->vims_pattern_revision ||
       runtime->compiled_data != seq->vims_pattern_data ||
       runtime->compiled_length != seq->vims_pattern_length ||
       strcmp(runtime->compiled_format, seq->vims_pattern_format) != 0)
        vj_pattern_compile_document(seq, runtime);
}

static int vj_pattern_loop_valid(const vj_pattern_target_t *target)
{
    return target && target->loop_enabled && target->loop_start >= 0 &&
           target->loop_end >= target->loop_start;
}

static int vj_pattern_map_bounds(int loop_start,
                                 int loop_end,
                                 int frame,
                                 int direction)
{
    const long long length = (long long)loop_end - loop_start + 1LL;

    if(loop_start < 0 || loop_end < loop_start || length <= 0)
        return frame;
    if(frame >= loop_start && frame <= loop_end)
        return frame;
    if(direction == 0)
        return frame;

    if(direction < 0) {
        if(frame > loop_end)
            return loop_end;

        const long long overshoot = (long long)loop_start - 1LL - frame;
        return loop_end - (int)(overshoot % length);
    }

    if(frame < loop_start)
        return loop_start;

    const long long overshoot = (long long)frame - loop_end - 1LL;
    return loop_start + (int)(overshoot % length);
}

static int vj_pattern_map_frame(const vj_pattern_target_t *target,
                                int frame,
                                int direction)
{
    if(!vj_pattern_loop_valid(target))
        return frame;

    return vj_pattern_map_bounds(target->loop_start,
                                 target->loop_end,
                                 frame,
                                 direction);
}

static const vj_pattern_target_t *vj_pattern_transport_loop_target(
        vj_pattern_runtime_t *runtime,
        sequencer_t *seq,
        int source_bank,
        int source_id)
{
    vj_pattern_target_t *target;

    if(!runtime || !seq)
        return NULL;

    if(seq->active &&
       seq->active_bank >= 0 && seq->active_bank < VJ_SEQUENCE_BANKS &&
       seq->current >= 0 && seq->current < MAX_SEQUENCES)
    {
        target = vj_pattern_target_find(runtime,
                                        seq->active_bank,
                                        seq->current,
                                        0);
        if(vj_pattern_loop_valid(target))
            return target;
    }

    target = vj_pattern_target_find(runtime, source_bank, source_id, 0);
    return vj_pattern_loop_valid(target) ? target : NULL;
}

static void vj_pattern_state_rebase(vj_pattern_runtime_t *runtime,
                                    vj_pattern_playback_state_t *state,
                                    int source_frame,
                                    unsigned int epoch,
                                    int direction)
{
    vj_pattern_target_t *target;

    if(!runtime || !state || !state->active)
        return;

    target = vj_pattern_target_find(runtime, state->bank, state->slot, 0);
    state->source_frame = source_frame;
    state->frame = vj_pattern_map_frame(target, source_frame, direction);
    state->transport_valid = 1;
    state->transport_epoch = epoch;
    state->direction = direction;
    state->paused = direction == 0;
    state->seeked_while_paused = 0;
}

static int vj_pattern_apply_transport_loop(veejay_t *info,
                                           vj_pattern_runtime_t *runtime,
                                           unsigned int *epoch)
{
    video_playback_setup *settings;
    sequencer_t *seq;
    const vj_pattern_target_t *target;
    int source_bank;
    int source_id;
    int source_start;
    int source_end;
    int signed_speed;
    int direction;
    int local_frame;
    int loop_start;
    int loop_end;
    int mapped_frame;
    long long absolute_frame;

    if(!info->uc || !info->seq || !runtime)
        return 0;

    settings = info->settings;
    seq = info->seq;
    source_id = info->uc->sample_id;
    signed_speed = atomic_load_int(&settings->current_playback_speed);
    source_start = 0;
    source_end = -1;

    if(info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE &&
       source_id > 0 && sample_exists(source_id))
    {
        int loop_type = 0;

        if(sample_get_short_info(source_id,
                                 &source_start,
                                 &source_end,
                                 &loop_type,
                                 &signed_speed) != 0)
            return 0;
        source_bank = VJ_PATTERN_BANK_SAMPLE;
    }
    else if(info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG &&
            source_id > 0 && vj_tag_exists(source_id) &&
            vj_tag_buffer_active(source_id))
    {
        source_end = vj_tag_get_buffer_duration(source_id) - 1;
        source_bank = VJ_PATTERN_BANK_STREAM;
    }
    else {
        return 0;
    }

    direction = signed_speed < 0 ? -1 : signed_speed > 0 ? 1 : 0;
    if(direction == 0 || source_end < source_start)
        return 0;

    target = vj_pattern_transport_loop_target(runtime,
                                              seq,
                                              source_bank,
                                              source_id);
    if(!target)
        return 0;

    loop_start = target->loop_start;
    loop_end = target->loop_end;
    if(loop_start < 0)
        loop_start = 0;

    const int local_last = source_end - source_start;
    if(loop_start > local_last)
        return 0;
    if(loop_end > local_last)
        loop_end = local_last;
    if(loop_end < loop_start)
        return 0;

    absolute_frame = atomic_load_long_long(&settings->current_frame_num);
    if(absolute_frame < INT_MIN || absolute_frame > INT_MAX)
        return 0;

    local_frame = (int)absolute_frame - source_start;
    mapped_frame = vj_pattern_map_bounds(loop_start,
                                         loop_end,
                                         local_frame,
                                         direction);
    if(mapped_frame == local_frame)
        return 0;

    if(!veejay_set_frame(info, source_start + mapped_frame))
        return 0;

    const unsigned int new_epoch = (unsigned int)veejay_transport_epoch_get(info);
    runtime->transport_valid = 1;
    runtime->transport_epoch = new_epoch;

    vj_pattern_state_rebase(runtime,
                            &runtime->source_state,
                            mapped_frame,
                            new_epoch,
                            direction);
    vj_pattern_state_rebase(runtime,
                            &runtime->cell_state,
                            mapped_frame,
                            new_epoch,
                            direction);
    if(runtime->bank_state.active) {
        runtime->bank_state.transport_valid = 1;
        runtime->bank_state.transport_epoch = new_epoch;
    }

    if(epoch)
        *epoch = new_epoch;

#ifdef HAVE_DEBUG_VIMS_PATTERN
    veejay_msg(VEEJAY_MSG_DEBUG,
               "[PATTERN] transport loop bank=%d slot=%d source=%d frame=%d -> %d direction=%d bounds=%d..%d",
               target->bank,
               target->slot,
               source_id,
               local_frame,
               mapped_frame,
               direction,
               loop_start,
               loop_end);
#endif
    return 1;
}

static int vj_pattern_command_changes_transport(int id)
{
    switch(id) {
        case VIMS_VIDEO_PLAY_FORWARD:
        case VIMS_VIDEO_PLAY_BACKWARD:
        case VIMS_VIDEO_PLAY_STOP:
        case VIMS_VIDEO_SKIP_FRAME:
        case VIMS_VIDEO_PREV_FRAME:
        case VIMS_VIDEO_SKIP_SECOND:
        case VIMS_VIDEO_PREV_SECOND:
        case VIMS_VIDEO_GOTO_START:
        case VIMS_VIDEO_GOTO_END:
        case VIMS_VIDEO_SET_FRAME:
        case VIMS_VIDEO_SET_SPEED:
        case VIMS_VIDEO_SET_SLOW:
        case VIMS_VIDEO_SET_SPEEDK:
        case VIMS_VIDEO_PLAY_STOP_ALL:
        case VIMS_VIDEO_SET_FRAME_PERCENTAGE:
        case VIMS_VIDEO_SET_FREEZE:
        case VIMS_SAMPLE_SET_LOOPTYPE:
        case VIMS_SAMPLE_SET_SPEED:
        case VIMS_SAMPLE_SET_POSITION:
        case VIMS_SAMPLE_TOGGLE_LOOP:
        case VIMS_SAMPLE_TOGGLE_RAND_LOOP:
        case VIMS_SAMPLE_SET_LOOPS:
        case VIMS_STREAM_BUFFER_FORWARD:
        case VIMS_STREAM_BUFFER_BACKWARD:
        case VIMS_STREAM_BUFFER_STOP:
        case VIMS_STREAM_BUFFER_SET_SPEED:
        case VIMS_STREAM_BUFFER_SET_SLOW:
        case VIMS_STREAM_BUFFER_SET_FRAME:
        case VIMS_STREAM_BUFFER_SKIP_FRAME:
        case VIMS_STREAM_BUFFER_SKIP_SECOND:
        case VIMS_STREAM_BUFFER_PREV_SECOND:
        case VIMS_RESUME_ID:
            return 1;
        default:
            return 0;
    }
}

static int vj_pattern_command_deduplicate_per_tick(int id)
{
    return id == VIMS_VIDEO_PLAY_STOP ||
           id == VIMS_VIDEO_PLAY_STOP_ALL;
}

static int vj_pattern_tick_command_seen(const vj_pattern_runtime_t *runtime,
                                        const vj_pattern_event_t *event)
{
    if(!runtime || !event || !event->message ||
       !vj_pattern_command_deduplicate_per_tick(event->vims_id))
        return 0;

    for(int i = 0; i < runtime->tick_dedup_count; i++) {
        if(runtime->tick_dedup_ids[i] == event->vims_id &&
           runtime->tick_dedup_messages[i] &&
           strcmp(runtime->tick_dedup_messages[i], event->message) == 0)
            return 1;
    }

    return 0;
}

static void vj_pattern_tick_command_record(vj_pattern_runtime_t *runtime,
                                           const vj_pattern_event_t *event)
{
    if(!runtime || !event || !event->message ||
       !vj_pattern_command_deduplicate_per_tick(event->vims_id) ||
       runtime->tick_dedup_count >= VJ_PATTERN_TICK_DEDUP_MAX)
        return;

    const int index = runtime->tick_dedup_count++;
    runtime->tick_dedup_ids[index] = event->vims_id;
    runtime->tick_dedup_messages[index] = event->message;
}

static int vj_pattern_master_client_ensure(veejay_t *info,
                                           vj_pattern_runtime_t *runtime)
{
    vj_client *client;

    if(!runtime)
        return 0;
    if(info->master_client) {
        runtime->master_missing_reported = 0;
        return 1;
    }
    if(!info->master_origin || !*info->master_origin || info->master_origin_port <= 0) {
        if(!runtime->master_missing_reported) {
#ifdef HAVE_DEBUG_VIMS_PATTERN
            veejay_msg(VEEJAY_MSG_DEBUG,
                       "[PATTERN] cannot dispatch persisted commands: master endpoint is unavailable");
#endif
            runtime->master_missing_reported = 1;
        }
        return 0;
    }

    client = vj_client_alloc();
    if(!client)
        return 0;

    if(vj_client_connect(client, info->master_origin, NULL,
                         info->master_origin_port) != 1)
    {
        vj_client_close(client);
        vj_client_free(client);
        if(!runtime->master_missing_reported) {
#ifdef HAVE_DEBUG_VIMS_PATTERN
            veejay_msg(VEEJAY_MSG_DEBUG,
                       "[PATTERN] cannot connect command path to master %s:%d",
                       info->master_origin,
                       info->master_origin_port);
#endif
            runtime->master_missing_reported = 1;
        }
        return 0;
    }

    info->master_client = client;
    runtime->master_missing_reported = 0;
#ifdef HAVE_DEBUG_VIMS_PATTERN
    veejay_msg(VEEJAY_MSG_DEBUG,
               "[PATTERN] connected persisted-command path to master %s:%d",
               info->master_origin,
               info->master_origin_port);
#endif
    return 1;
}

static int vj_pattern_fire_message(veejay_t *info,
                                   vj_pattern_runtime_t *runtime,
                                   const vj_pattern_target_t *target,
                                   const vj_pattern_event_t *event)
{
    int delivered = 0;

    if(!runtime || !target || !event || !event->message || runtime->replaying)
        return 0;

    if(vj_pattern_tick_command_seen(runtime, event)) {
#ifdef HAVE_DEBUG_VIMS_PATTERN
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[PATTERN] suppress duplicate pause command at bank=%d slot=%d frame=%d V%d: %s",
                   target->bank,
                   target->slot,
                   event->frame,
                   event->column + 1,
                   event->message);
#endif
        return 1;
    }

    runtime->replaying = 1;

    if(!info->is_master && info->master_origin != NULL) {
        if(vj_pattern_master_client_ensure(info, runtime)) {
            delivered = vj_client_send(info->master_client,
                                       V_CMD,
                                       (unsigned char*)event->message) > 0;
            if(!delivered) {
                vj_client_close(info->master_client);
                vj_client_free(info->master_client);
                info->master_client = NULL;
                if(!runtime->master_missing_reported) {
#ifdef HAVE_DEBUG_VIMS_PATTERN
                    veejay_msg(VEEJAY_MSG_DEBUG,
                               "[PATTERN] master command send failed; reconnecting on the next event");
#endif
                    runtime->master_missing_reported = 1;
                }
            }
        }
    }
    else {
        vj_event_parse_and_maybe_requeue_events(info,
                                               event->message,
                                               (int)strlen(event->message));
        delivered = 1;
    }

    runtime->replaying = 0;

    if(delivered)
        vj_pattern_tick_command_record(runtime, event);

#ifdef HAVE_DEBUG_VIMS_PATTERN
    if(delivered && vj_pattern_command_changes_transport(event->vims_id)) {
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[PATTERN] fire bank=%d slot=%d frame=%d V%d: %s",
                   target->bank,
                   target->slot,
                   event->frame,
                   event->column + 1,
                   event->message);
    }
#endif

    return delivered;
}

typedef struct {
    unsigned int epoch;
    int playback_mode;
    int source_id;
    int speed;
    long long frame;
} vj_pattern_transport_snapshot_t;

static void vj_pattern_transport_snapshot(veejay_t *info,
                                          vj_pattern_transport_snapshot_t *snapshot)
{
    if(!snapshot)
        return;

    memset(snapshot, 0, sizeof(*snapshot));

    snapshot->epoch = (unsigned int)veejay_transport_epoch_get(info);
    if(info->uc) {
        snapshot->playback_mode = info->uc->playback_mode;
        snapshot->source_id = info->uc->sample_id;
    }
    snapshot->speed = atomic_load_int(&info->settings->current_playback_speed);
    snapshot->frame = atomic_load_long_long(&info->settings->current_frame_num);

    if(info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE &&
       info->uc->sample_id > 0 && sample_exists(info->uc->sample_id))
    {
        int start = 0;
        int end = 0;
        int loop_type = 0;
        int sample_speed = snapshot->speed;

        if(sample_get_short_info(info->uc->sample_id,
                                 &start,
                                 &end,
                                 &loop_type,
                                 &sample_speed) == 0)
            snapshot->speed = sample_speed;
    }
}

static int vj_pattern_transport_snapshot_changed(
        const vj_pattern_transport_snapshot_t *before,
        const vj_pattern_transport_snapshot_t *after)
{
    return before && after &&
           (before->epoch != after->epoch ||
            before->playback_mode != after->playback_mode ||
            before->source_id != after->source_id ||
            before->speed != after->speed ||
            before->frame != after->frame);
}

static int vj_pattern_fire_row(veejay_t *info,
                               vj_pattern_runtime_t *runtime,
                               const vj_pattern_target_t *target,
                               int first,
                               int last,
                               int frame,
                               int reverse)
{
    vj_pattern_transport_snapshot_t before;
    vj_pattern_transport_snapshot_t after;

    int delivered_transport = 0;

    vj_pattern_transport_snapshot(info, &before);
    for(int i = first; i <= last; i++) {
        const vj_pattern_event_t *event = &target->events[i];
        if((runtime->enabled_columns_mask & (1u << event->column)) &&
           vj_pattern_fire_message(info, runtime, target, event) &&
           vj_pattern_command_changes_transport(event->vims_id))
            delivered_transport = 1;
    }
    vj_pattern_transport_snapshot(info, &after);

    if(!delivered_transport &&
       !vj_pattern_transport_snapshot_changed(&before, &after))
        return 0;

    runtime->tick_transport_changed = 1;
    runtime->tick_transport_cutoff_frame = frame;
    runtime->tick_transport_reverse = reverse ? 1 : 0;
    runtime->tick_transport_rebase =
        target->bank != VJ_PATTERN_BANK_SEQUENCE &&
        before.playback_mode == after.playback_mode &&
        before.source_id == after.source_id &&
        before.frame == after.frame;
    runtime->tick_transport_mode = after.playback_mode;
    runtime->tick_transport_source_id = after.source_id;
    return 1;
}

static void vj_pattern_fire_range(veejay_t *info,
                                  vj_pattern_runtime_t *runtime,
                                  const vj_pattern_target_t *target,
                                  int from,
                                  int to,
                                  int reverse)
{
    if(!runtime || !target || from > to || target->event_count <= 0)
        return;

    if(runtime->tick_transport_changed) {
        if((reverse ? 1 : 0) != runtime->tick_transport_reverse)
            return;
        if(!reverse) {
            if(from > runtime->tick_transport_cutoff_frame)
                return;
            if(to > runtime->tick_transport_cutoff_frame)
                to = runtime->tick_transport_cutoff_frame;
        }
        else {
            if(to < runtime->tick_transport_cutoff_frame)
                return;
            if(from < runtime->tick_transport_cutoff_frame)
                from = runtime->tick_transport_cutoff_frame;
        }
    }

    if(!reverse) {
        int i = 0;
        while(i < target->event_count) {
            const int frame = target->events[i].frame;
            int last = i;

            while(last + 1 < target->event_count &&
                  target->events[last + 1].frame == frame)
                last++;

            if(frame > to)
                break;
            if(frame >= from &&
               vj_pattern_fire_row(info, runtime, target, i, last, frame, 0))
                break;
            i = last + 1;
        }
        return;
    }

    int i = target->event_count - 1;
    while(i >= 0) {
        const int frame = target->events[i].frame;
        int first = i;

        while(first > 0 && target->events[first - 1].frame == frame)
            first--;

        if(frame >= from && frame <= to &&
           vj_pattern_fire_row(info, runtime, target, first, i, frame, 1))
            break;
        if(frame < from)
            break;
        i = first - 1;
    }
}

static int vj_pattern_apply_transport_cutoff(veejay_t *info,
                                             vj_pattern_runtime_t *runtime,
                                             unsigned int *epoch)
{
    video_playback_setup *settings;
    int source_start = 0;
    int source_end = -1;
    int signed_speed;
    int direction;
    int cutoff;
    long long target_frame;

    if(!info->uc || !runtime ||
       !runtime->tick_transport_changed || !runtime->tick_transport_rebase)
        return 0;

    if(info->uc->playback_mode != runtime->tick_transport_mode ||
       info->uc->sample_id != runtime->tick_transport_source_id)
        return 0;

    settings = info->settings;
    signed_speed = atomic_load_int(&settings->current_playback_speed);

    if(info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE &&
       info->uc->sample_id > 0 && sample_exists(info->uc->sample_id))
    {
        int loop_type = 0;

        if(sample_get_short_info(info->uc->sample_id,
                                 &source_start,
                                 &source_end,
                                 &loop_type,
                                 &signed_speed) != 0)
            return 0;
    }
    else if(info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG &&
            info->uc->sample_id > 0 && vj_tag_exists(info->uc->sample_id) &&
            vj_tag_buffer_active(info->uc->sample_id))
    {
        source_end = vj_tag_get_buffer_duration(info->uc->sample_id) - 1;
    }
    else {
        return 0;
    }

    if(source_end < source_start)
        return 0;

    cutoff = runtime->tick_transport_cutoff_frame;
    if(cutoff < 0)
        cutoff = 0;
    if(cutoff > source_end - source_start)
        cutoff = source_end - source_start;

    target_frame = (long long)source_start + cutoff;
    if(atomic_load_long_long(&settings->current_frame_num) != target_frame &&
       !veejay_set_frame(info, (long)target_frame))
        return 0;

    const unsigned int new_epoch = (unsigned int)veejay_transport_epoch_get(info);
    direction = signed_speed < 0 ? -1 : signed_speed > 0 ? 1 : 0;
    runtime->transport_valid = 1;
    runtime->transport_epoch = new_epoch;

    vj_pattern_state_rebase(runtime,
                            &runtime->source_state,
                            cutoff,
                            new_epoch,
                            direction);
    vj_pattern_state_rebase(runtime,
                            &runtime->cell_state,
                            cutoff,
                            new_epoch,
                            direction);
    if(runtime->bank_state.active) {
        runtime->bank_state.transport_valid = 1;
        runtime->bank_state.transport_epoch = new_epoch;
    }

    if(epoch)
        *epoch = new_epoch;

#ifdef HAVE_DEBUG_VIMS_PATTERN
    veejay_msg(VEEJAY_MSG_DEBUG,
               "[PATTERN] transport command cutoff frame=%d direction=%d",
               cutoff,
               direction);
#endif
    return 1;
}

static void vj_pattern_process_target(veejay_t *info,
                                      vj_pattern_runtime_t *runtime,
                                      vj_pattern_playback_state_t *state,
                                      int bank,
                                      int slot,
                                      int source_frame,
                                      int active,
                                      int max_linear_delta,
                                      unsigned int epoch,
                                      int direction,
                                      int loop_type,
                                      int loops_remaining)
{
    vj_pattern_target_t *target;
    int frame;
    int source_delta;
    int mapped_delta;
    int looped;
    int transport_changed;

    if(!runtime || !state)
        return;

    if(!active || !vj_pattern_target_valid(bank, slot)) {
        vj_pattern_state_reset(state);
        return;
    }

    if(!state->active || state->bank != bank || state->slot != slot) {
        vj_pattern_state_reset(state);
        state->active = 1;
        state->bank = bank;
        state->slot = slot;
    }

    if(source_frame < 0)
        source_frame = 0;
    target = vj_pattern_target_find(runtime, bank, slot, 0);
    frame = vj_pattern_map_frame(target, source_frame, direction);
    looped = vj_pattern_loop_valid(target);

    transport_changed = state->transport_valid &&
                        (state->transport_epoch != epoch ||
                         state->direction != direction ||
                         state->loop_type != loop_type ||
                         state->loops_remaining != loops_remaining);

    if(transport_changed) {
        const int moved = state->source_frame >= 0 && source_frame != state->source_frame;
        const int paused_seek = state->paused && (state->seeked_while_paused || moved);

        if(max_linear_delta <= 0) {
            state->paused = 1;
            state->seeked_while_paused = paused_seek;
        }
        else {
            if(moved || paused_seek)
                vj_pattern_fire_range(info, runtime, target, frame, frame, 0);
            state->paused = 0;
            state->seeked_while_paused = 0;
        }

        state->frame = frame;
        state->source_frame = source_frame;
        state->transport_valid = 1;
        state->transport_epoch = epoch;
        state->direction = direction;
        state->loop_type = loop_type;
        state->loops_remaining = loops_remaining;
        return;
    }

    state->transport_valid = 1;
    state->transport_epoch = epoch;
    state->direction = direction;
    state->loop_type = loop_type;
    state->loops_remaining = loops_remaining;

    if(max_linear_delta <= 0) {
        if(state->source_frame < 0)
            state->seeked_while_paused = 1;
        else if(state->paused && source_frame != state->source_frame)
            state->seeked_while_paused = 1;
        else if(!state->paused)
            state->seeked_while_paused = 0;

        state->frame = frame;
        state->source_frame = source_frame;
        state->paused = 1;
        return;
    }

    if(max_linear_delta < 1)
        max_linear_delta = 1;

    if(state->paused) {
        source_delta = source_frame - state->source_frame;
        mapped_delta = frame - state->frame;

        if(state->seeked_while_paused) {
            vj_pattern_fire_range(info, runtime, target, frame, frame, 0);
        }
        else if(looped && source_delta > 0 && source_delta <= max_linear_delta &&
                frame < state->frame)
        {
            vj_pattern_fire_range(info, runtime, target,
                                  state->frame + 1, target->loop_end, 0);
            vj_pattern_fire_range(info, runtime, target,
                                  target->loop_start, frame, 0);
        }
        else if(looped && source_delta < 0 && -source_delta <= max_linear_delta &&
                frame > state->frame)
        {
            vj_pattern_fire_range(info, runtime, target,
                                  target->loop_start, state->frame - 1, 1);
            vj_pattern_fire_range(info, runtime, target,
                                  frame, target->loop_end, 1);
        }
        else if(mapped_delta > 0 && mapped_delta <= max_linear_delta) {
            vj_pattern_fire_range(info, runtime, target,
                                  state->frame + 1, frame, 0);
        }
        else if(mapped_delta < 0 && -mapped_delta <= max_linear_delta) {
            vj_pattern_fire_range(info, runtime, target,
                                  frame, state->frame - 1, 1);
        }
        else if(mapped_delta != 0) {
            vj_pattern_fire_range(info, runtime, target, frame, frame, 0);
        }

        state->frame = frame;
        state->source_frame = source_frame;
        state->paused = 0;
        state->seeked_while_paused = 0;
        return;
    }

    if(state->frame < 0 || state->source_frame < 0) {
        vj_pattern_fire_range(info, runtime, target, frame, frame, 0);
        state->frame = frame;
        state->source_frame = source_frame;
        state->paused = 0;
        state->seeked_while_paused = 0;
        return;
    }

    if(source_frame == state->source_frame)
        return;

    source_delta = source_frame - state->source_frame;
    mapped_delta = frame - state->frame;

    if(looped && source_delta > 0 && source_delta <= max_linear_delta &&
       frame < state->frame)
    {
        vj_pattern_fire_range(info, runtime, target,
                              state->frame + 1, target->loop_end, 0);
        vj_pattern_fire_range(info, runtime, target,
                              target->loop_start, frame, 0);
    }
    else if(looped && source_delta < 0 && -source_delta <= max_linear_delta &&
            frame > state->frame)
    {
        vj_pattern_fire_range(info, runtime, target,
                              target->loop_start, state->frame - 1, 1);
        vj_pattern_fire_range(info, runtime, target,
                              frame, target->loop_end, 1);
    }
    else if(abs(source_delta) <= max_linear_delta) {
        if(mapped_delta > 0)
            vj_pattern_fire_range(info, runtime, target,
                                  state->frame + 1, frame, 0);
        else if(mapped_delta < 0)
            vj_pattern_fire_range(info, runtime, target,
                                  frame, state->frame - 1, 1);
    }
    else {
        vj_pattern_fire_range(info, runtime, target, frame, frame, 0);
    }

    state->frame = frame;
    state->source_frame = source_frame;
}

static long long vj_pattern_sequence_slot_duration(veejay_t *info,
                                                   int sample_id,
                                                   int type,
                                                   int *known)
{
    long long base = 0;
    long long loops = 1;

    if(known)
        *known = 0;
    if(sample_id <= 0)
        return 0;

    if(type == 0 || type == VJ_PLAYBACK_MODE_SAMPLE) {
        int start, end, looptype, speed;
        int dup;
        long long span;

        if(!sample_exists(sample_id))
            return -1;
        if(sample_get_short_info(sample_id, &start, &end, &looptype, &speed) != 0)
            return -1;

        speed = abs(speed);
        if(speed < 1 && info && info->settings && info->uc &&
           info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE &&
           info->uc->sample_id == sample_id &&
           atomic_load_int(&info->settings->current_playback_speed) == 0)
            speed = abs(info->settings->previous_playback_speed);

        dup = sample_get_framedup(sample_id);
        if(start < 0 || end < start || speed < 1)
            return -1;

        span = 1LL + (long long)(end - start);
        base = (span + speed - 1) / speed;
        if(dup > 1) {
            if(base > LLONG_MAX / dup)
                return -1;
            base *= dup;
        }
        if(looptype == 2) {
            if(base > LLONG_MAX / 2)
                return -1;
            base *= 2;
        }
        else if(looptype == 3) {
            base = sample_get_frame_length(sample_id);
        }
        loops = sample_get_loop_stat_stop(sample_id);
    }
    else {
        if(!vj_tag_exists(sample_id))
            return -1;
        base = vj_tag_get_n_frames(sample_id);
        loops = vj_tag_get_loop_stat_stop(sample_id);
    }

    if(base < 1)
        return -1;
    if(loops < 1)
        loops = 1;
    if(base > LLONG_MAX / loops)
        return -1;

    if(known)
        *known = 1;
    return base * loops;
}

static int vj_pattern_sequence_layout(veejay_t *info,
                                      int bank,
                                      int slot,
                                      long long *start,
                                      long long *length,
                                      int *entries)
{
    sequence_bank_t *sequence_bank;
    long long cursor = 0;
    long long target_start = -1;
    long long target_length = -1;
    int count = 0;

    if(start) *start = -1;
    if(length) *length = -1;
    if(entries) *entries = 0;
    if(!info->seq || bank < 0 || bank >= VJ_SEQUENCE_BANKS ||
       slot < 0 || slot >= MAX_SEQUENCES)
        return 0;

    sequence_bank = &info->seq->banks[bank];
    for(int i = 0; i < MAX_SEQUENCES; i++) {
        seq_sample_t *entry = &sequence_bank->samples[i];
        int known = 0;
        long long duration;

        if(entry->sample_id <= 0)
            continue;

        duration = vj_pattern_sequence_slot_duration(info,
                                                     entry->sample_id,
                                                     entry->type,
                                                     &known);
        if(!known || duration < 1)
            return 0;

        count++;
        if(i == slot) {
            target_start = cursor;
            target_length = duration;
        }

        if(cursor > LLONG_MAX - duration)
            return 0;
        cursor += duration;
    }

    if(target_start < 0 || target_length < 1)
        return 0;

    if(start) *start = target_start;
    if(length) *length = target_length;
    if(entries) *entries = count;
    return 1;
}

static void vj_pattern_backend_tick(veejay_t *info)
{
    video_playback_setup *settings;
    sequencer_t *seq;
    vj_pattern_runtime_t *runtime;
    unsigned int epoch;
    int signed_speed;
    int speed;
    int direction;
    int max_linear_delta;
    int mode;
    int source_id;
    int source_bank;
    int local_frame;
    int loop_type = 1;
    int loops_remaining = 0;

    if(!info->uc || !info->seq)
        return;

    settings = info->settings;
    seq = info->seq;
    runtime = vj_pattern_runtime_get(seq);
    if(!runtime)
        return;

    vj_pattern_compile_if_needed(seq, runtime);
    runtime->tick_transport_changed = 0;
    runtime->tick_transport_cutoff_frame = -1;
    runtime->tick_transport_reverse = 0;
    runtime->tick_transport_rebase = 0;
    runtime->tick_transport_mode = 0;
    runtime->tick_transport_source_id = 0;
    runtime->tick_dedup_count = 0;

    epoch = (unsigned int)veejay_transport_epoch_get(info);
    if(!runtime->transport_valid || runtime->transport_epoch != epoch) {
        runtime->transport_epoch = epoch;
        runtime->transport_valid = 1;
        runtime->bank_tick_valid = 0;
    }

    signed_speed = atomic_load_int(&settings->current_playback_speed);
    speed = abs(signed_speed);
    direction = signed_speed < 0 ? -1 : signed_speed > 0 ? 1 : 0;
    max_linear_delta = speed > 0 ? speed : 0;
    mode = info->uc->playback_mode;
    source_id = info->uc->sample_id;

    if(mode == VJ_PLAYBACK_MODE_SAMPLE && source_id > 0 && sample_exists(source_id)) {
        int start = 0;
        int end = 0;
        int sample_speed = signed_speed;

        if(sample_get_short_info(source_id, &start, &end, &loop_type, &sample_speed) != 0)
            return;
        signed_speed = sample_speed;
        const long long local =
            atomic_load_long_long(&settings->current_frame_num) - start;
        local_frame = local < 0 ? 0 : local > INT_MAX ? INT_MAX : (int)local;
        loops_remaining = sample_get_loops(source_id);
        source_bank = VJ_PATTERN_BANK_SAMPLE;
    }
    else if(mode == VJ_PLAYBACK_MODE_TAG && source_id > 0 && vj_tag_exists(source_id)) {
        long long frame = atomic_load_long_long(&settings->current_frame_num);
        local_frame = frame < 0 ? 0 : frame > INT_MAX ? INT_MAX : (int)frame;
        loops_remaining = vj_tag_get_loops(source_id);
        source_bank = VJ_PATTERN_BANK_STREAM;
        loop_type = 1;
    }
    else {
        vj_pattern_process_target(info, runtime, &runtime->source_state,
                                  VJ_PATTERN_BANK_SAMPLE, -1, 0, 0, 0,
                                  epoch, direction, loop_type, loops_remaining);
        vj_pattern_process_target(info, runtime, &runtime->cell_state,
                                  0, -1, 0, 0, 0,
                                  epoch, direction, loop_type, loops_remaining);
        vj_pattern_process_target(info, runtime, &runtime->bank_state,
                                  VJ_PATTERN_BANK_SEQUENCE, -1, 0, 0, 0,
                                  epoch, direction, loop_type, loops_remaining);
        runtime->bank_tick_valid = 0;
        return;
    }

    speed = abs(signed_speed);
    direction = signed_speed < 0 ? -1 : signed_speed > 0 ? 1 : 0;
    max_linear_delta = speed > 0 ? speed : 0;

    vj_pattern_process_target(info, runtime, &runtime->source_state,
                              source_bank, source_id, local_frame, 1,
                              max_linear_delta, epoch, direction,
                              loop_type, loops_remaining);

    if(seq->active && seq->active_bank >= 0 && seq->active_bank < VJ_SEQUENCE_BANKS &&
       seq->current >= 0 && seq->current < MAX_SEQUENCES)
    {
        const int bank = seq->active_bank;
        const int slot = seq->current;
        long long slot_start;
        long long slot_length;
        int entries;

        vj_pattern_process_target(info, runtime, &runtime->cell_state,
                                  bank, slot, local_frame, 1,
                                  max_linear_delta, epoch, direction,
                                  loop_type, loops_remaining);

        vj_pattern_apply_transport_cutoff(info, runtime, &epoch);
        vj_pattern_apply_transport_loop(info, runtime, &epoch);

        if(!runtime->tick_transport_changed &&
           vj_pattern_sequence_layout(info, bank, slot,
                                      &slot_start, &slot_length, &entries))
        {
            const long long slot_end = slot_start + slot_length - 1;

            if(!runtime->bank_tick_valid || runtime->bank_tick_bank != bank ||
               runtime->bank_tick_slot != slot)
            {
                runtime->bank_tick_valid = 1;
                runtime->bank_tick_bank = bank;
                runtime->bank_tick_slot = slot;
                runtime->bank_tick_frame = slot_start;
            }
            else if(speed > 0) {
                if(runtime->bank_tick_frame < slot_end)
                    runtime->bank_tick_frame++;
                else if(entries == 1)
                    runtime->bank_tick_frame = slot_start;
            }

            vj_pattern_process_target(info, runtime, &runtime->bank_state,
                                      VJ_PATTERN_BANK_SEQUENCE, bank,
                                      runtime->bank_tick_frame > INT_MAX ? INT_MAX :
                                      (int)runtime->bank_tick_frame,
                                      1, speed > 0 ? 64 : 0,
                                      epoch, 1, 1, 0);
        }
        else {
            runtime->bank_tick_valid = 0;
            vj_pattern_process_target(info, runtime, &runtime->bank_state,
                                      VJ_PATTERN_BANK_SEQUENCE, bank,
                                      0, 0, 0, epoch, 0, 1, 0);
        }
        return;
    }

    vj_pattern_apply_transport_cutoff(info, runtime, &epoch);
    vj_pattern_apply_transport_loop(info, runtime, &epoch);

    vj_pattern_process_target(info, runtime, &runtime->cell_state,
                              0, -1, 0, 0, 0,
                              epoch, direction, loop_type, loops_remaining);
    vj_pattern_process_target(info, runtime, &runtime->bank_state,
                              VJ_PATTERN_BANK_SEQUENCE, -1, 0, 0, 0,
                              epoch, direction, loop_type, loops_remaining);
    runtime->bank_tick_valid = 0;
}


static inline int playback_retime_audio_slice(int old_sfd, int new_sfd, int old_slice)
{
    if (old_sfd <= 1 || new_sfd <= 1)
        return 0;

    old_slice = vj_clampi(old_slice, 0, old_sfd - 1);

    return vj_clampi((old_slice * new_sfd) / old_sfd, 0, new_sfd - 1);
}

static void veejay_source_hold_release(veejay_t *info, int resume, int log_release)
{
    video_playback_setup *settings = (video_playback_setup*) info->settings;

    if(!atomic_exchange_int(&settings->hold_status, 0))
        return;

    const int resume_speed =
        atomic_exchange_int(&settings->hold_resume, 0);

    atomic_store_int(&settings->hold_pos, 0);

    atomic_store_double(&settings->smoothed_drift_us, 0.0);

    if(resume && resume_speed != 0 &&
       atomic_load_int(&settings->current_playback_speed) == 0)
        veejay_set_speed(info, resume_speed, 0);

    if(log_release)
        veejay_msg(VEEJAY_MSG_INFO, "HOLD: Source playback resumed");
}


int veejay_set_framedup(veejay_t *info, int n)
{
    video_playback_setup *settings = info->settings;

    veejay_source_hold_release(info, 1, 0);

    if (n < 1)
        n = 1;

    const int speed = atomic_load_int(&settings->current_playback_speed);
    const int cur_dir = playback_dir(speed);

    int cur_sfd = 0;
    int old_sfd_for_align = 1;

    switch (info->uc->playback_mode) {
        case VJ_PLAYBACK_MODE_PLAIN:
            cur_sfd = info->sfd;
            old_sfd_for_align = cur_sfd;

            if (cur_sfd != n) {
                const int soft_slow_retime =
                    (cur_sfd > 1 && n > 1 && cur_dir != 0);

                info->sfd = n;
                settings->sfd = n;

                if (soft_slow_retime) {
                    const int cur_slice = atomic_load_int(&settings->audio_slice);
                    const int new_slice = playback_retime_audio_slice(cur_sfd, n, cur_slice);
                    atomic_store_int(&settings->audio_slice, new_slice);
                    atomic_store_int(&settings->audio_slice_len, n);
                } else {
                    atomic_store_int(&settings->audio_slice, 0);
                    atomic_store_int(&settings->audio_slice_len, n);
                    settings->audio_last_stretched_samples = 0;

                    veejay_seek(info, speed, n);

                    vj_perform_initiate_edge_change(
                        info,
                        (cur_dir == 0) ? AUDIO_EDGE_SILENCE : AUDIO_EDGE_JUMP,
                        cur_dir,
                        cur_dir
                    );
                }
            } else {
                info->sfd = n;
                settings->sfd = n;
                atomic_store_int(&settings->audio_slice_len, n);
            }
            break;

        case VJ_PLAYBACK_MODE_SAMPLE:
            cur_sfd = sample_get_framedup(info->uc->sample_id);
            old_sfd_for_align = cur_sfd;

            if (cur_sfd != n) {
                const int soft_slow_retime =
                    (cur_sfd > 1 && n > 1 && cur_dir != 0);

                sample_set_framedup(info->uc->sample_id, n);

                info->sfd = n;
                settings->sfd = n;

                if (soft_slow_retime) {
                    const int cur_slice = atomic_load_int(&settings->audio_slice);
                    const int new_slice = playback_retime_audio_slice(cur_sfd, n, cur_slice);
                    atomic_store_int(&settings->audio_slice, new_slice);
                    atomic_store_int(&settings->audio_slice_len, n);
                } else {
                    atomic_store_int(&settings->audio_slice, 0);
                    atomic_store_int(&settings->audio_slice_len, n);
                    settings->audio_last_stretched_samples = 0;

                    veejay_seek(info, speed, n);

                    vj_perform_initiate_edge_change(
                        info,
                        (cur_dir == 0) ? AUDIO_EDGE_SILENCE : AUDIO_EDGE_JUMP,
                        cur_dir,
                        cur_dir
                    );
                }
            } else {
                info->sfd = n;
                settings->sfd = n;
                atomic_store_int(&settings->audio_slice_len, n);
            }
            break;

        case VJ_PLAYBACK_MODE_TAG:
            if(!vj_tag_buffer_active(info->uc->sample_id))
                return -1;

            cur_sfd = vj_tag_get_buffer_slow(info->uc->sample_id);
            old_sfd_for_align = cur_sfd;
            vj_tag_buffer_set_slow(info->uc->sample_id, n);
            info->sfd = n;
            settings->sfd = n;
            atomic_store_int(&settings->audio_slice, 0);
            atomic_store_int(&settings->audio_slice_len, n);
            settings->audio_last_stretched_samples = 0;
            break;

        default:
            return -1;
    }

    if(old_sfd_for_align != n)
        vj_runtime_reanchor_clock(info,
                                  atomic_load_long_long(&settings->current_frame_num),
                                  "framedup");

#ifdef HAVE_JACK
    if(old_sfd_for_align != n) {
        const double fps_now = veejay_track_align_transport_fps(info);
        veejay_track_align_note_normal_state(info,
                                             veejay_track_align_is_normal_values(info, speed, old_sfd_for_align, fps_now),
                                             veejay_track_align_is_normal_values(info, speed, n, fps_now),
                                             "framedup");
    }
#endif

    return 1;
}


int veejay_set_speed(veejay_t *info, int speed, int force_seek)
{
    video_playback_setup *settings =
        (video_playback_setup *)info->settings;

    veejay_source_hold_release(info, 0, 0);

    int len = 0;

    speed = vj_clampi(speed, -MAX_SPEED, MAX_SPEED);

    const int old_speed = atomic_load_int(&settings->current_playback_speed);
    const int prev_dir = playback_dir(old_speed);

    int max_sfd = 1;

    switch (info->uc->playback_mode) {
        case VJ_PLAYBACK_MODE_PLAIN:
            if (abs(speed) <= info->current_edit_list->total_frames) {
                atomic_store_int(&settings->current_playback_speed, speed);
            } else {
                veejay_msg(VEEJAY_MSG_DEBUG,
                           "Speed %d too high to set",
                           speed);
            }
            max_sfd = info->sfd;
            break;

        case VJ_PLAYBACK_MODE_SAMPLE:
            len = sample_get_endFrame(info->uc->sample_id) -
                  sample_get_startFrame(info->uc->sample_id);

            if (speed < 0) {
                if ((-1 * len) > speed) {
                    veejay_msg(VEEJAY_MSG_ERROR,
                               "Speed %d too high to set",
                               speed);
                    return 1;
                }
            } else {
                if (len < speed) {
                    veejay_msg(VEEJAY_MSG_ERROR,
                               "Speed %d too high to set",
                               speed);
                    return 1;
                }
            }

            if (sample_set_speed(info->uc->sample_id, speed) != -1)
                atomic_store_int(&settings->current_playback_speed, speed);

            max_sfd = sample_get_framedup(info->uc->sample_id);
            break;

        case VJ_PLAYBACK_MODE_TAG:
            if(vj_tag_buffer_active(info->uc->sample_id)) {
                int buf_len = vj_tag_get_buffer_duration(info->uc->sample_id);
                if(buf_len <= 0)
                    buf_len = 1;
                if(abs(speed) > buf_len)
                    speed = (speed < 0) ? -buf_len : buf_len;
                atomic_store_int(&settings->current_playback_speed, speed);
                vj_tag_buffer_set_speed(info->uc->sample_id, speed);
                max_sfd = vj_tag_get_buffer_slow(info->uc->sample_id);
            } else {
                atomic_store_int(&settings->current_playback_speed,
                                 (speed == 0) ? 0 : 1);
                max_sfd = 1;
            }
            break;

        default:
            veejay_msg(VEEJAY_MSG_ERROR, "Unknown playback mode");
            return 0;
    }

    const int effective_speed = atomic_load_int(&settings->current_playback_speed);
    const int cur_dir = playback_dir(effective_speed);
    const int speed_changed = (old_speed != effective_speed);
    const int real_direction_flip =
        (prev_dir != 0 && cur_dir != 0 && prev_dir != cur_dir);

    int edge_type = AUDIO_EDGE_NONE;

    if (speed_changed) {
        if (effective_speed == 0)
            edge_type = AUDIO_EDGE_SILENCE;
        else if (old_speed == 0)
            edge_type = AUDIO_EDGE_JUMP;
        else if (real_direction_flip)
            edge_type = AUDIO_EDGE_DIRECTION;
    }

    if(speed_changed) {
        const long long mapping_frame =
            atomic_load_long_long(&settings->current_frame_num);
        vj_runtime_reanchor_clock(info,
                                  mapping_frame,
                                  "speed-change");
        veejay_video_mapping_publish(info, mapping_frame);
    }

    if (real_direction_flip) {
        veejay_transport_epoch_bump(info);
        atomic_store_int(&settings->audio_direction_changed, 1);
    }

    if (edge_type != AUDIO_EDGE_NONE) {
        atomic_store_int(&settings->audio_slice, 0);

        if (edge_type != AUDIO_EDGE_DIRECTION)
            settings->audio_last_stretched_samples = 0;

        vj_perform_initiate_edge_change(info, edge_type, prev_dir, cur_dir);
    }

#ifdef HAVE_JACK
    if (speed_changed) {
        const int sfd_now = veejay_track_align_current_sfd(info);
        const double fps_now = veejay_track_align_transport_fps(info);
        veejay_track_align_note_normal_state(info,
                                             veejay_track_align_is_normal_values(info, old_speed, sfd_now, fps_now),
                                             veejay_track_align_is_normal_values(info, effective_speed, sfd_now, fps_now),
                                             "speed-change");
    }
#endif

    if (force_seek && old_speed != 0 && effective_speed != 0)
        veejay_seek(info, effective_speed, max_sfd);

    return 1;
}

static int veejay_sync_adjusted_increment(veejay_t *info, int speed)
{
    int adjustment;

    adjustment = atomic_exchange_int(&info->settings->sync_adjust_frames, 0);
    if(adjustment < -4)
        adjustment = -4;
    else if(adjustment > 4)
        adjustment = 4;

    return speed + adjustment;
}

static void veejay_sync_start_tick(veejay_t *info)
{
    video_playback_setup *settings;
    long long target_us;
    int speed;

    settings = info->settings;
    if(!atomic_load_int(&settings->sync_start_armed))
        return;

    target_us = atomic_load_long_long(&settings->sync_start_realtime_us);
    if(target_us <= 0)
        return;

    {
        long long remaining_us = target_us - realtime_now_us();
        if(remaining_us > 50000LL)
            return;
        if(remaining_us > 0) {
            struct timespec deadline;
            deadline.tv_sec = (time_t)(target_us / 1000000LL);
            deadline.tv_nsec = (long)((target_us % 1000000LL) * 1000LL);
            while(clock_nanosleep(CLOCK_REALTIME,
                                  TIMER_ABSTIME,
                                  &deadline,
                                  NULL) == EINTR)
                ;
        }
    }

    if(!atomic_exchange_int(&settings->sync_start_armed, 0))
        return;

    speed = atomic_load_int(&settings->sync_start_speed);
    if(speed == 0)
        speed = 1;

    veejay_set_speed(info, speed, 0);
    veejay_video_mapping_publish(
        info,
        atomic_load_long_long(&settings->current_frame_num));
    veejay_transport_epoch_bump(info);
    veejay_msg(VEEJAY_MSG_INFO,
               "Synchronized playback started at speed %d",
               speed);
}

int veejay_hold_frame(veejay_t * info, int rel_resume_pos, int hold_pos)
{
    (void) rel_resume_pos;

    video_playback_setup *settings = (video_playback_setup *) info->settings;

    if(hold_pos <= 0) {
        veejay_source_hold_release(info, 1, 1);
        return 1;
    }

    if(atomic_load_int(&settings->hold_status))
        return 1;

    const int frames = vj_clampi(hold_pos, 1, 999);
    const int resume_speed =
        atomic_load_int(&settings->current_playback_speed);

    if(resume_speed != 0)
        settings->previous_playback_speed = resume_speed;

    veejay_set_speed(info, 0, 0);

    atomic_store_int(&settings->hold_resume, resume_speed);
    atomic_store_int(&settings->hold_pos, frames);
    atomic_store_int(&settings->hold_status, 1);

    veejay_msg(VEEJAY_MSG_INFO,
               "HOLD: Source paused for %d frame%s; FX continue",
               frames, frames == 1 ? "" : "s");

    return 1;
}


static void veejay_sample_resume_at(veejay_t *info, int cur_id)
{
    video_playback_setup *settings = info->settings;

    long pos = sample_get_resume(cur_id);
    long start = sample_get_startFrame(cur_id);
    long end = sample_get_endFrame(cur_id);

    pos = vj_clampl(pos, start, end);

    long long cur_frame = atomic_load_long_long(&settings->current_frame_num);

    if ((long long) pos != cur_frame) {
        int speed = atomic_load_int(&settings->current_playback_speed);
        int dir = playback_dir(speed);

        int edge_type = (pos == start) ? AUDIO_EDGE_RESET : AUDIO_EDGE_JUMP;

        if (dir == 0)
            edge_type = AUDIO_EDGE_SILENCE;

        atomic_store_int(&settings->audio_slice, 0);

        vj_perform_initiate_edge_change(
            info,
            edge_type,
            dir,
            dir
        );
    }

    veejay_set_frame(info, pos);

#ifdef HAVE_JACK
    veejay_audio_route_lock();
    veejay_audio_sync_route_resume(info, cur_id);
    vj_perform_audio_sync_sample_seek_rearm(info, cur_id, pos, "sample-activate");
    veejay_audio_route_unlock();
#endif

    veejay_msg(
        VEEJAY_MSG_DEBUG,
        "Sample %d continues with frame %ld",
        cur_id,
        pos
    );
}

int veejay_increase_frame(veejay_t *info, long num)
{
    video_playback_setup *settings = info->settings;

    long long current_frame_num = atomic_load_long_long(&settings->current_frame_num);
    long long min_frame_num = atomic_load_long_long(&settings->min_frame_num);
    long long max_frame_num = atomic_load_long_long(&settings->max_frame_num);
    long long next_frame = current_frame_num + (long long) num;

    int speed = atomic_load_int(&settings->current_playback_speed);

    if (num == 0)
        return 1;

    if (info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
        int s_start = 0;
        int s_end = 0;
        int s_loop = 0;
        int s_speed = speed;

        if (sample_get_short_info(info->uc->sample_id,
                                  &s_start,
                                  &s_end,
                                  &s_loop,
                                  &s_speed) != 0)
            return 0;

        (void) s_loop;

        min_frame_num = s_start;
        max_frame_num = s_end;
        speed = s_speed;

		if(speed == 0)
            return 1;
        next_frame = current_frame_num + (long long) num;
    }

    if (next_frame < min_frame_num)
        return 0;

    if (next_frame > max_frame_num)
        return 0;

    const int play_dir = playback_dir(speed);
    const int move_dir = (num > 0) ? 1 : -1;

    int edge_type = AUDIO_EDGE_NONE;

    if (play_dir == 0) {
        edge_type = AUDIO_EDGE_SILENCE;
    } else if (num < -1 || num > 1) {
        edge_type = (next_frame == min_frame_num) ?
            AUDIO_EDGE_RESET : AUDIO_EDGE_JUMP;
    } else if (move_dir != play_dir) {
        edge_type = AUDIO_EDGE_JUMP;
    }

    veejay_video_mapping_publish(info, next_frame);
    atomic_store_long_long(&settings->current_frame_num, next_frame);

#ifdef HAVE_JACK
    veejay_track_align_note_position_discontinuity(info, next_frame, "frame-step");
#endif

    if (edge_type != AUDIO_EDGE_NONE) {
        atomic_store_int(&settings->audio_slice, 0);

        vj_perform_initiate_edge_change(
            info,
            edge_type,
            play_dir,
            play_dir
        );
    }

    return 1;
}


int veejay_free(veejay_t * info)
{
	video_playback_setup *settings = (video_playback_setup *) info->settings;

    veejay_playback_close(info);

	vj_event_destroy(info);

	/* the WAV mux and the peak scanner hold clones of sample edit lists */
	vj_audio_mux_shutdown();
	vj_audio_peaks_shutdown();

	vj_tag_free();
   	
	sample_free(info->edit_list);

#ifdef HAVE_FREETYPE
    vj_font_destroy(info->font);
    info->font = NULL;
    vj_font_shutdown();
#endif

	if( info->plain_editlist )
		vj_el_free(info->plain_editlist);


	if( info->composite )
		composite_destroy( info->composite );

	if( info->settings->action_scheduler.state )
	{
		if(info->settings->action_scheduler.sl )
			free(info->settings->action_scheduler.sl );
		info->settings->action_scheduler.state = 0;
	}

	if( info->effect_frame1) free(info->effect_frame1);
	if( info->effect_frame_info) free(info->effect_frame_info);
	if( info->effect_frame2) free(info->effect_frame2);
	if( info->effect_info) free( info->effect_info );
	if( info->effect_frame3) free(info->effect_frame3);
	if( info->effect_frame_info2) free(info->effect_frame_info2);
	if( info->effect_frame4) free(info->effect_frame4);
	if( info->effect_info2) free( info->effect_info2 );

	if(info->global_chain) {
		for( int i = 0; i < SAMPLE_MAX_EFFECTS; i ++ ) {
			free(info->global_chain->fx_chain[i]);
		}
		free(info->global_chain);
	}

	if(info->multitrack_chain) {
		for( int i = 0; i < SAMPLE_MAX_EFFECTS; i ++ ) {
			free(info->multitrack_chain->fx_chain[i]);
		}
		free(info->multitrack_chain);
	}
	
    if( info->settings->transition.ptr ) {
        shapewipe_free(info->settings->transition.ptr);
    }

	if( info->dummy ) free(info->dummy );
	
    if(info->seq) {
        vj_pattern_runtime_free(info->seq->vims_pattern_runtime);
        info->seq->vims_pattern_runtime = NULL;
        if(info->seq->vims_pattern_data)
            free(info->seq->vims_pattern_data);
    }
    free( info->seq );
    free(info->status_what);
    free(info->homedir);
    free(info->uc);
    free(info->status_line);
    if(info->cpumask) free(info->cpumask);
    if(info->mask) free(info->mask);
    if(info->rlinks) free(info->rlinks);
    if(info->rmodes) free(info->rmodes );
    if(info->splitted_screens) free(info->splitted_screens);
    if(info->recording) {
        int i;
        for(i = 0; i < 4; i++) {
            if(info->recording->video.planes[i])
                free(info->recording->video.planes[i]);
        }
        if(info->recording->output_audio.buffer)
            free(info->recording->output_audio.buffer);
        if(info->recording->sync_audio.buffer)
            free(info->recording->sync_audio.buffer);
        free(info->recording);
    }
    if(info->perf) {
        vj_perf_destroy((vj_perf_context*)info->perf);
        info->perf = NULL;
    }
    free(settings);
    free(info);

    return 1;
}

static inline void safe_join(pthread_t *t, const char *name)
{
    if (t && *t) {
        pthread_join(*t, NULL);
        veejay_msg(VEEJAY_MSG_DEBUG, "%s thread finished.", name);
        *t = 0;
    }
}

static void veejay_request_stop_fast(veejay_t *info)
{
    video_playback_setup *settings = (video_playback_setup*) info->settings;

    atomic_store_int(&settings->state, LAVPLAY_STATE_STOP);
    atomic_store_int(&settings->first_audio_frame_ready, 1);
    atomic_store_int(&info->audio_running, 0);

#ifdef HAVE_JACK
    atomic_store_int(&settings->audio_beat.stop_request, 1);
    atomic_store_int(&settings->audio_beat.enabled, 0);
    atomic_store_int(&settings->audio_sync.stop_request, 1);
    atomic_store_int(&settings->audio_sync.enabled, 0);
#endif
}

static void veejay_wake_playback_waiters(veejay_t *info)
{
    video_playback_setup *settings = (video_playback_setup*) info->settings;

    veejay_request_stop_fast(info);

    pthread_mutex_lock(&settings->mutex);
    pthread_cond_broadcast(&settings->producer_wait_cv);
    pthread_cond_broadcast(&settings->renderer_wait_cv);
    pthread_cond_broadcast(&settings->data_ready_cv);
    pthread_mutex_unlock(&settings->mutex);

    pthread_mutex_lock(&settings->start_mutex);
    pthread_cond_broadcast(&settings->start_cond);
    pthread_mutex_unlock(&settings->start_mutex);
}

void veejay_busy(veejay_t * info)
{
	video_playback_setup *settings = (video_playback_setup*)(info->settings);

    veejay_msg(VEEJAY_MSG_DEBUG, "Waiting for threads to finish...");
    veejay_wake_playback_waiters(info);

    safe_join(&settings->renderer_thread, "Renderer");
    safe_join(&settings->producer_thread, "Producer");
    safe_join(&settings->audio_playback_thread, "Audio playback");
#ifdef HAVE_JACK
    safe_join(&settings->audio_beat_thread, "Audio beat");
    safe_join(&settings->audio_sync_thread, "Audio sync");
    vj_perform_audio_stop(info);
#endif

    veejay_msg(VEEJAY_MSG_INFO, "Playback engine terminated.");
}

void veejay_quit(veejay_t * info)
{
    veejay_wake_playback_waiters(info);
}


int veejay_set_frame(veejay_t *info, long framenum)
{
    video_playback_setup *settings = (video_playback_setup *)info->settings;

    veejay_source_hold_release(info, 1, 0);

    long long min_frame = atomic_load_long_long(&settings->min_frame_num);
    long long max_frame = atomic_load_long_long(&settings->max_frame_num);

    int sample_start = -1;

    if (framenum < min_frame)
        framenum = min_frame;
    if (framenum > max_frame)
        framenum = max_frame;

    if (info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
        int start = 0;
        int end = 0;
        int loop = 0;
        int speed = 0;

        if (sample_get_short_info(info->uc->sample_id,
                                  &start, &end, &loop, &speed) != 0)
            return 0;

        (void)loop;
        (void)speed;

        sample_start = start;

        if (framenum < start)
            framenum = start;
        if (framenum > end)
            framenum = end;

        if (framenum == start || framenum == end)
            sample_set_framedups(info->uc->sample_id, 0);
    } else if (info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG) {
        if (framenum > max_frame)
            framenum = max_frame;
    }

    long long current_frame_num =
        atomic_load_long_long(&settings->current_frame_num);

#ifdef HAVE_JACK
    int track_align_force_reset_edge =
        atomic_load_int(&settings->track_align_force_audio_edge_reset);
#endif

    if ((long long)framenum != current_frame_num) {
        const int dir = playback_dir(atomic_load_int(&settings->current_playback_speed));

        veejay_video_mapping_publish(info, (long long)framenum);
        veejay_transport_epoch_bump(info);

        int edge_type = AUDIO_EDGE_JUMP;
        if (dir == 0)
            edge_type = AUDIO_EDGE_SILENCE;
        else if (info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
            if (sample_start >= 0 && framenum == sample_start)
                edge_type = AUDIO_EDGE_RESET;
        } else {
            if ((long long)framenum == min_frame)
                edge_type = AUDIO_EDGE_RESET;
        }

#ifdef HAVE_JACK
        if (track_align_force_reset_edge) {
            atomic_store_int(&settings->track_align_force_audio_edge_reset, 0);
        }
#endif

        atomic_store_int(&settings->audio_slice, 0);
        settings->audio_last_stretched_samples = 0;

        vj_perform_initiate_edge_change(info, edge_type, dir, dir);
    }
#ifdef HAVE_JACK
    else if (track_align_force_reset_edge) {
        atomic_store_int(&settings->track_align_force_audio_edge_reset, 0);
    }
#endif

#ifdef HAVE_JACK
    if ((long long)framenum != current_frame_num)
        veejay_track_align_note_position_discontinuity(info, (long long)framenum, "set-frame");
#endif

    atomic_store_long_long(&settings->current_frame_num, framenum);
    return 1;
}

int	veejay_composite_active( veejay_t *info )
{
	return info->settings->composite;
}

void	veejay_auto_loop(veejay_t *info)
{
	if(info->uc->playback_mode == VJ_PLAYBACK_MODE_PLAIN)
	{
		char sam[32];
		int len;

        len = snprintf(sam, sizeof(sam), "%03d:0 -1;", VIMS_SAMPLE_NEW);
        if(len > 0 && len < (int)sizeof(sam))
            vj_event_parse_msg(info, sam, len);

        len = snprintf(sam, sizeof(sam), "%03d:-1;", VIMS_SAMPLE_SELECT);
        if(len > 0 && len < (int)sizeof(sam))
            vj_event_parse_msg(info, sam, len);
	}
}

void veejay_set_framerate_soft(veejay_t *info, float fps);
#ifdef HAVE_JACK
void vj_audio_beat_set_video_fps(vj_audio_beat_shared_t *s, double fps);
#endif

static void veejay_set_framerate_internal(veejay_t *info, float fps,
                                          int reset_presentation)
{
    video_playback_setup *settings = (video_playback_setup*) info->settings;

    fps = vj_runtime_clamp_fps(fps);

#ifdef HAVE_JACK
    if(reset_presentation)
        vj_audio_beat_set_video_fps(&settings->audio_beat, fps);
#endif

    if(settings->output_fps > 0.0f &&
       fabs((double)settings->output_fps - (double)fps) < 0.005)
    {
        return;
    }

    long long cur_frame = atomic_load_long_long(&settings->master_frame_num);
    if (cur_frame < 0)
        cur_frame = atomic_load_long_long(&settings->current_frame_num);
    if (cur_frame < 0)
        cur_frame = 0;

#ifdef HAVE_JACK
    const int align_speed_before = atomic_load_int(&settings->current_playback_speed);
    const int align_sfd_before = veejay_track_align_current_sfd(info);
    const double align_old_fps = veejay_track_align_transport_fps(info);
    const int align_was_normal = veejay_track_align_is_normal_values(info,
                                                                     align_speed_before,
                                                                     align_sfd_before,
                                                                     align_old_fps);
#endif

    double old_spvf;
    double epoch_s;
    long long epoch_frame;
    double retime_s;
    double master_s;
    double media_fps;
    double new_runtime_rate;
    int using_audio_clock = 0;

    pthread_mutex_lock(&(settings->control_mutex));

    old_spvf = settings->spvf;
    if (old_spvf <= 0.0)
        old_spvf = vj_runtime_spvf_from_fps(settings->output_fps > 0.0f ? settings->output_fps : fps);

    epoch_s = atomic_load_double(&settings->fps_epoch_s);
    epoch_frame = atomic_load_long_long(&settings->fps_epoch_frame);

    master_s = vj_runtime_master_clock_now_s(info, &using_audio_clock);

    if (epoch_s <= 0.0) {
        epoch_s = master_s;
        epoch_frame = cur_frame;
    }

    retime_s = epoch_s + ((double)(cur_frame - epoch_frame) * old_spvf);

    if(using_audio_clock) {
        double max_audio_delta = old_spvf;
        if(max_audio_delta < 0.020)
            max_audio_delta = 0.020;
        else if(max_audio_delta > 0.080)
            max_audio_delta = 0.080;

        if(retime_s < master_s - max_audio_delta ||
           retime_s > master_s + max_audio_delta)
        {
            retime_s = master_s;
        }
    }
    else if(retime_s < master_s - (old_spvf * 2.0) || retime_s > master_s + 1.0) {
        retime_s = master_s;
    }

    atomic_store_double(&settings->fps_epoch_s, retime_s);
    atomic_store_long_long(&settings->fps_epoch_frame, cur_frame);

    settings->spvf = vj_runtime_spvf_from_fps(fps);
    settings->usec_per_frame = vj_el_get_usec_per_frame(fps);
    settings->output_fps = fps;
    media_fps = (info->edit_list && info->edit_list->video_fps > 0.0) ? info->edit_list->video_fps : fps;
    new_runtime_rate = (double)fps / media_fps;
    atomic_store_double(&settings->runtime_playback_rate, new_runtime_rate);
    if(reset_presentation) {
        settings->fps_generation++;
        __atomic_add_fetch(&settings->video_present_epoch, 1, __ATOMIC_RELEASE);
    }

    vj_runtime_update_frame_fps(info, fps);

    pthread_mutex_unlock(&(settings->control_mutex));

#ifdef HAVE_JACK
    /* Runtime framerate changes may be automated every frame. Track Align treats them
     * as leaving/returning to the external source clock only when the exact
     * floating-point FPS crosses the source-FPS tolerance; no integer FPS
     * truncation is used here.
     */
    {
        const int align_speed_after = atomic_load_int(&settings->current_playback_speed);
        const int align_sfd_after = veejay_track_align_current_sfd(info);
        const int align_is_normal = veejay_track_align_is_normal_values(info,
                                                                        align_speed_after,
                                                                        align_sfd_after,
                                                                        (double)fps);

        veejay_track_align_note_normal_state(info,
                                             align_was_normal,
                                             align_is_normal,
                                             "runtime-fps");
        if(atomic_load_int(&settings->track_align_linear_active))
            veejay_track_align_integrate_linear_active(info, "runtime-fps");
    }
    if(veejay_track_align_current_clip_active(info))
        vj_audio_sync_set_track_align_video_fps(&settings->audio_sync,
                                                veejay_track_align_media_fps(info));
#endif
}

void veejay_set_framerate(veejay_t *info, float fps)
{
    veejay_set_framerate_internal(info, fps, 1);
}

void veejay_set_framerate_soft(veejay_t *info, float fps)
{
    veejay_set_framerate_internal(info, fps, 0);
}


int veejay_init_editlist(veejay_t * info)
{
    video_playback_setup *settings =
	(video_playback_setup *) info->settings;

    editlist *el = info->edit_list;

	atomic_store_long_long(&settings->min_frame_num, 0);
	atomic_store_long_long(&settings->max_frame_num, (long long) el->total_frames);

    if (info->audio==AUDIO_PLAY && info->dummy->arate > 0)
    {
		settings->spas = 1.0 / (double) info->dummy->arate;
    }
    else
    {
 		settings->spas = 0.0;
    }

	if(info->video_output_height == 0 && info->video_output_width == 0) {
		info->video_output_width = el->video_width;
		info->video_output_height = el->video_height;
		veejay_msg(VEEJAY_MSG_WARNING, "Output dimensions not setup, using video resolution %dx%d", el->video_width, el->video_height);
	}

    return 0;
}

int	veejay_stop_playing_sample( veejay_t *info, int new_sample_id )
{
	video_playback_setup *settings = info->settings;
	int tx_active = atomic_load_int(&settings->transition.active);
    long long current_frame_num = atomic_load_long_long(&settings->current_frame_num);
	if( tx_active ) {
        return 0;
    }
	
	if( info->composite ) {
		if( info->settings->composite == 2 ) {
			info->settings->composite = 1; // back to top
		} 
	}

	sample_chain_free( info->uc->sample_id,0);
	sample_set_framedups(info->uc->sample_id,0);

	sample_set_resume(info->uc->sample_id, (long)current_frame_num);

	return 1;
}
static  void	veejay_stop_playing_stream( veejay_t *info, int new_stream_id )
{
	video_playback_setup *settings = info->settings;
	int tx_active = atomic_load_int(&settings->transition.active);
    if( tx_active ) {
        return;
    }

	vj_tag_disable( info->uc->sample_id );
	if( info->composite ) {
		if( info->settings->composite == 2 ) {
			info->settings->composite = 1;
		}
	}

	vj_tag_chain_free( info->uc->sample_id, 0);
}

static const char *vj_playback_mode_label(int pm)
{
    switch (pm) {
        case VJ_PLAYBACK_MODE_PLAIN:  return "plain";
        case VJ_PLAYBACK_MODE_SAMPLE: return "sample";
        case VJ_PLAYBACK_MODE_TAG:    return "stream";
        default:                      return "unknown";
    }
}

static const char *vj_looptype_label(int looptype)
{
    switch (looptype) {
        case 0: return "none";
        case 1: return "normal";
        case 2: return "pingpong";
        case 3: return "random";
        default: return "unknown";
    }
}

#ifdef HAVE_DEBUG_SEQUENCER
static void veejay_log_sample_transport_state(veejay_t *info,
                                              const char *where,
                                              int sample_id)
{
    int start = 0;
    int end = 0;
    int looptype = 0;
    int speed = 0;

    if (sample_get_short_info(sample_id, &start, &end, &looptype, &speed) != 0)
        return;

    video_playback_setup *settings = info->settings;
    const long resume = sample_get_resume(sample_id);
    const long long cur = atomic_load_long_long(&settings->current_frame_num);
    const long long min = atomic_load_long_long(&settings->min_frame_num);
    const long long max = atomic_load_long_long(&settings->max_frame_num);
    const int seq_active = info->seq ? info->seq->active : 0;
    const int seq_slot = info->seq ? info->seq->current : -1;
    const int boundary = atomic_load_int(&settings->sequence_boundary);

    veejay_msg(VEEJAY_MSG_DEBUG,
               "[SEQ] %s sample=%d range=%d..%d resume=%ld transport=%lld minmax=%lld..%lld speed=%d slow=%d loop=%s loops=%d seq=%d slot=%d boundary=%d",
               where ? where : "state",
               sample_id,
               start,
               end,
               resume,
               cur,
               min,
               max,
               speed,
               sample_get_framedup(sample_id),
               vj_looptype_label(looptype),
               sample_get_loops(sample_id),
               seq_active,
               seq_slot,
               boundary);
}
#endif

int veejay_start_playing_sample(veejay_t *info, int sample_id)
{
    video_playback_setup *settings = info->settings;
    int looptype, speed, start, end;

    if(info->last_tag_id > 0) {
        vj_tag_set_ndi_tally(info->last_tag_id, 0, 0);
        info->last_tag_id = 0;
    }

    editlist *E = sample_get_editlist(sample_id);
    info->current_edit_list = E;
    veejay_reset_el_buffer(info);

    sample_get_short_info(sample_id, &start, &end, &looptype, &speed);

    settings->first_frame = 1;

    atomic_store_int(&settings->sequence_boundary, 0);
    settings->sequence_random_id = 0;
    settings->sequence_random_ticks_left = 0;

    atomic_store_long_long(&settings->min_frame_num, 0);
    atomic_store_long_long(&settings->max_frame_num,
                           (long long)sample_video_length(sample_id));

    info->uc->sample_id = sample_id;
    info->last_sample_id = sample_id;

    info->sfd = sample_get_framedup(sample_id);

    sample_set_loop_stats(sample_id, 0);
    sample_set_loops(sample_id, -1);

    if (speed != 0)
        settings->previous_playback_speed = speed;

    veejay_set_speed(info, speed, 1);

    vj_perform_global_chain_reset(info);

    veejay_msg(VEEJAY_MSG_INFO,
               "Playing sample %d (range %d..%d, speed %d, slow %d, loop %s, transport before seed %lld)",
               sample_id,
               start,
               end,
               speed,
               info->sfd,
               vj_looptype_label(looptype),
               atomic_load_long_long(&settings->current_frame_num));

#ifdef HAVE_DEBUG_SEQUENCER
    veejay_log_sample_transport_state(info, "start-sample", sample_id);
#endif

    return 1;
}


static int veejay_start_playing_stream(veejay_t *info, int stream_id)
{
    video_playback_setup *settings = info->settings;

    if(info->last_tag_id > 0 && info->last_tag_id != stream_id)
        vj_tag_set_ndi_tally(info->last_tag_id, 0, 0);

    if (vj_tag_enable(stream_id) <= 0) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "Unable to activate stream %d",
                   stream_id);
        return 0;
    }

    int expected_speed = 0;
    __atomic_compare_exchange_n(&settings->current_playback_speed,
                                &expected_speed, 1, 0,
                                __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);

    atomic_store_int(&settings->sequence_boundary, 0);
    settings->sequence_random_id = 0;
    settings->sequence_random_ticks_left = 0;

    int buffered_duration = vj_tag_get_buffer_duration(stream_id);
    int transport_length = vj_tag_buffer_active(stream_id)
        ? (buffered_duration > 0 ? buffered_duration : 1)
        : vj_tag_get_n_frames(stream_id);
    if(transport_length < 1)
        transport_length = 1;

    atomic_store_long_long(&settings->min_frame_num, 0);
    atomic_store_long_long(&settings->max_frame_num, (long long)(transport_length - 1));
    atomic_store_long_long(&settings->current_frame_num, 0);

    info->last_tag_id = stream_id;
    info->uc->sample_id = stream_id;
    vj_tag_set_ndi_tally(stream_id, info->ndi_tally_enabled ? 1 : 0, 0);

    veejay_msg(VEEJAY_MSG_INFO,
               "Playing stream %d (%ld - %ld)",
               stream_id,
               settings->min_frame_num,
               settings->max_frame_num);

    info->current_edit_list = info->edit_list;

    veejay_reset_el_buffer(info);

    vj_tag_set_loop_stats(stream_id, 0);
    vj_tag_set_loops(stream_id, -1);

    vj_perform_global_chain_reset(info);

    return 1;
}

static void veejay_seq_prepare_sample_position(veejay_t *info, int sample_id)
{
    int start = 0;
    int end = 0;
    int loop = 0;
    int speed = 0;

    if (sample_get_short_info(sample_id, &start, &end, &loop, &speed) != 0)
        return;

#ifdef HAVE_DEBUG_SEQUENCER
    const long old_resume = sample_get_resume(sample_id);
    const long long old_frame = info && info->settings ?
        atomic_load_long_long(&info->settings->current_frame_num) : -1;
#endif

    sample_set_loop_stats(sample_id, 0);
    sample_set_loops(sample_id, -1);
    sample_set_resume_override(sample_id, -1);

    const int resume = (speed < 0) ? end : start;
    sample_set_resume(sample_id, resume);

#ifdef HAVE_DEBUG_SEQUENCER
    if (info && info->settings) {
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[SEQ] seed sample=%d range=%d..%d speed=%d loop=%s old_resume=%ld new_resume=%d old_transport=%lld bank=%d slot=%d",
                   sample_id,
                   start,
                   end,
                   speed,
                   vj_looptype_label(loop),
                   old_resume,
                   resume,
                   old_frame,
                   info->seq ? info->seq->active_bank : -1,
                   info->seq ? info->seq->current : -1);
    }
#endif
}

/*
 * Move the playing sample to its relative frame 0: the effective start
 * (marker in, if set) when playing forward, the effective end when playing
 * in reverse.  Loop counters, the resume override and frame duplication are
 * reset as well, so a fixed-length capture such as the sample recorder covers
 * whole loops beginning with the first frame.
 */
long veejay_sample_rewind(veejay_t *info, int sample_id)
{
    if(!info || !info->uc ||
       info->uc->playback_mode != VJ_PLAYBACK_MODE_SAMPLE ||
       info->uc->sample_id != sample_id ||
       !sample_exists(sample_id))
        return -1;

    veejay_seq_prepare_sample_position(info, sample_id);
    sample_set_framedups(sample_id, 0);
    veejay_sample_resume_at(info, sample_id);

    {
        vj_fx_transport_t *fxt = sample_get_fx_transport(sample_id);
        long long range_start = 0, range_end = 0;
        if(fxt && sample_fx_transport_range(sample_id, &range_start, &range_end))
            vj_fx_transport_reset(fxt, range_start, range_end);
    }

    return sample_get_resume(sample_id);
}

static int veejay_sequence_bank_valid(int bank)
{
    return bank >= 0 && bank < VJ_SEQUENCE_BANKS;
}

static int veejay_sequence_selected_bank_mask(veejay_t *info)
{
    sequencer_t *seq = info ? info->seq : NULL;
    int active_bank;
    int mask;

    if(!seq)
        return 0;

    active_bank = seq->active_bank;
    if(!veejay_sequence_bank_valid(active_bank))
        active_bank = 0;

    mask = seq->selected_bank_mask & ((1 << VJ_SEQUENCE_BANKS) - 1);
    if(mask == 0)
        mask = (1 << active_bank);

    mask |= (1 << active_bank);
    seq->selected_bank_mask = mask;

    return mask;
}

static int veejay_sequence_count_slots(const seq_sample_t *samples)
{
    int count = 0;

    for(int i = 0; i < MAX_SEQUENCES; i++)
        if(samples[i].sample_id > 0)
            count++;

    return count;
}

static void veejay_sequence_store_active_bank(veejay_t *info)
{
    sequencer_t *seq = info ? info->seq : NULL;
    int bank;

    if(!seq)
        return;

    bank = seq->active_bank;
    if(!veejay_sequence_bank_valid(bank))
        bank = 0;

    veejay_memcpy(seq->banks[bank].samples,
                  seq->samples,
                  sizeof(seq_sample_t) * MAX_SEQUENCES);
    seq->banks[bank].size = veejay_sequence_count_slots(seq->samples);
    seq->banks[bank].current = seq->current;
    seq->size = seq->banks[bank].size;
}

static void veejay_sequence_prepare_selected_sample_positions(veejay_t *info)
{
    int mask = veejay_sequence_selected_bank_mask(info);

    if(!info->seq)
        return;

    veejay_sequence_store_active_bank(info);

    for(int bank = 0; bank < VJ_SEQUENCE_BANKS; bank++) {
        if(!(mask & (1 << bank)))
            continue;

        for(int i = 0; i < MAX_SEQUENCES; i++) {
            seq_sample_t *entry = &info->seq->banks[bank].samples[i];

            if(entry->type != 0)
                continue;

            int id = entry->sample_id;
            if(id <= 0 || !sample_exists(id))
                continue;

            veejay_seq_prepare_sample_position(info, id);
        }
    }
}

void veejay_change_playback_mode(veejay_t *info, int new_pm, int sample_id)
{
    video_playback_setup *settings = info->settings;
    int current_pm = info->uc->playback_mode;
    int cur_id = info->uc->sample_id;

    veejay_msg(VEEJAY_MSG_DEBUG,
               "[PLAYBACK] change %s:%d -> %s:%d seq=%d slot=%d transition_ready=%d transport=%lld",
               vj_playback_mode_label(current_pm),
               cur_id,
               vj_playback_mode_label(new_pm),
               sample_id,
               info->seq ? info->seq->active : 0,
               info->seq ? info->seq->current : -1,
               settings->transition.ready,
               atomic_load_long_long(&settings->current_frame_num));

    if(new_pm != VJ_PLAYBACK_MODE_SAMPLE &&
       settings->randplayer.mode != RANDMODE_INACTIVE) {
        settings->randplayer.mode = RANDMODE_INACTIVE;
        settings->randplayer.next_id = 0;
        settings->randplayer.next_mode = VJ_PLAYBACK_MODE_SAMPLE;
        settings->randplayer.min_delay = 0;
        settings->randplayer.max_delay = 0;
    }

    if (new_pm == VJ_PLAYBACK_MODE_SAMPLE) {
        if (!sample_exists(sample_id)) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "[Playback] Sample %d does not exist",
                       sample_id);
            return;
        }
    }
    else if (new_pm == VJ_PLAYBACK_MODE_TAG) {
        if (!vj_tag_exists(sample_id)) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "[Playback] Stream %d does not exist",
                       sample_id);
            return;
        }
    }
    else if (new_pm == VJ_PLAYBACK_MODE_PLAIN) {
        if (info->edit_list->video_frames < 1) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "[Playback] No video frames in EditList");
            return;
        }
    }

    if(atomic_load_int(&settings->manual_transition) &&
       atomic_load_int(&settings->transition.active) &&
       !settings->transition.ready)
    {
        vj_perform_reset_transition(info);
    }

    const int source_changed = current_pm != new_pm || cur_id != sample_id;

    if(source_changed) {
        const long long mapping_frame =
            (new_pm == VJ_PLAYBACK_MODE_PLAIN) ? 0 :
            atomic_load_long_long(&settings->current_frame_num);
        veejay_video_mapping_publish(info, mapping_frame);
        veejay_transport_epoch_bump(info);
    }

    veejay_source_hold_release(info, 1, 0);

    if (current_pm == VJ_PLAYBACK_MODE_SAMPLE) {
        if (cur_id == sample_id && new_pm == VJ_PLAYBACK_MODE_SAMPLE) {
            if (!info->seq->active) {
                if (info->settings->sample_restart) {
                    veejay_msg(VEEJAY_MSG_INFO,
                               "[Playback] Restarting Sample %d",
                               cur_id);
                    sample_set_resume_override(cur_id, -1);
                    veejay_sample_resume_at(info, cur_id);
                }
                else {
                    veejay_msg(VEEJAY_MSG_INFO,
                               "[Playback] (Continuous mode) Sample %d already playing",
                               sample_id);
                }
                return;
            }
        }
        else {
            veejay_msg(VEEJAY_MSG_INFO,
                       "[Playback] Stopping Sample %d",
                       cur_id);
            veejay_stop_playing_sample(info, cur_id);
        }
    }

    if (current_pm == VJ_PLAYBACK_MODE_TAG) {
        if (cur_id != sample_id || new_pm != VJ_PLAYBACK_MODE_TAG) {
            veejay_msg(VEEJAY_MSG_INFO,
                       "[Playback] Stopping Stream %d",
                       cur_id);
            veejay_stop_playing_stream(info, cur_id);
        }
    }

    atomic_store_int(&settings->sequence_boundary, 0);
    settings->sequence_random_id = 0;
    settings->sequence_random_ticks_left = 0;

    if (new_pm == VJ_PLAYBACK_MODE_PLAIN) {
        info->uc->playback_mode = new_pm;
        info->current_edit_list = info->edit_list;
        veejay_reset_el_buffer(info);

        atomic_store_long_long(&settings->min_frame_num, 0);
        atomic_store_long_long(&settings->max_frame_num,
                               (long long)info->edit_list->total_frames);
        atomic_store_long_long(&settings->current_frame_num, 0);
    }
    else if (new_pm == VJ_PLAYBACK_MODE_TAG) {
        info->uc->playback_mode = new_pm;

        int buffered_duration = vj_tag_get_buffer_duration(sample_id);
        int transport_length = vj_tag_buffer_active(sample_id)
            ? (buffered_duration > 0 ? buffered_duration : 1)
            : vj_tag_get_n_frames(sample_id);
        if(transport_length < 1)
            transport_length = 1;

        atomic_store_long_long(&settings->min_frame_num, 0);
        atomic_store_long_long(&settings->max_frame_num, (long long)(transport_length - 1));
        atomic_store_long_long(&settings->current_frame_num, 0);

        veejay_start_playing_stream(info, sample_id);
    }
    else if (new_pm == VJ_PLAYBACK_MODE_SAMPLE) {
        info->uc->playback_mode = new_pm;
        veejay_start_playing_sample(info, sample_id);
    }

    if (info->seq->active) {
        if (new_pm == VJ_PLAYBACK_MODE_SAMPLE) {
            veejay_seq_prepare_sample_position(info, sample_id);

            long pos = sample_get_resume(sample_id);
            veejay_set_frame(info, pos);
#ifdef HAVE_DEBUG_SEQUENCER
            veejay_log_sample_transport_state(info, "post-seed", sample_id);
#endif
        }
        else if (new_pm == VJ_PLAYBACK_MODE_TAG ||
                 new_pm == VJ_PLAYBACK_MODE_PLAIN) {
            veejay_set_frame(info, 0);
        }

        int next_id = sample_id;
        int next_bank = info->seq->active_bank;
        int next_slot = info->seq->current;
        int next_mode = new_pm;

        next_id = vj_perform_next_sequence(info, &next_mode, &next_bank, &next_slot);

        vj_perform_setup_transition(info,
                                    next_id,
                                    next_mode,
                                    sample_id,
                                    new_pm,
                                    next_bank,
                                    next_slot);
    }
    else if (new_pm == VJ_PLAYBACK_MODE_SAMPLE) {
        veejay_sample_resume_at(info, sample_id);
    }
}

void veejay_change_playback_mode_transition(veejay_t *info,
                                             int new_pm,
                                             int sample_id)
{
    video_playback_setup *settings = info->settings;
    const int current_pm = info->uc->playback_mode;
    const int current_id = info->uc->sample_id;
    const int source_changed =
        current_pm != new_pm || current_id != sample_id;
    const int sequence_active = info->seq && info->seq->active;

    if(sequence_active) {
        vj_perform_reset_transition(info);
        veejay_change_playback_mode(info, new_pm, sample_id);
        return;
    }

    if(!settings->transition.ready &&
       atomic_load_int(&settings->transition.active))
    {
        const int armed_target_matches =
            atomic_load_int(&settings->transition.global_state) &&
            settings->transition.next_id == sample_id &&
            settings->transition.next_type == new_pm;
        
        if(armed_target_matches)
            return;

        const int request_is_source_a =
            (new_pm == current_pm && sample_id == current_id);
        
        const int duplicate_request =
            (new_pm == settings->transition.next_type &&
             sample_id == settings->transition.next_id);
        
        if(request_is_source_a || duplicate_request) {
            vj_perform_reset_transition(info);
            if(request_is_source_a || !source_changed)
                return;
        } else {
            vj_perform_reset_transition(info);
            if(!source_changed)
                return;
        }
    }

    if(source_changed &&
       !settings->transition.ready &&
       vj_perform_setup_manual_transition(info,
                                           sample_id,
                                           new_pm,
                                           current_id,
                                           current_pm))
    {
        veejay_source_hold_release(info, 1, 0);
        return;
    }

    veejay_change_playback_mode(info, new_pm, sample_id);
}

void veejay_sample_set_initial_positions(veejay_t *info)
{
    int first_type = 0;
    int first_slot = 0;
    int first_id;

    if(!info->seq)
        return;

    veejay_sequence_prepare_selected_sample_positions(info);

    first_id = vj_perform_get_next_sequence_id(info, &first_type, 0, &first_slot);
    if(first_id <= 0)
        return;

    info->seq->current = first_slot;
    if(veejay_sequence_bank_valid(info->seq->active_bank))
        info->seq->banks[info->seq->active_bank].current = first_slot;

    veejay_change_playback_mode(
        info,
        (first_type == 0 || first_type == VJ_PLAYBACK_MODE_SAMPLE
            ? VJ_PLAYBACK_MODE_SAMPLE
            : VJ_PLAYBACK_MODE_TAG),
        first_id);
}

void veejay_prepare_sample_positions(int id)
{
    veejay_seq_prepare_sample_position(NULL, id);
}

void veejay_reset_sample_positions(veejay_t *info, int sample_id)
{
    if(sample_id == -1) {
        veejay_sequence_prepare_selected_sample_positions(info);
    }
    else {
        if(sample_id <= 0 || !sample_exists(sample_id))
            return;

        veejay_seq_prepare_sample_position(info, sample_id);
    }
}

void veejay_set_sample(veejay_t * info, int sampleid)
{
   	if ( info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG)
	{
		veejay_start_playing_stream(info,sampleid );
   	}
    else if( info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
	{
		if( info->uc->sample_id != sampleid )
			veejay_start_playing_sample(info, sampleid);
	}
}

int veejay_create_tag(veejay_t * info, int type, char *filename,
			int index, int channel, int device)
{
	if( type == VJ_TAG_TYPE_NET || type == VJ_TAG_TYPE_MCAST ) {
		if( (filename != NULL) && ((strcasecmp( filename, "localhost" ) == 0)  || (strcmp( filename, "127.0.0.1" ) == 0)) ) {
			if( channel == info->uc->port )	{
				veejay_msg(VEEJAY_MSG_ERROR, "It makes no sense to connect to myself (%s - %d)",
					filename,channel);
				return 0;
			}	   
		}
	}

	int id = vj_tag_new(type, filename, index, info->edit_list, info->pixel_format, channel, device,info->settings->composite );
	char descr[200];
	veejay_memset(descr,0,200);
	vj_tag_get_by_type(id,type,descr);
	if(id > 0 )	{
		info->nstreams++;
		veejay_msg(VEEJAY_MSG_INFO, "New Input Stream '%s' with ID %d created",descr, id );
		return id;
	} else	{
		veejay_msg(VEEJAY_MSG_ERROR, "Failed to create new Input Stream '%s'", descr );
    	}

 	return 0;
}

static int veejay_find_ndi_stream(const char *source_name)
{
    if(!source_name || !*source_name)
        return 0;
    const int highest = vj_tag_highest();
    for(int id = 1; id <= highest; id++) {
        if(!vj_tag_exists(id) || vj_tag_get_type(id) != VJ_TAG_TYPE_NDI)
            continue;
        vj_tag *tag = vj_tag_get(id);
        if(tag && tag->source_name && strcmp(tag->source_name, source_name) == 0)
            return id;
    }
    return 0;
}

int veejay_create_ndi_stream(veejay_t *info, const char *source_name)
{
    if(!source_name || !*source_name)
        return 0;

    int id = veejay_find_ndi_stream(source_name);
    if(id <= 0) {
        id = veejay_create_tag(info, VJ_TAG_TYPE_NDI, (char*)source_name,
                               info->nstreams, 0, 0);
        if(id <= 0)
            return 0;
    }

    info->ndi_stream_id = id;
    info->uc->playback_mode = VJ_PLAYBACK_MODE_TAG;
    info->uc->sample_id = id;
    info->current_edit_list = info->edit_list;
    if(!veejay_start_playing_stream(info, id)) {
        info->ndi_stream_id = 0;
        return 0;
    }
    return id;
}


void veejay_stop_sampling(veejay_t * info)
{
    if(info->last_tag_id > 0) {
        vj_tag_set_ndi_tally(info->last_tag_id, 0, 0);
        info->last_tag_id = 0;
    }
    info->uc->playback_mode = VJ_PLAYBACK_MODE_PLAIN;
    info->uc->sample_id = 0;
    info->uc->sample_start = 0;
    info->uc->sample_end = 0;
    info->current_edit_list = info->edit_list;
}

static int veejay_cond_wait_stop_poll(video_playback_setup *settings, pthread_cond_t *cv)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_nsec += 50000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_nsec -= 1000000000L;
        ts.tv_sec++;
    }

    pthread_cond_timedwait(cv, &settings->mutex, &ts);

    return atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP;
}

VJ_LIB_LOCAL vj_video_packet_t *veejay_video_queue_reserve_packet(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    int idx = -1;

    pthread_mutex_lock(&settings->mutex);
    for (;;) {
        for (int i = 0; i < VIDEO_QUEUE_LEN; i++) {
            if (settings->states[i] == BUFFER_FREE) {
                idx = i;
                break;
            }
        }
        if (idx >= 0)
            break;

        if (atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP) {
            pthread_mutex_unlock(&settings->mutex);
            return NULL;
        }
        if (veejay_cond_wait_stop_poll(settings, &settings->producer_wait_cv)) {
            pthread_mutex_unlock(&settings->mutex);
            return NULL;
        }
    }

    vj_video_packet_t *packet = &settings->video_packets[idx];
    settings->states[idx] = BUFFER_RESERVED;
    packet->queue_index = idx;
    packet->sequence = 0;
    packet->timeline_frame = -1;
    packet->source_frame = -1;
    packet->pts_s = 0.0;
    packet->duration_s = 0.0;
    packet->fps_generation = 0;
    packet->present_epoch = 0;
    packet->transport_epoch = 0;
    packet->video_mapping_epoch = 0;
    packet->flags = 0;
    packet->frame->queue_index = idx;

    pthread_mutex_unlock(&settings->mutex);
    return packet;
}

VJ_LIB_LOCAL void veejay_video_queue_post_packet(veejay_t *info,
                                                  vj_video_packet_t *packet)
{
    video_playback_setup *settings = info->settings;
    const int idx = packet->queue_index;

    pthread_mutex_lock(&settings->mutex);
    packet->sequence = settings->next_seq++;
    settings->states[idx] = BUFFER_FILLED;
    pthread_cond_signal(&settings->renderer_wait_cv);
    pthread_mutex_unlock(&settings->mutex);
}

VJ_LIB_LOCAL vj_video_packet_t *veejay_video_queue_get_packet(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    int idx = -1;

    pthread_mutex_lock(&settings->mutex);
    for (;;) {
        uint64_t best_seq = UINT64_MAX;
        idx = -1;
        for (int i = 0; i < VIDEO_QUEUE_LEN; i++) {
            vj_video_packet_t *packet = &settings->video_packets[i];
            if (settings->states[i] == BUFFER_FILLED && packet->sequence < best_seq) {
                best_seq = packet->sequence;
                idx = i;
            }
        }

        if (idx >= 0)
            break;

        if (atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP) {
            pthread_mutex_unlock(&settings->mutex);
            return NULL;
        }

        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        ts.tv_nsec += 10000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_nsec -= 1000000000L;
            ts.tv_sec++;
        }

        int wait_rc = pthread_cond_timedwait(&settings->renderer_wait_cv,
                                             &settings->mutex,
                                             &ts);
        if (wait_rc == ETIMEDOUT) {
            pthread_mutex_unlock(&settings->mutex);
            return NULL;
        }
    }

    settings->states[idx] = BUFFER_IN_RENDER;
    pthread_mutex_unlock(&settings->mutex);
    return &settings->video_packets[idx];
}

VJ_LIB_LOCAL void veejay_video_queue_return_packet(veejay_t *info,
                                                    vj_video_packet_t *packet)
{
    video_playback_setup *settings = info->settings;
    const int idx = packet->queue_index;

    pthread_mutex_lock(&settings->mutex);
    settings->states[idx] = BUFFER_FREE;
    pthread_cond_signal(&settings->producer_wait_cv);
    pthread_mutex_unlock(&settings->mutex);
}

static int veejay_output_present_non_sdl_primary(veejay_t *info,
                                                 VJFrame *frame)
{
    switch(info->video_out) {
        case VIDEO_OUT_SDL:
            return 1;

        case 4:
        case 6: {
            const uint64_t present_start = vj_perf_now_ns();
            const int result = vj_yuv_put_frame(info->y4m, frame->data);
            vj_perf_record((vj_perf_context*)info->perf,
                           VJ_PERF_STAGE_UPLOAD_PRESENT,
                           present_start, vj_perf_now_ns());
            if(result == -1) {
                veejay_msg(VEEJAY_MSG_ERROR, "[OUTPUT] Failed to write Y4M frame");
                veejay_change_state(info, LAVPLAY_STATE_STOP);
                return 0;
            }
            return 1;
        }

        default:
            return 1;
    }
}

static void veejay_output_push_vloopback(veejay_t *info, VJFrame *frame)
{
    if(info->vloopback && vj_vloopback_fill_buffer(info->vloopback, frame))
        vj_vloopback_write(info->vloopback);
}

static int veejay_output_push_split(veejay_t *info, VJFrame *frame)
{
    if(!info->splitter || !info->settings->splitscreen)
        return 0;
    vj_split_process(info->splitter, frame);
    vj_split_render(info->splitter);
    return 1;
}

static int veejay_output_push_network(veejay_t *info, VJFrame *frame)
{
    video_playback_setup *settings = info->settings;
    int active = 0;

    if(atomic_load_int(&settings->unicast_frame_sender)) {
        vj_perform_send_primary_frame_s2(info, 0, info->uc->current_link, frame);
        active = 1;
    }

    if(settings->mcast_frame_sender && settings->use_vims_mcast) {
        vj_perform_send_primary_frame_s2(info, 1, info->uc->current_link, frame);
        active = 1;
    }
    return active;
}

static int veejay_output_push_shm(veejay_t *info, VJFrame *frame)
{
    if(!info->shm || vj_shm_get_status(info->shm) != 1)
        return 0;

    int plane_sizes[4] = {
        frame->len,
        frame->uv_len,
        frame->uv_len,
        0
    };

    if(vj_shm_write(info->shm, frame->data, plane_sizes) == -1)
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[OUTPUT] Failed to write frame to shared resource");
    return 1;
}

static void veejay_output_push_screenshot(veejay_t *info, VJFrame *frame)
{
#ifdef HAVE_JPEG
#ifdef USE_GDK_PIXBUF
    if(atomic_load_int(&info->uc->take_screenshot) == 1) {
        atomic_store_int(&info->uc->take_screenshot, 0);
        if(!vj_picture_save(info->settings->export_image,
                            frame->data,
                            info->video_output_width,
                            info->video_output_height,
                            get_ffmpeg_pixfmt(info->pixel_format)))
        {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Unable to write frame %lld to image as '%s'",
                       frame->frame_num,
                       info->settings->export_image);
        }
    }
#endif
#endif
}

typedef struct {
    VJFrame *source_frame;
    VJFrame *frame;
    long long timeline_frame;
#ifdef HAVE_SDL
    int sdl_prepared;
    vj_sdl_present_timing_t sdl_timing;
#endif
} veejay_prepared_output_t;

#ifdef HAVE_SDL
static int veejay_output_sdl_active(veejay_t *info)
{
    return info && info->sdl &&
           atomic_load_int(&info->sdl_output_enabled) &&
           atomic_load_int(&info->sdl_output_initialized);
}
#endif

static int veejay_output_prepare_frame(veejay_t *info,
                                       VJFrame *source_frame,
                                       long long timeline_frame,
                                       veejay_prepared_output_t *prepared)
{
    video_playback_setup *settings = info->settings;
    if(!source_frame || !prepared)
        return 0;

    veejay_memset(prepared, 0, sizeof(*prepared));
    prepared->source_frame = source_frame;
    prepared->timeline_frame = timeline_frame;

    uint64_t stage_start;
    int graph_pattern = VJ_OUTPUT_PATTERN_PROGRAM;
    stage_start = vj_perf_now_ns();
    VJFrame *frame = vj_output_graph_process_ex((vj_output_graph*)info->output_graph,
                                                 source_frame, &graph_pattern);
    vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_OUTPUT_GRAPH,
                   stage_start, vj_perf_now_ns());

    if(info->instance_role == VJ_INSTANCE_ROLE_OUTPUT) {
        veejay_output_capture_pre_projection(info, frame);
        if(info->settings->composite) {
            stage_start = vj_perf_now_ns();
            frame = veejay_output_apply_projection(info, frame);
            vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_COMPOSITE,
                           stage_start, vj_perf_now_ns());
        }
    }
    else if(graph_pattern != VJ_OUTPUT_PATTERN_PROGRAM && info->settings->composite) {
        stage_start = vj_perf_now_ns();
        frame = veejay_output_apply_pattern_projection(info, frame);
        vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_COMPOSITE,
                       stage_start, vj_perf_now_ns());
    }

    prepared->frame = frame;

#ifdef HAVE_SDL
    if(veejay_output_sdl_active(info) && atomic_load_int(&settings->sdl_visible)) {
        if(!vj_sdl_prepare_frame(info->sdl, frame, &prepared->sdl_timing)) {
            if(info->video_out == VIDEO_OUT_SDL)
                return 0;
        }
        else
            prepared->sdl_prepared = 1;
    }
#endif

    return 1;
}

static int veejay_output_present_prepared(veejay_t *info,
                                          veejay_prepared_output_t *prepared)
{
    video_playback_setup *settings = info->settings;
    if(!prepared || !prepared->frame)
        return 0;

#ifdef HAVE_SDL

    if(prepared->sdl_prepared &&
        atomic_load_int(&settings->sdl_visible) &&
       !vj_sdl_present_prepared(info->sdl, &prepared->sdl_timing))
    {
        prepared->sdl_prepared = 0;
        if(info->video_out == VIDEO_OUT_SDL)
            return 0;
    }
    prepared->sdl_prepared = 0;
#endif

    return veejay_output_present_non_sdl_primary(info, prepared->frame);
}

static void veejay_output_discard_prepared(veejay_t *info,
                                           veejay_prepared_output_t *prepared)
{
#ifdef HAVE_SDL
    if(info && prepared && prepared->sdl_prepared && info->sdl) {
        vj_sdl_discard_prepared(info->sdl);
        prepared->sdl_prepared = 0;
    }
#else
    (void)info;
    (void)prepared;
#endif
}

static void veejay_output_publish_prepared(veejay_t *info,
                                           veejay_prepared_output_t *prepared)
{
    VJFrame *source_frame = prepared->source_frame;
    VJFrame *frame = prepared->frame;
    uint64_t stage_start;

    /* A program instance publishes the composed program frame. Output and
     * standalone instances publish their final mapped frame. Publication is
     * kept after local presentation so preparing SDL early cannot expose a
     * future frame to SHM, NDI, vloopback, or network consumers. */
    if(info->instance_role == VJ_INSTANCE_ROLE_PROGRAM) {
        stage_start = vj_perf_now_ns();
        if(veejay_output_push_shm(info, source_frame))
            vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_SHM_WRITE,
                           stage_start, vj_perf_now_ns());
    }

    veejay_output_push_vloopback(info, frame);

    stage_start = vj_perf_now_ns();
    if(veejay_output_push_split(info, frame))
        vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_SPLIT,
                       stage_start, vj_perf_now_ns());

    stage_start = vj_perf_now_ns();
    VJFrame *network_frame =
        info->instance_role == VJ_INSTANCE_ROLE_PROGRAM ? source_frame : frame;
    if(veejay_output_push_network(info, network_frame))
        vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_NETWORK,
                       stage_start, vj_perf_now_ns());

    if(info->instance_role != VJ_INSTANCE_ROLE_PROGRAM) {
        stage_start = vj_perf_now_ns();
        if(veejay_output_push_shm(info, frame))
            vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_SHM_WRITE,
                           stage_start, vj_perf_now_ns());
    }

    vj_ndi_sender *ndi_sender = veejay_ndi_sender_acquire(info);
    if(ndi_sender) {
        VJFrame *ndi_frame = info->instance_role == VJ_INSTANCE_ROLE_PROGRAM ? source_frame : frame;
        vj_ndi_sender_send_video(ndi_sender, ndi_frame);
    }
    veejay_ndi_sender_release(ndi_sender);

    veejay_output_push_screenshot(info, frame);

    atomic_store_long_long(&info->settings->display_frame.seq,
                           prepared->timeline_frame);
}

static void veejay_output_push_frame(veejay_t *info,
                                     VJFrame *source_frame,
                                     long long timeline_frame)
{
    veejay_prepared_output_t prepared;

    if(!veejay_output_prepare_frame(info, source_frame, timeline_frame,
                                    &prepared))
        return;
    if(!veejay_output_present_prepared(info, &prepared)) {
        veejay_output_discard_prepared(info, &prepared);
        return;
    }
    veejay_output_publish_prepared(info, &prepared);
}

static int veejay_pipe_status_token_count(const char *s)
{
    int count = 0;
    int in_token = 0;

    if(!s)
        return 0;

    while(*s) {
        const unsigned char c = (unsigned char)*s++;
        if(c > ' ') {
            if(!in_token) {
                count++;
                in_token = 1;
            }
        } else {
            in_token = 0;
        }
    }

    return count;
}

static char *veejay_pipe_write_zero_base_status(char *ptr)
{
    for(int i = 0; i < VJ_STATUS_BASE_TOKENS; i++)
        ptr = vj_sprintf(ptr, 0);

    *ptr = '\0';
    return ptr;
}

static char *veejay_pipe_pad_status_tokens(char *start, char *ptr, int expected_tokens)
{
    int tokens = veejay_pipe_status_token_count(start);

    while(tokens < expected_tokens) {
        ptr = vj_sprintf(ptr, 0);
        tokens++;
    }

    return ptr;
}

static inline int veejay_record_audio_source_status(video_playback_setup *settings)
{
#ifndef HAVE_JACK
    return VJ_RECORD_AUDIO_SOURCE_ORIGINAL;
#endif

    int source = VJ_RECORD_AUDIO_SOURCE_AUTO;

    if(settings)
        source = atomic_load_int(&settings->record_audio_source);

    source = source < VJ_RECORD_AUDIO_SOURCE_AUTO
        ? VJ_RECORD_AUDIO_SOURCE_AUTO
        : (source > VJ_RECORD_AUDIO_SOURCE_SILENCE
            ? VJ_RECORD_AUDIO_SOURCE_SILENCE
            : source);

    return source;
}

static inline int veejay_audio_beat_runtime_action(int action)
{
#ifdef HAVE_JACK
    switch(action) {
        case VJ_AUDIO_BEAT_ACTION_AUTO_FX:
        case VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX:
        case VJ_AUDIO_BEAT_ACTION_BREAK_BEAT:
            return action;
        default:
            return VJ_AUDIO_BEAT_ACTION_NONE;
    }
#else
    (void)action;
    return 0;
#endif
}

static char *veejay_pipe_append_audio_beat_status(veejay_t *info, char *ptr)
{
    video_playback_setup *settings = info->settings;
    const int audio_mute = settings->audio_mute;
    const int record_audio_source = veejay_record_audio_source_status(settings);
#ifdef HAVE_JACK
    vj_audio_beat_snapshot_t snap;
    int ok = 0;

    if(info && info->settings)
        ok = vj_audio_beat_get_snapshot(&info->settings->audio_beat, &snap);

#define AB_PCT(v_) \
    ((int)((((v_) < 0.0f) ? 0.0f : (((v_) > 1.0f) ? 1.0f : (v_))) * 100.0f) + 0.5f)

#define AB_BPM10(v_) \
    ((int)((((v_) < 0.0f) ? 0.0f : (((v_) > 9999.9f) ? 9999.9f : (v_))) * 10.0f) + 0.5f)

#define AB_AGE(v_) \
    ((int)(((v_) < 0 || (v_) > 999999L) ? 999999L : (v_)))

#define AB_POS(v_) \
    ((int)(((v_) < 0) ? 0 : (v_)))

    ptr = vj_sprintf(ptr, ok ? (snap.enabled ? 1 : 0) : 0);         /* 39 */
    ptr = vj_sprintf(ptr, ok ? (snap.open ? 1 : 0) : 0);            /* 40 */
    ptr = vj_sprintf(ptr, ok ? AB_PCT(snap.level) : 0);             /* 41 */
    ptr = vj_sprintf(ptr, ok ? AB_PCT(snap.transient) : 0);         /* 42 */
    ptr = vj_sprintf(ptr, ok ? AB_POS((int)snap.hits) : 0);         /* 43 */
    ptr = vj_sprintf(ptr, ok ? AB_PCT(snap.envelope) : 0);          /* 44 */
    ptr = vj_sprintf(ptr, ok ? AB_PCT(snap.flux) : 0);              /* 45 */
    ptr = vj_sprintf(ptr, ok ? AB_PCT(snap.bass) : 0);              /* 46 */
    ptr = vj_sprintf(ptr, ok ? AB_PCT(snap.mid) : 0);               /* 47 */
    ptr = vj_sprintf(ptr, ok ? AB_PCT(snap.high) : 0);              /* 48 */
    ptr = vj_sprintf(ptr, ok ? AB_PCT(snap.beat_pulse) : 0);        /* 49 */
    ptr = vj_sprintf(ptr, ok ? AB_PCT(snap.beat_gate) : 0);         /* 50 */
    ptr = vj_sprintf(ptr, ok ? AB_BPM10(snap.bpm) : 0);             /* 51 */
    ptr = vj_sprintf(ptr, ok ? AB_AGE(snap.beat_age_ms) : 999999);  /* 52 */
    ptr = vj_sprintf(ptr, ok ? AB_POS(snap.sample_rate) : 0);       /* 53 */
    ptr = vj_sprintf(ptr, ok ? AB_POS(snap.hit_seq) : 0);           /* 54 */
    ptr = vj_sprintf(ptr, audio_mute);                              /* 55 */
    ptr = vj_sprintf(ptr, record_audio_source);                     /* 56 */
    {
        int action = ok ? vj_audio_beat_get_action(&info->settings->audio_beat) : 0;
        ptr = vj_sprintf(ptr, veejay_audio_beat_runtime_action(action)); /* 57 */
    }
#undef AB_POS
#undef AB_AGE
#undef AB_BPM10
#undef AB_PCT

#else
    ptr = vj_sprintf(ptr, 0);       /* 39 enabled */
    ptr = vj_sprintf(ptr, 0);       /* 40 open */
    ptr = vj_sprintf(ptr, 0);       /* 41 level */
    ptr = vj_sprintf(ptr, 0);       /* 42 transient */
    ptr = vj_sprintf(ptr, 0);       /* 43 hits */
    ptr = vj_sprintf(ptr, 0);       /* 44 envelope */
    ptr = vj_sprintf(ptr, 0);       /* 45 flux */
    ptr = vj_sprintf(ptr, 0);       /* 46 bass */
    ptr = vj_sprintf(ptr, 0);       /* 47 mid */
    ptr = vj_sprintf(ptr, 0);       /* 48 high */
    ptr = vj_sprintf(ptr, 0);       /* 49 pulse */
    ptr = vj_sprintf(ptr, 0);       /* 50 gate */
    ptr = vj_sprintf(ptr, 0);       /* 51 bpm_x10 */
    ptr = vj_sprintf(ptr, 999999);  /* 52 age_ms */
    ptr = vj_sprintf(ptr, 0);       /* 53 sample_rate */
    ptr = vj_sprintf(ptr, 0);       /* 54 hit_seq */
    ptr = vj_sprintf(ptr, 1);       /* 55 muted */
    ptr = vj_sprintf(ptr, record_audio_source); /* 56 */
    ptr = vj_sprintf(ptr, 0);       /* 57 action */
#endif

    return ptr;
}

static char *veejay_pipe_append_audio_sync_status(veejay_t *info, char *ptr)
{
#ifdef HAVE_JACK
    vj_audio_sync_snapshot_t snap;
    int ok = 0;

    if(info && info->settings)
        ok = vj_audio_sync_get_snapshot(&info->settings->audio_sync, &snap);

#define AS_PCT(v_) \
    ((int)((((v_) < 0.0f) ? 0.0f : (((v_) > 1.0f) ? 1.0f : (v_))) * 100.0f) + 0.5f)

#define AS_BPM10(v_) \
    ((int)((((v_) < 0.0f) ? 0.0f : (((v_) > 9999.9f) ? 9999.9f : (v_))) * 10.0f) + 0.5f)

#define AS_POS(v_) \
    ((int)(((v_) < 0) ? 0 : (v_)))

#define AS_RATIO1000(v_) \
    ((int)((((v_) < 0.001) ? 0.001 : (((v_) > 9.999) ? 9.999 : (v_))) * 1000.0) + 0.5)

#define AS_CORR100(v_) \
    ((int)((((v_) < 0.0) ? 0.0 : (((v_) > 9.999) ? 9.999 : (v_))) * 100.0) + 0.5)

    ptr = vj_sprintf(ptr, ok ? snap.enabled : 0);                         /* 58 */
    ptr = vj_sprintf(ptr, ok ? snap.open : 0);                            /* 59 */
    ptr = vj_sprintf(ptr, ok ? snap.running : 0);                         /* 60 */
    ptr = vj_sprintf(ptr, ok ? snap.mode : 0);                            /* 61 */
    ptr = vj_sprintf(ptr, ok ? snap.source : 0);                          /* 62 */
    ptr = vj_sprintf(ptr, ok ? AS_POS(snap.channels) : 0);                /* 63 */
    ptr = vj_sprintf(ptr, ok ? AS_POS(snap.sample_rate) : 0);             /* 64 */
    ptr = vj_sprintf(ptr, ok ? AS_PCT(snap.level) : 0);                   /* 65 */
    ptr = vj_sprintf(ptr, ok ? AS_PCT(snap.transient) : 0);               /* 66 */
    ptr = vj_sprintf(ptr, ok ? AS_BPM10(snap.bpm) : 0);                   /* 67 */
    ptr = vj_sprintf(ptr, ok ? AS_PCT(snap.beat_phase) : 0);              /* 68 */
    ptr = vj_sprintf(ptr, ok ? AS_PCT(snap.confidence) : 0);              /* 69 */
    ptr = vj_sprintf(ptr, ok ? ((snap.mode != VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW && vj_audio_sync_mode_uses_external_playback(snap.mode) && snap.open) ? 1 : 0) : 0); /* 70 external playback active */
    ptr = vj_sprintf(ptr, ok ? AS_RATIO1000(snap.bridge_ratio) : 1000);   /* 71 */
    ptr = vj_sprintf(ptr, ok ? AS_CORR100(snap.bridge_correction) : 100); /* 72 */
    ptr = vj_sprintf(ptr, ok ? snap.target_mode : 0);                     /* 73 */
    ptr = vj_sprintf(ptr, ok ? AS_BPM10(snap.target_bpm) : 0);            /* 74 */
    ptr = vj_sprintf(ptr, ok ? AS_PCT(snap.target_confidence) : 0);       /* 75 */
    ptr = vj_sprintf(ptr, ok ? AS_POS(snap.max_correction_pct) : 0);      /* 76 */
    ptr = vj_sprintf(ptr, ok ? AS_POS(snap.bridge_state) : 0);            /* 77 */
    ptr = vj_sprintf(ptr, ok ? AS_POS(snap.track_align_locked) : 0);      /* 78 */
    ptr = vj_sprintf(ptr, ok ? snap.track_align_offset_ms : 0);           /* 79 */
    ptr = vj_sprintf(ptr, ok ? AS_POS(snap.track_align_confidence_pct) : 0); /* 80 */
    ptr = vj_sprintf(ptr, ok ? snap.track_align_correction_ppm : 0);      /* 81 */
    ptr = vj_sprintf(ptr, ok ? AS_POS(snap.track_align_state) : 0);       /* 82 */

#undef AS_CORR100
#undef AS_RATIO1000
#undef AS_POS
#undef AS_BPM10
#undef AS_PCT

#else
    for(int i = 0; i < VJ_AUDIO_SYNC_STATUS_TOKENS; i++) {
        ptr = vj_sprintf(ptr, 0);
    }
#endif

    return ptr;
}

static char *veejay_pipe_append_zero_chain_entry_status(char *ptr)
{
    for(int i = 0; i < VJ_CHAIN_ENTRY_STATUS_TOKENS; i++)
        ptr = vj_sprintf(ptr, 0);

    return ptr;
}

static int veejay_pipe_chain_entry_display_arg(veejay_t *info, sample_eff_chain *entry, int param_nr)
{
    int value = entry->arg[param_nr];

    if(info && info->settings && entry->kf_status && entry->kf) {
        int kf_value = value;
        long long n_frame = atomic_load_long_long(&info->settings->fx_frame_num);

        if(get_keyframe_value(entry->kf, n_frame, param_nr, &kf_value))
            value = kf_value;
    }

    return value;
}

static int veejay_pipe_beat_hint_drives_param(int effect_id, int param_nr)
{
#ifdef VJ_BEAT_F_REJECT
    const vj_beat_param_hint_t *hint = vje_get_beat_hint(effect_id, param_nr);

    if(!hint)
        return 0;

    return hint->klass != VJ_BEAT_OFF && !(hint->flags & VJ_BEAT_F_REJECT);
#else
    (void)effect_id;
    (void)param_nr;
    return 0;
#endif
}

static uint32_t veejay_pipe_effective_beat_param_mask(sample_eff_chain *entry, int num_params)
{
    uint32_t raw;
    uint32_t hinted = 0;

    if(!entry || entry->effect_id <= 0 || num_params <= 0)
        return 0;

    raw = sample_eff_chain_beat_param_mask(entry);

    if(num_params > SAMPLE_MAX_PARAMETERS)
        num_params = SAMPLE_MAX_PARAMETERS;

    for(int i = 0; i < num_params; i++)
    {
        if(veejay_pipe_beat_hint_drives_param(entry->effect_id, i))
            hinted |= SAMPLE_BEAT_PARAM_BIT(i);
    }

    if(hinted == 0)
        return raw;

    return raw & hinted;
}

static char *veejay_pipe_append_chain_entry_status(veejay_t *info, char *ptr)
{
    sample_eff_chain **src = NULL;
    sample_eff_chain *entry = NULL;
    int current_id;
    int entry_id = -1;
    int effect_id;
    int is_video;
    int num_params;

    if(!info->uc)
        return veejay_pipe_append_zero_chain_entry_status(ptr);

    current_id = info->uc->sample_id;

    if(info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
        src = sample_get_effect_chain(current_id);
        entry_id = sample_get_selected_entry(current_id);
    }
    else if(info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG) {
        src = vj_tag_get_effect_chain(current_id);
        entry_id = vj_tag_get_selected_entry(current_id);
    }

    if(!src || entry_id < 0 || entry_id >= SAMPLE_MAX_EFFECTS)
        return veejay_pipe_append_zero_chain_entry_status(ptr);

    entry = src[entry_id];
    if(!entry)
        return veejay_pipe_append_zero_chain_entry_status(ptr);

    effect_id = entry->effect_id;
    if(effect_id <= 0 || !vje_is_valid(effect_id))
        return veejay_pipe_append_zero_chain_entry_status(ptr);

    is_video = vje_get_extra_frame(effect_id) ? 1 : 0;
    num_params = vje_get_num_params(effect_id);
    if(num_params < 0)
        num_params = 0;
    else if(num_params > VJ_STATUS_CHAIN_ENTRY_PARAMETERS)
        num_params = VJ_STATUS_CHAIN_ENTRY_PARAMETERS;

    ptr = vj_sprintf(ptr, effect_id);              /* 83 */
    ptr = vj_sprintf(ptr, is_video);               /* 84 */
    ptr = vj_sprintf(ptr, num_params);             /* 85 */
    ptr = vj_sprintf(ptr, entry->kf_type);         /* 86 */
    ptr = vj_sprintf(ptr, entry->kf_status);       /* 87 */
    ptr = vj_sprintf(ptr, 0);                      /* 88 transition enabled */
    ptr = vj_sprintf(ptr, (int)veejay_pipe_effective_beat_param_mask(entry, num_params)); /* 89 effective beat parameter ownership mask */
    ptr = vj_sprintf(ptr, entry->source_type);     /* 90 */
    ptr = vj_sprintf(ptr, entry->channel);         /* 91 */
    ptr = vj_sprintf(ptr, entry->e_flag);          /* 92 */
    ptr = vj_sprintf(ptr, entry->beat_flag);       /* 93 */
    ptr = vj_sprintf(ptr, entry->is_rendering);    /* 94 */

    for(int i = 0; i < VJ_STATUS_CHAIN_ENTRY_PARAMETERS; i++) {
        int value = 0;

        if(i < num_params)
            value = veejay_pipe_chain_entry_display_arg(info, entry, i);

        ptr = vj_sprintf(ptr, value); /* 95..110 */
    }

    return ptr;
}

static char *veejay_pipe_append_sequence_status(veejay_t *info, char *ptr)
{
    sequencer_t *seq = info->seq;

    if(!seq) {
        for(int i = 0; i < VJ_SEQUENCE_STATUS_TOKENS - 1; i++)
            ptr = vj_sprintf(ptr, 0);
        ptr = vj_sprintf(ptr,
                         VJ_SEQUENCE_STATUS_PACK_TRANSPORT(
                             0, -1, veejay_transport_epoch_get(info)));
        return ptr;
    }

    ptr = vj_sprintf(ptr, seq->active_bank);
    ptr = vj_sprintf(ptr, (int)seq->revision);
    ptr = vj_sprintf(ptr, seq->size);

    for(int i = 0; i < VJ_SEQUENCE_BANKS; i++)
        ptr = vj_sprintf(ptr, (int)seq->banks[i].revision);

    int active_bank = seq->active_bank;
    if(active_bank < 0 || active_bank >= VJ_SEQUENCE_BANKS)
        active_bank = 0;
    int selected_mask = seq->selected_bank_mask & ((1 << VJ_SEQUENCE_BANKS) - 1);
    if(selected_mask == 0)
        selected_mask = (1 << active_bank);
    selected_mask |= (1 << active_bank);
    ptr = vj_sprintf(ptr,
                     VJ_SEQUENCE_STATUS_PACK_TRANSPORT(
                         selected_mask,
                         seq->queued_bank,
                         veejay_transport_epoch_get(info)));

    return ptr;
}

static int veejay_pipe_current_sample_audio_volume(veejay_t *info)
{
    int volume = 100;

    if(info && info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
        int sample_id = info->uc->sample_id;

        if(sample_exists(sample_id)) {
            volume = sample_get_audio_volume(sample_id);
            if(volume < 0)
                volume = 100;
        }
    }

    if(volume < 0)
        return 0;
    if(volume > 100)
        return 100;

    return volume;
}

static char *veejay_pipe_append_audio_mixer_status(veejay_t *info, char *ptr)
{
    ptr = vj_sprintf(ptr, veejay_pipe_current_sample_audio_volume(info));
    ptr = vj_sprintf(ptr, vj_perform_get_audio_mix_mode(info));
    ptr = vj_sprintf(ptr, vj_perform_get_audio_mix_crossfade(info));

    return ptr;
}

static char *veejay_pipe_append_stream_trickplay_status(veejay_t *info, char *ptr)
{
    int enabled = 0;
    int capacity = 0;
    int filled = 0;
    int position = 0;
    int speed = 0;
    int direction = 0;
    int mode = VJ_TAG_TRICKPLAY_LIVE;
    int state = VJ_TAG_BUFFER_STATE_UNSUPPORTED;

    if(info && info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG) {
        vj_tag_buffer_get_status(info->uc->sample_id,
                                 &enabled,
                                 &capacity,
                                 &filled,
                                 &position,
                                 &speed,
                                 &direction,
                                 &mode,
                                 &state);
    }

    ptr = vj_sprintf(ptr, enabled);
    ptr = vj_sprintf(ptr, capacity);
    ptr = vj_sprintf(ptr, filled);
    ptr = vj_sprintf(ptr, position);
    ptr = vj_sprintf(ptr, speed);
    ptr = vj_sprintf(ptr, direction);
    ptr = vj_sprintf(ptr, mode);
    ptr = vj_sprintf(ptr, state);

    return ptr;
}

static int veejay_status_clamp_i32(long v)
{
    if(v < -2147483647L)
        return -2147483647;
    if(v > 2147483647L)
        return 2147483647;
    return (int)v;
}

static char *veejay_pipe_append_sample_audio_sync_status(veejay_t *info, char *ptr)
{
    int source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int profile = 0;
    int mode = 0;
    long video_anchor = 0;
    long wav_anchor_ms = 0;
    int lock_delta = 0;
    int lock_confidence = 0;
    int wav_length_ms = 0;
    int wav_loop = 0;

    if(info && info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
        int sample_id = info->uc->sample_id;
        if(sample_id > 0 && sample_exists(sample_id)) {
            sample_get_audio_sync_profile(sample_id,
                                          &source,
                                          &profile,
                                          &mode,
                                          &video_anchor,
                                          &wav_anchor_ms,
                                          &lock_delta,
                                          &lock_confidence);
            if(source == SAMPLE_AUDIO_SYNC_SOURCE_WAV &&
               profile > 0 && profile <= VJ_AUDIO_SYNC_WAV_PROFILES &&
               info->settings &&
               info->settings->audio_sync_wav_profiles[profile - 1].used)
            {
                wav_length_ms = info->settings->audio_sync_wav_profiles[profile - 1].length_ms;
                wav_loop = info->settings->audio_sync_wav_profiles[profile - 1].loop ? 1 : 0;
            }
        }
    }

    ptr = vj_sprintf(ptr, source);
    ptr = vj_sprintf(ptr, profile);
    ptr = vj_sprintf(ptr, mode);
    ptr = vj_sprintf(ptr, veejay_status_clamp_i32(video_anchor));
    ptr = vj_sprintf(ptr, veejay_status_clamp_i32(wav_anchor_ms));
    ptr = vj_sprintf(ptr, lock_delta);
    ptr = vj_sprintf(ptr, lock_confidence);
    ptr = vj_sprintf(ptr, veejay_status_clamp_i32(wav_length_ms));
    ptr = vj_sprintf(ptr, wav_loop);

    return ptr;
}

static char *veejay_pipe_append_alpha_status(veejay_t *info, char *ptr)
{
    video_playback_setup *settings = info ? info->settings : NULL;
    int enabled = settings && settings->clear_alpha ? 1 : 0;
    int value = settings ? settings->alpha_value : 0;

    if(value < 0)
        value = 0;
    else if(value > 255)
        value = 255;

    ptr = vj_sprintf(ptr, enabled);
    ptr = vj_sprintf(ptr, value);

    return ptr;
}

static char *veejay_pipe_append_multitrack_status(veejay_t *info, char *ptr)
{
    video_playback_setup *settings = info ? info->settings : NULL;

    if(!settings) {
        for(int i = 0; i < VJ_MULTITRACK_STATUS_TOKENS; i++)
            ptr = vj_sprintf(ptr, 0);
        return ptr;
    }

    ptr = vj_sprintf(ptr, atomic_load_int(&settings->multitrack_transition_active));
    ptr = vj_sprintf(ptr, atomic_load_int(&settings->multitrack_transition_progress));
    ptr = vj_sprintf(ptr, atomic_load_int(&settings->multitrack_program_stream_id));
    ptr = vj_sprintf(ptr, atomic_load_int(&settings->multitrack_preview_stream_id));
    ptr = vj_sprintf(ptr, atomic_load_int(&settings->multitrack_program_layer));
    ptr = vj_sprintf(ptr, atomic_load_int(&settings->multitrack_transition_layer));
    ptr = vj_sprintf(ptr, atomic_load_int(&settings->multitrack_layer0_entry));
    ptr = vj_sprintf(ptr, atomic_load_int(&settings->multitrack_layer1_entry));
    ptr = vj_sprintf(ptr, atomic_load_int(&settings->multitrack_layer0_opacity));
    ptr = vj_sprintf(ptr, atomic_load_int(&settings->multitrack_layer1_opacity));
    return ptr;
}

static char *veejay_pipe_append_fx_transport_status(veejay_t *info, char *ptr)
{
    vj_fx_transport_t *t = NULL;
    long long range_start = 0, range_end = 0, lo = 0, hi = 0;
    int ok = 0;

    if(info && info->uc && info->settings) {
        const int id = info->uc->sample_id;
        if(info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
            t = sample_get_fx_transport(id);
            ok = (t && sample_fx_transport_range(id, &range_start, &range_end));
        }
        else if(info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG) {
            t = vj_tag_get_fx_transport(id);
            ok = (t && vj_tag_fx_transport_range(id, &range_start, &range_end));
        }
    }

    if(!ok) {
        for(int i = 0; i < VJ_FX_TRANSPORT_STATUS_TOKENS; i++)
            ptr = vj_sprintf(ptr, 0);
        return ptr;
    }

    vj_fx_transport_bounds(t, range_start, range_end, &lo, &hi);

    ptr = vj_sprintf(ptr, t->mode);
    ptr = vj_sprintf(ptr, (int) atomic_load_long_long(&info->settings->fx_frame_num));
    ptr = vj_sprintf(ptr, t->looptype);
    ptr = vj_sprintf(ptr, t->speed);
    ptr = vj_sprintf(ptr, t->direction);
    ptr = vj_sprintf(ptr, t->repeat);
    ptr = vj_sprintf(ptr, (int) lo);
    ptr = vj_sprintf(ptr, (int) hi);
    ptr = vj_sprintf(ptr, t->step);
    ptr = vj_sprintf(ptr, t->nudge);
    ptr = vj_sprintf(ptr, t->stiffness);
    ptr = vj_sprintf(ptr, t->damping);
    ptr = vj_sprintf(ptr, t->lag);
    return ptr;
}

static char *veejay_pipe_append_geometry_status(char *ptr)
{
    vj_geometry_result_t g;
    vj_geometry_get(&g);
    ptr = vj_sprintf(ptr, g.source);
    ptr = vj_sprintf(ptr, g.count);
    ptr = vj_sprintf(ptr, g.cx);
    ptr = vj_sprintf(ptr, g.cy);
    ptr = vj_sprintf(ptr, g.spread);
    ptr = vj_sprintf(ptr, g.hull_area);
    ptr = vj_sprintf(ptr, g.circularity);
    ptr = vj_sprintf(ptr, g.elongation);
    ptr = vj_sprintf(ptr, g.zone);
    return ptr;
}

#ifdef HAVE_JACK
static int veejay_audio_sync_wav_position_status(veejay_t *info, int *drift_out);
int veejay_audio_sync_wav_slot_mask(veejay_t *info);
#endif

/*
 * WAV playhead, output meter and master gain (VJ_STATUS_AUDIO_WAV_POSITION_MS
 * .. VJ_STATUS_AUDIO_WAV_SLOT_MASK). The output peak is reset each time the
 * status line is written, once per cycle for all clients.
 */
/*
 * VJ_STATUS_AUDIO_DYN_MODE .. VJ_STATUS_AUDIO_DYN_GAIN_REDUCTION (192..195):
 * the master dynamics settings and the largest gain reduction since the
 * previous status line.
 */
/*
 * VJ_STATUS_SLOW_MODE (199): how the playing sample fills the frames repeated
 * by its frame repeat, -1 when no sample plays.
 */
static char *veejay_pipe_append_slow_motion_status(veejay_t *info, char *ptr)
{
    int mode = -1;

    if(info && info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE &&
       info->uc->sample_id > 0)
        mode = sample_get_slow_mode(info->uc->sample_id);

    return vj_sprintf(ptr, mode);
}

static char *veejay_pipe_append_audio_dynamics_status(char *ptr)
{
    int mode = VJ_AUDIO_DYN_DEFAULT_MODE;
    int ceiling = VJ_AUDIO_DYN_DEFAULT_CEILING;
    int release = VJ_AUDIO_DYN_DEFAULT_RELEASE;

    vj_audio_dyn_get(&mode, &ceiling, &release);
    ptr = vj_sprintf(ptr, mode);
    ptr = vj_sprintf(ptr, ceiling);
    ptr = vj_sprintf(ptr, release);
    ptr = vj_sprintf(ptr, vj_audio_dyn_take_gain_reduction());
    return ptr;
}

static char *veejay_pipe_append_audio_output_status(veejay_t *info, char *ptr)
{
#ifdef HAVE_JACK
    video_playback_setup *settings = info->settings;
    int drift = 0;
    int position = veejay_audio_sync_wav_position_status(info, &drift);
    int volume = vj_jack_get_volume();
    long long peak = (long long)vj_perform_audio_output_peak_take();
    long long xruns = (long long)atomic_load_int(&settings->xruns) +
                      (long long)(info->audio == AUDIO_PLAY ? vj_jack_underruns() : 0);
    long clips = vj_perform_audio_output_clip_blocks();

    /* permille of full scale, as written: after the master volume and the
       master dynamics */
    peak = (peak * 1000LL) / 32767LL;
    if(peak > 1000)
        peak = 1000;

    ptr = vj_sprintf(ptr, position);
    ptr = vj_sprintf(ptr, drift);
    ptr = vj_sprintf(ptr, (int)peak);
    ptr = vj_sprintf(ptr, veejay_status_clamp_i32(clips));
    ptr = vj_sprintf(ptr, veejay_status_clamp_i32((long)xruns));
    ptr = vj_sprintf(ptr, volume);
    ptr = vj_sprintf(ptr, veejay_audio_sync_wav_slot_mask(info));
#else
    (void)info;
    ptr = vj_sprintf(ptr, -1);
    ptr = vj_sprintf(ptr, 0);
    ptr = vj_sprintf(ptr, 0);
    ptr = vj_sprintf(ptr, 0);
    ptr = vj_sprintf(ptr, 0);
    ptr = vj_sprintf(ptr, 100);
    ptr = vj_sprintf(ptr, 0);
#endif
    return ptr;
}

static char *veejay_pipe_append_audio_beat_config_status(veejay_t *info, char *ptr)
{
#ifdef HAVE_JACK
    vj_audio_beat_shared_t *s = NULL;

    if(info && info->settings)
        s = &info->settings->audio_beat;

    ptr = vj_sprintf(ptr, s ? vj_audio_beat_get_freeze_ms(s) : 90);
    ptr = vj_sprintf(ptr, s ? vj_audio_beat_get_cooldown_ms(s) : 240);
    ptr = vj_sprintf(ptr, s ? vj_audio_beat_get_threshold(s) : 145);
    ptr = vj_sprintf(ptr, s ? vj_audio_beat_get_input_channels(s) : 2);
    ptr = vj_sprintf(ptr, s ? vj_audio_beat_get_pulse_ms(s) : 180);
    ptr = vj_sprintf(ptr, s ? vj_audio_beat_get_gate_ms(s) : 90);
    ptr = vj_sprintf(ptr, s ? vj_audio_beat_get_auto_mode(s) : 2);
    ptr = vj_sprintf(ptr, s ? vj_audio_beat_get_auto_amount(s) : 75);
    ptr = vj_sprintf(ptr, s ? vj_audio_beat_get_scratch_sensitivity(s) : 50);
    ptr = vj_sprintf(ptr, s ? vj_audio_beat_get_source_loss_pause(s) : 1);
    ptr = vj_sprintf(ptr, s ? vj_audio_beat_get_monitor_latency_ms(s) : VJ_AUDIO_BEAT_MONITOR_LATENCY_DEFAULT_MS);
    ptr = vj_sprintf(ptr, s ? vj_audio_beat_get_effective_latency_ms(s) : -1);
#else
    ptr = vj_sprintf(ptr, 90);
    ptr = vj_sprintf(ptr, 240);
    ptr = vj_sprintf(ptr, 145);
    ptr = vj_sprintf(ptr, 2);
    ptr = vj_sprintf(ptr, 180);
    ptr = vj_sprintf(ptr, 90);
    ptr = vj_sprintf(ptr, 2);
    ptr = vj_sprintf(ptr, 75);
    ptr = vj_sprintf(ptr, 50);
    ptr = vj_sprintf(ptr, 1);
    ptr = vj_sprintf(ptr, VJ_AUDIO_BEAT_MONITOR_LATENCY_DEFAULT_MS);
    ptr = vj_sprintf(ptr, -1);
#endif
    return ptr;
}

static void veejay_pipe_write_status(veejay_t * info)
{
    video_playback_setup *settings = (video_playback_setup *) info->settings;
    int d_len = 0;
    int pm = info->uc->playback_mode;

    int cache_used = 0;
    int mstatus = 0;
    int curfps  = (int) (100.0f / settings->spvf);
    int sample_count = sample_size();
    int tag_count = vj_tag_size();
    int total_slots = sample_count + tag_count;
    int seq_cur = (info->seq->active ? info->seq->current : MAX_SEQUENCES);

    veejay_memset(info->status_what, 0, VJ_STATUS_BUF_SIZE);

    if(info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG && vj_tag_buffer_active(info->uc->sample_id)) {
        int duration = vj_tag_get_buffer_duration(info->uc->sample_id);
        if(duration < 1)
            duration = 1;
        atomic_store_long_long(&settings->min_frame_num, 0);
        atomic_store_long_long(&settings->max_frame_num, (long long)(duration - 1));
    }

    switch (info->uc->playback_mode)
    {
        case VJ_PLAYBACK_MODE_SAMPLE:
            cache_used = sample_cache_used(0);

            mstatus = vj_macro_get_status(sample_get_macro(info->uc->sample_id));

            if (info->settings->randplayer.mode == RANDMODE_SAMPLE)
                pm = VJ_PLAYBACK_MODE_PATTERN;

            if (sample_chain_sprint_status(
                    info->uc->sample_id,
                    tag_count,
                    sample_count,
                    cache_used,
                    info->seq->active,
                    seq_cur,
                    info->real_fps,
                    atomic_load_long_long(&settings->current_frame_num),
                    pm,
                    total_slots,
                    (settings->sample_record && settings->sample_record_id > 0 ? settings->sample_record_id : info->seq->rec_id),
                    curfps,
                    settings->cycle_count[0],
                    settings->cycle_count[1],
                    mstatus,
                    info->status_what,
                    settings->feedback,
                    info->global_chain->enabled,
                    info->uc->vims_mirror) != 0)
            {
                veejay_msg(VEEJAY_MSG_ERROR,
                           "Fatal error, tried to collect properties of invalid sample");
                veejay_change_state(info, LAVPLAY_STATE_STOP);
            }
            break;

        case VJ_PLAYBACK_MODE_PLAIN:
            {
                char *ptr = info->status_what;

                ptr = vj_sprintf(ptr, info->real_fps);                 // 0
                ptr = vj_sprintf(ptr, atomic_load_long_long(&settings->current_frame_num)); // 1
                ptr = vj_sprintf(ptr, info->uc->playback_mode);        // 2

                *ptr++ = '0';
                *ptr++ = ' ';
                *ptr++ = '0';
                *ptr++ = ' ';                                          // 4

                ptr = vj_sprintf(ptr, settings->min_frame_num);        // 5
                ptr = vj_sprintf(ptr, settings->max_frame_num);        // 6
                ptr = vj_sprintf(ptr, atomic_load_int(&settings->current_playback_speed)); // 7

                for (int i = 0; i < 4; i++) {
                    *ptr++ = '0';
                    *ptr++ = ' ';
                }                                                       // 8..11

                ptr = vj_sprintf(ptr, sample_count);                   // 12

                for (int i = 0; i < 3; i++) {
                    *ptr++ = '0';
                    *ptr++ = ' ';
                }                                                       // 13..15

                ptr = vj_sprintf(ptr, total_slots);                    // 16
                ptr = vj_sprintf(ptr, cache_used);                     // 17
                ptr = vj_sprintf(ptr, curfps);                         // 18
                ptr = vj_sprintf(ptr, settings->cycle_count[0]);       // 19
                ptr = vj_sprintf(ptr, settings->cycle_count[1]);       // 20

                for (int i = 0; i < 3; i++) {
                    *ptr++ = '0';
                    *ptr++ = ' ';
                }                                                       // 21..23

                ptr = vj_sprintf(ptr, info->sfd);                      // 24
                ptr = vj_sprintf(ptr, mstatus);                        // 25

                for (int i = 0; i < 9; i++) {
                    *ptr++ = '0';
                    *ptr++ = ' ';
                }                                                       // 26..34

                ptr = vj_sprintf(ptr, settings->feedback);             // 35
                ptr = vj_sprintf(ptr, tag_count);                      // 36
                ptr = vj_sprintf(ptr, info->global_chain->enabled);    // 37
                ptr = vj_sprintf(ptr, info->uc->vims_mirror);          // 38
                *ptr = '\0';
            }
            break;

        case VJ_PLAYBACK_MODE_TAG:
            mstatus = vj_macro_get_status(vj_tag_get_macro(info->uc->sample_id));

            if (vj_tag_sprint_status(
                    info->uc->sample_id,
                    tag_count,
                    sample_count,
                    cache_used,
                    info->seq->active,
                    seq_cur,
                    info->real_fps,
                    atomic_load_long_long(&settings->current_frame_num),
                    info->uc->playback_mode,
                    total_slots,
                    (settings->sample_record && settings->sample_record_id > 0 ? settings->sample_record_id : info->seq->rec_id),
                    (settings->tag_record ? settings->tag_record_id : 0),
                    curfps,
                    settings->cycle_count[0],
                    settings->cycle_count[1],
                    mstatus,
                    info->status_what,
                    settings->feedback,
                    info->global_chain->enabled,
                    info->uc->vims_mirror) != 0)
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Invalid status");
            }
            break;
    }

    size_t base_len = strnlen(info->status_what, VJ_STATUS_BUF_SIZE);
    if (base_len >= VJ_STATUS_BUF_SIZE)
        base_len = VJ_STATUS_BUF_SIZE - 1;

    char *ptr = info->status_what + base_len;
    const size_t status_tail_room =
        (size_t)(VJ_AUDIO_STATUS_TOKENS +
                 VJ_CHAIN_ENTRY_STATUS_TOKENS +
                 VJ_SEQUENCE_STATUS_TOKENS +
                 VJ_AUDIO_BEAT_CONFIG_STATUS_TOKENS +
                 VJ_AUDIO_MIXER_STATUS_TOKENS +
                 VJ_STREAM_TRICKPLAY_STATUS_TOKENS +
                 VJ_STATUS_SAMPLE_AUDIO_SYNC_TOKENS +
                 VJ_ALPHA_STATUS_TOKENS +
                 VJ_MULTITRACK_STATUS_TOKENS +
                 VJ_FX_TRANSPORT_STATUS_TOKENS +
                 VJ_GEOMETRY_STATUS_TOKENS +
                 VJ_AUDIO_OUTPUT_STATUS_TOKENS +
                 VJ_AUDIO_DYNAMICS_STATUS_TOKENS +
                 VJ_AUDIO_MUX_STATUS_TOKENS +
                 VJ_SLOW_MOTION_STATUS_TOKENS) *
        (size_t)VJ_INT_FIELD_MAX;
    const int base_tokens = veejay_pipe_status_token_count(info->status_what);
    static int status_packet_warned = 0;

    if (base_tokens != VJ_STATUS_BASE_TOKENS ||
        base_len > (VJ_STATUS_BUF_SIZE - 1 - status_tail_room))
    {
        if(!status_packet_warned) {
            veejay_msg(VEEJAY_MSG_WARNING,
                       "Status packet base mismatch: got %d fields, expected %d; padding fixed %d-token packet",
                       base_tokens, VJ_STATUS_BASE_TOKENS, VIMS_STATUS_TOKENS);
            status_packet_warned = 1;
        }

        ptr = veejay_pipe_write_zero_base_status(info->status_what);
    }

    ptr = veejay_pipe_append_audio_beat_status(info, ptr);
    ptr = veejay_pipe_append_audio_sync_status(info, ptr);
    ptr = veejay_pipe_append_chain_entry_status(info, ptr);
    ptr = veejay_pipe_append_sequence_status(info, ptr);
    ptr = veejay_pipe_append_audio_beat_config_status(info, ptr);
    ptr = veejay_pipe_append_audio_mixer_status(info, ptr);
    ptr = veejay_pipe_append_stream_trickplay_status(info, ptr);
    ptr = veejay_pipe_append_sample_audio_sync_status(info, ptr);
    ptr = veejay_pipe_append_alpha_status(info, ptr);
    ptr = veejay_pipe_append_multitrack_status(info, ptr);
    ptr = veejay_pipe_append_fx_transport_status(info, ptr);
    ptr = veejay_pipe_append_geometry_status(ptr);
    ptr = veejay_pipe_append_audio_output_status(info, ptr);
    ptr = veejay_pipe_append_audio_dynamics_status(ptr);
    ptr = vj_audio_mux_status(ptr);
    ptr = veejay_pipe_append_slow_motion_status(info, ptr);
    ptr = veejay_pipe_pad_status_tokens(info->status_what, ptr, VIMS_STATUS_TOKENS);

    *ptr = '\0';

    d_len = (int)(ptr - info->status_what);

    if (d_len > VJ_STATUS_WIRE_MAX_PAYLOAD) {
        d_len = VJ_STATUS_WIRE_MAX_PAYLOAD;
        info->status_what[d_len] = '\0';
    }

    if (d_len > (VJ_STATUS_BUF_SIZE - VJ_STATUS_WIRE_HEADER_LEN - 1)) {
        d_len = VJ_STATUS_BUF_SIZE - VJ_STATUS_WIRE_HEADER_LEN - 1;
        info->status_what[d_len] = '\0';
    }

    info->status_line_len = d_len + VJ_STATUS_WIRE_HEADER_LEN;

    snprintf(info->status_line,
             VJ_STATUS_BUF_SIZE,
             "V%04dS%s",
             d_len,
             info->status_what);

    if (info->uc->chain_changed == 1)
        info->uc->chain_changed = 0;
}


static inline char *veejay_concat_paths(const char *path, const char *suffix)
{
    size_t len1 = strlen(path);
    size_t len2 = strlen(suffix);

    int need_slash = (len1 > 0 && path[len1 - 1] != '/');

    size_t total = len1 + len2 + (need_slash ? 1 : 0) + 1;

    char *str = vj_calloc(total);
	if(!str) {
		return NULL;
	}

    char *p = str;

    memcpy(p, path, len1);
    p += len1;

    if (need_slash) {
        *p++ = '/';
    }

    memcpy(p, suffix, len2);
    p += len2;

    *p = '\0';

    return str;
}

static inline int	veejay_is_dir(char *path)
{
	struct stat s;
	if( stat( path, &s ) == -1 )
	{
		veejay_msg(0, "%s (%s)", strerror(errno),path);
		return 0;
	}
	if( !S_ISDIR( s.st_mode )) {
		veejay_msg(0, "%s is not a valid path");
		return 0;
	}
	return 1;
}	
static	int	veejay_valid_homedir(char *path)
{
	char *recovery_dir = veejay_concat_paths( path, "recovery" );
	char *theme_dir    = veejay_concat_paths( path, "theme" );
	int sum = veejay_is_dir( recovery_dir );
	sum += veejay_is_dir( theme_dir );
	sum += veejay_is_dir( path );
	free(theme_dir);
	free(recovery_dir);
	if( sum == 3 ) 
		return 1;
	return 0;
}
static	int	veejay_create_homedir(char *path)
{
	if( mkdir(path,0700 ) == -1 )
	{
		if( errno != EEXIST )
		{
			veejay_msg(0, "Unable to create %s - No veejay home setup (%s)", strerror(errno));
			return 0;	
		}
	}

	char *recovery_dir = veejay_concat_paths( path, "recovery" );
	if( mkdir(recovery_dir,0700) == -1 ) {
		if( errno != EEXIST )
		{
			veejay_msg(0, "%s (%s)", strerror(errno), path);
			free(recovery_dir);
			return 0;
		}
	}
	free(recovery_dir);

	char *theme_dir = veejay_concat_paths( path, "theme" );
	if( mkdir(theme_dir,0700) == -1 ) {
		if( errno != EEXIST )
		{
			veejay_msg(0, "%s (%s)", strerror(errno), path);
			free(theme_dir);
			return 0;
		}
	}
	free(theme_dir);
	
	char *font_dir = veejay_concat_paths( path, "fonts" );
	if( mkdir(font_dir,0700) == -1 ) {
		if( errno != EEXIST )
		{
			veejay_msg(0, "%s (%s)", strerror(errno), path);
			free(font_dir);
			return 0;
		}
	}
	free(font_dir);
	return 1;
}

#define PATH_TMP_SIZE 1024
#define PATH_SUFFIX_SIZE 64
void	veejay_check_homedir(void *arg)
{
	veejay_t *info = (veejay_t *) arg;
	char path[ PATH_TMP_SIZE - PATH_SUFFIX_SIZE ];
	char tmp[ PATH_TMP_SIZE ];
	char *home = getenv("HOME");
	if(!home)
	{
		veejay_msg(VEEJAY_MSG_ERROR, "HOME environment variable not set");
		return;
	}
	
	int n = snprintf(path,sizeof(path), "%s/.veejay", home );
	if( n < 0 || n >= (int) sizeof(path)) {
		veejay_msg(VEEJAY_MSG_ERROR, "HOME path too long: %s", home );
		return;
	}

	info->homedir = vj_strndup( path, sizeof(path) );

	if( veejay_valid_homedir(path) == 0)
	{
		if( veejay_create_homedir(path) == 0 )
		{	
			veejay_msg(VEEJAY_MSG_ERROR,
				"Can't create %s",path);
			return;
		}
	}

	n = snprintf(tmp,sizeof(tmp), "%s/plugins.cfg", path );
	if(n < 0 || n >= (int) sizeof(tmp)) {
		veejay_msg(VEEJAY_MSG_ERROR, "Path too long for plugins.cfg: %s", path );
		return;
	}

	struct statfs ts;
	if( statfs( tmp, &ts ) != 0 )
	{
		veejay_msg(VEEJAY_MSG_WARNING,"No plugin configuration file found in [%s] (see DOC/HowtoPlugins)",tmp);
	}
	
	n = snprintf(tmp,sizeof(tmp), "%s/viewport.cfg", path);
	if( n < 0 || n >= (int) sizeof(tmp)) {
		veejay_msg(VEEJAY_MSG_ERROR, "Path too long for viewport.cfg: %s",path);
		return;
	}

    if(statfs(tmp, &ts) == 0)
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "Port-scoped viewport configuration file found in [%s]", tmp);
}

void veejay_handle_signal(int sig, siginfo_t *si, void *unused)
{
    veejay_t *info = veejay_instance_;

    (void) si;
    (void) unused;

    switch (sig) {
        case SIGINT:
        case SIGQUIT:
        case SIGTERM:
        case SIGPWR:
            veejay_request_stop_fast(info);
            break;

        case SIGSEGV:
        case SIGBUS:
        case SIGABRT:
        case SIGFPE:
        case SIGILL:
            if(info && info->homedir)
                (void) veejay_write_recovery_files(info);
            _exit(128 + sig);
            break;

        case SIGPIPE:
        default:
            break;
    }
}


static void veejay_handle_callbacks(veejay_t *info) {
	video_playback_setup *settings = info->settings;

	vj_osc_get_packet(info->osc);

	vj_event_update_remote( (void*)info );

	vj_audio_mux_poll(info);

	if( settings->randplayer.next_id != 0 ) {
		int next_id = settings->randplayer.next_id;
		int next_mode = settings->randplayer.next_mode;
		settings->randplayer.next_id = 0;

		if(settings->randplayer.mode != RANDMODE_INACTIVE)
			veejay_change_playback_mode(info, next_mode, next_id);
	}

	vj_pattern_backend_tick(info);

	veejay_pipe_write_status(info);

	int i;
	for( i = 0; i < VJ_MAX_CONNECTIONS ; i ++ ) {
		if( !vj_server_link_can_write( info->vjs[VEEJAY_PORT_STA],  i ) ) 
			continue;	
		int res = vj_server_send( info->vjs[VEEJAY_PORT_STA], i, (uint8_t*)info->status_line, info->status_line_len);
		if( res < 0 ) {
			_vj_server_del_client( info->vjs[VEEJAY_PORT_CMD], i );
			_vj_server_del_client( info->vjs[VEEJAY_PORT_STA], i );
			_vj_server_del_client( info->vjs[VEEJAY_PORT_DAT], i );
		}
	}
}

void vj_lock(veejay_t *info)
{
	video_playback_setup *settings = info->settings;
	pthread_mutex_lock(&(settings->control_mutex));
}
void vj_unlock(veejay_t *info)
{
	video_playback_setup *settings = info->settings;
	pthread_mutex_unlock(&(settings->control_mutex));
}	 
#ifdef HAVE_SDL

static int veejay_sdl_window_event_is_visibility(const SDL_WindowEvent *wev)
{
    switch (wev->event) {
        case SDL_WINDOWEVENT_SHOWN:
        case SDL_WINDOWEVENT_HIDDEN:
        case SDL_WINDOWEVENT_MINIMIZED:
        case SDL_WINDOWEVENT_MAXIMIZED:
        case SDL_WINDOWEVENT_RESTORED:
            return 1;
        default:
            return 0;
    }
}

static void veejay_sdl_update_visibility(veejay_t *info, const SDL_Event *event)
{
    video_playback_setup *settings = (video_playback_setup*) info->settings;

    if (event->type != SDL_WINDOWEVENT)
        return;

    if (!veejay_sdl_window_event_is_visibility(&event->window))
        return;

    int visible = atomic_load_int(&settings->sdl_visible);

    switch (event->window.event) {
        case SDL_WINDOWEVENT_SHOWN:
        case SDL_WINDOWEVENT_RESTORED:
        case SDL_WINDOWEVENT_MAXIMIZED:
            visible = 1;
            break;

        case SDL_WINDOWEVENT_HIDDEN:
        case SDL_WINDOWEVENT_MINIMIZED:
            visible = 0;
            break;

        default:
            return;
    }

    if (atomic_load_int(&settings->sdl_visible) != visible) {
        atomic_store_int(&settings->sdl_visible, visible);
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[SDL] window visibility changed: %s",
                   visible ? "visible" : "hidden");
    }
}

static int veejay_sdl_event_wanted(veejay_t *info, const SDL_Event *event)
{
    if(!event)
        return 0;

    switch(event->type) {
        case SDL_QUIT:
            return 1;

        case SDL_KEYDOWN:
            if(!info->use_keyb)
                return 0;
            if(event->key.repeat)
                return 0;
            return 1;

        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
        case SDL_MOUSEWHEEL:
        case SDL_MOUSEMOTION:
            return info->use_mouse ? 1 : 0;

        case SDL_WINDOWEVENT:
            return 0;

        default:
            return 0;
    }
}

static void veejay_sdl_push_event(SDL_Event *event, int mod)
{
    if(event)
        vj_event_push(event, mod);
}
#endif

static void 	veejay_consume_events(veejay_t *info) {
#ifdef HAVE_SDL
	SDL_Event event;
	int ctrl_pressed = 0;
	int shift_pressed = 0;
	int right_shift_pressed = 0;
	int alt_pressed = 0;
	int mouse_x=0,mouse_y=0,but=0;
	int mod = 0;

	veejay_handle_callbacks(info);

	while( vj_event_pop(&event, &mod)) {
		ctrl_pressed = (mod & KMOD_CTRL) ? 1 : 0;
		shift_pressed = (mod & KMOD_LSHIFT) ? 1 : 0;
		right_shift_pressed = (mod & KMOD_RSHIFT) ? 1 : 0;
		alt_pressed = (mod & KMOD_ALT) ? 1 : 0;

		if( event.type == SDL_QUIT ) {
			veejay_change_state(info, LAVPLAY_STATE_STOP );
		}
		if( event.type == SDL_KEYDOWN || event.type == SDL_MOUSEBUTTONDOWN)
		{
			vj_event_single_fire( (void*) info, event, 0);
		}
		if( event.type == SDL_MOUSEMOTION )
		{
			mouse_x = event.motion.x;
			mouse_y = event.motion.y;
		}

		if( info->use_mouse && event.type == SDL_MOUSEBUTTONDOWN )
		{
			mouse_x = event.button.x;
			mouse_y = event.button.y;
			SDL_MouseButtonEvent *mev = &(event.button);

			if( mev->button == SDL_BUTTON_LEFT && shift_pressed)
			{
				but = 6;
				info->uc->mouse[3] = 1;
			} else if( mev->button == SDL_BUTTON_LEFT && ctrl_pressed )
			{
				but = 10;
				info->uc->mouse[3] = 4;
			}
			if (mev->button == SDL_BUTTON_MIDDLE && shift_pressed )
			{
				but = 7;
				info->uc->mouse[3] = 2;
			}
			if( mev->button == SDL_BUTTON_LEFT && right_shift_pressed )
			{
				but = 11;
				info->uc->mouse[3] = 11;
			}
		}

		if( info->use_mouse && event.type == SDL_MOUSEBUTTONUP )
		{
			SDL_MouseButtonEvent *mev = &(event.button);
			if( mev->button == SDL_BUTTON_LEFT )
			{
				if( info->uc->mouse[3] == 1 )
				{
					but = 6;
					info->uc->mouse[3] = 0;
				}
				else if (info->uc->mouse[3] == 4 )
				{	
					but = 10;
					info->uc->mouse[3] = 0;
				} else if (info->uc->mouse[3] == 0 )
				{
					but = 1;
				} else if ( info->uc->mouse[3] == 11 )
				{	
					but = 12;
					info->uc->mouse[3] = 0;
				}
			}
			else if (mev->button == SDL_BUTTON_RIGHT ) {
				but = 2;
			}
			else if (mev->button == SDL_BUTTON_MIDDLE ) {
				if( info->uc->mouse[3] == 2 )
				{	but = 0;
					info->uc->mouse[3] = 0;
				}
				else {if( info->uc->mouse[3] == 0 )
					but = 3;}
			}
			mouse_x = event.button.x;
			mouse_y = event.button.y;
			}
			if( info->use_mouse && event.type == SDL_MOUSEWHEEL ) {
			if ((event.wheel.y > 0 ) && !alt_pressed && !ctrl_pressed)
			{
				but = 4;
			}
			else if ((event.wheel.y < 0) && !alt_pressed && !ctrl_pressed)
			{
				but = 5;
			}
			else if ((event.wheel.y  > 0) && alt_pressed && !ctrl_pressed )
			{
				but = 13;
			}
			else if ((event.wheel.y < 0) && alt_pressed && !ctrl_pressed )
			{
				but = 14;
			}
			else if (event.wheel.y > 0)  
			{	
				but = 15;
			}	
			else if (event.wheel.y < 0)
			{
				but = 16;
			}
			SDL_GetMouseState(&mouse_x, &mouse_y);
		}
		
	}
	info->uc->mouse[0] = mouse_x;
	info->uc->mouse[1] = mouse_y;
	info->uc->mouse[2] = but;
#endif
}


void	veejay_event_handle(veejay_t *info)
{

#ifdef HAVE_SDL
	if( info->video_out == 0 || info->video_out == 2)
	{
		SDL_Event event;
		SDL_Event pending_motion;
		int have_pending_motion = 0;
		int pending_motion_mod = 0;

		while(SDL_PollEvent(&event) == 1) 
		{
			int mod = SDL_GetModState();

            if (event.type == SDL_WINDOWEVENT) {
                veejay_sdl_update_visibility(info, &event);

                if (event.window.event == SDL_WINDOWEVENT_HIDDEN ||
                    event.window.event == SDL_WINDOWEVENT_MINIMIZED) {
                    have_pending_motion = 0;
                }

                if (event.window.event == SDL_WINDOWEVENT_CLOSE) {
                    SDL_Event quit_event;

                    veejay_memset(&quit_event, 0, sizeof(SDL_Event));
                    quit_event.type = SDL_QUIT;

                    if (have_pending_motion) {
                        veejay_sdl_push_event(&pending_motion, pending_motion_mod);
                        have_pending_motion = 0;
                    }

                    veejay_sdl_push_event(&quit_event, mod);
                }

                continue;
            }

			if(!veejay_sdl_event_wanted(info, &event))
				continue;

			if(event.type == SDL_MOUSEMOTION) {
				pending_motion = event;
				pending_motion_mod = mod;
				have_pending_motion = 1;
				continue;
			}

			if(have_pending_motion) {
				veejay_sdl_push_event(&pending_motion, pending_motion_mod);
				have_pending_motion = 0;
			}

			veejay_sdl_push_event(&event, mod);
		}

		if(have_pending_motion)
			veejay_sdl_push_event(&pending_motion, pending_motion_mod);
	}
#endif
}


static void veejay_output_poll_events(veejay_t *info)
{
    static uint64_t next_output_control_poll_ns = 0;

    if(info->instance_role == VJ_INSTANCE_ROLE_OUTPUT) {
        const uint64_t now_ns = vj_perf_now_ns();
        if(now_ns >= next_output_control_poll_ns) {
            veejay_handle_callbacks(info);
            next_output_control_poll_ns = now_ns + 10000000ULL;
        }
    }

#ifdef HAVE_SDL
    if(info->sdl && !veejay_sdl_output_sync_owner(info)) {
        atomic_store_int(&info->sdl_output_enabled, 0);
        atomic_store_int(&info->sdl_output_initialized, 0);
    }
    if(info->sdl && atomic_load_int(&info->sdl_output_initialized))
        vj_sdl_process_pending(info->sdl);

    veejay_event_handle(info);
#endif
}

static void veejay_output_wait_until(veejay_t *info, double target_time_s)
{
    video_playback_setup *settings = info->settings;
    const double fine_wait_s = 0.001;

    while(atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {
        double now_s = vj_runtime_master_clock_now_s(info, NULL);
        double remaining_s = target_time_s - now_s;
        if(remaining_s <= 0.0)
            break;

        /* Use an ordinary absolute sleep for coarse waits. Reserve the
         * calibrated sleep/spin path for the final millisecond only; doing a
         * precision tail on every 10 ms event-poll slice burns CPU without
         * improving the eventual presentation deadline. */
        if(remaining_s > fine_wait_s) {
            double coarse_s = remaining_s - fine_wait_s;
            if(coarse_s > 0.010)
                coarse_s = 0.010;
            usleep_hybrid((long long)(coarse_s * 1.0e6), settings);
        }
        else
            usleep_accurate((long long)(remaining_s * 1.0e6), settings);
        veejay_output_poll_events(info);
    }
}



static void veejay_ndi_xml_escape(char *dst, size_t dst_size, const char *src)
{
    if(!dst || dst_size == 0)
        return;
    if(!src) {
        dst[0] = '\0';
        return;
    }

    size_t out = 0;
    for(const unsigned char *p = (const unsigned char*)src;
        *p && out + 1 < dst_size; p++) {
        const char *entity = NULL;
        switch(*p) {
            case '&': entity = "&amp;"; break;
            case '<': entity = "&lt;"; break;
            case '>': entity = "&gt;"; break;
            case '"': entity = "&quot;"; break;
            case '\'': entity = "&apos;"; break;
            default: break;
        }
        if(entity) {
            size_t length = strlen(entity);
            if(out + length >= dst_size)
                break;
            memcpy(dst + out, entity, length);
            out += length;
        } else if(*p >= 32) {
            dst[out++] = (char)*p;
        }
    }
    dst[out] = '\0';
}

static vj_ndi_sender *veejay_ndi_create_sender(veejay_t *info, const char *name)
{
    if(!name || !*name)
        return NULL;
    const int audio_rate = info->edit_list && info->edit_list->audio_rate > 0 ?
                           info->edit_list->audio_rate :
                           (info->dummy && info->dummy->arate > 0 ? info->dummy->arate : 48000);
    const int audio_channels = info->edit_list && info->edit_list->audio_chans > 0 ?
                               info->edit_list->audio_chans :
                               (info->dummy && info->dummy->achans > 0 ? info->dummy->achans : 2);
    const double fps = info->settings->output_fps > 0.0 ?
                       info->settings->output_fps :
                       (info->dummy && info->dummy->fps > 0.0 ? info->dummy->fps : 25.0);
    vj_ndi_sender *sender = vj_ndi_sender_create(name,
                                                  info->video_output_width,
                                                  info->video_output_height,
                                                  fps, audio_rate, audio_channels);
    if(sender) {
        char metadata[512];
        char escaped_id[256];
        veejay_ndi_xml_escape(escaped_id, sizeof(escaped_id), info->instance_id);
        snprintf(metadata, sizeof(metadata),
                 "<veejay instance_id=\"%s\" role=\"%s\" transport=\"%s\" />",
                 escaped_id,
                 veejay_instance_role_name(info->instance_role),
                 info->instance_role == VJ_INSTANCE_ROLE_OUTPUT ?
                     "mapped-output" : "program-output");
        vj_ndi_sender_send_metadata(sender, metadata);
    }
    return sender;
}

int veejay_ndi_start_sender(veejay_t *info)
{
    if(!info->ndi_send_enabled)
        return 1;
    pthread_mutex_lock(&veejay_ndi_sender_gate.mutex);
    veejay_ndi_sender_wait_for_readers_locked();
    if(!info->ndi_sender) {
        const char *name = info->ndi_send_name[0] ? info->ndi_send_name : info->instance_id;
        info->ndi_sender = veejay_ndi_create_sender(info, name);
    }
    const int result = info->ndi_sender != NULL;
    veejay_ndi_sender_finish_write_locked();
    pthread_mutex_unlock(&veejay_ndi_sender_gate.mutex);
    return result;
}

void veejay_ndi_stop_sender(veejay_t *info)
{
    pthread_mutex_lock(&veejay_ndi_sender_gate.mutex);
    veejay_ndi_sender_wait_for_readers_locked();
    vj_ndi_sender *sender = (vj_ndi_sender*)info->ndi_sender;
    info->ndi_sender = NULL;
    veejay_ndi_sender_finish_write_locked();
    pthread_mutex_unlock(&veejay_ndi_sender_gate.mutex);
    if(sender)
        vj_ndi_sender_destroy(sender);
}

int veejay_ndi_set_sender(veejay_t *info, int enabled, const char *name)
{
    if(!enabled) {
        pthread_mutex_lock(&veejay_ndi_sender_gate.mutex);
        veejay_ndi_sender_wait_for_readers_locked();
        vj_ndi_sender *old = (vj_ndi_sender*)info->ndi_sender;
        info->ndi_sender = NULL;
        info->ndi_send_enabled = 0;
        if(name && *name && strcmp(name, "-") != 0)
            snprintf(info->ndi_send_name, sizeof(info->ndi_send_name), "%s", name);
        veejay_ndi_sender_finish_write_locked();
        pthread_mutex_unlock(&veejay_ndi_sender_gate.mutex);
        if(old)
            vj_ndi_sender_destroy(old);
        return 1;
    }

    const char *requested_value = name && *name && strcmp(name, "-") != 0 ?
                                  name : (info->ndi_send_name[0] ?
                                          info->ndi_send_name : info->instance_id);
    if(strlen(requested_value) > VJ_NDI_SOURCE_NAME_MAX)
        return 0;
    char requested[VJ_NDI_SOURCE_NAME_MAX + 3];
    snprintf(requested, sizeof(requested), "%s", requested_value);

    vj_ndi_sender *current = veejay_ndi_sender_acquire(info);
    const int unchanged = current && info->ndi_send_enabled &&
                          strcmp(info->ndi_send_name, requested) == 0;
    veejay_ndi_sender_release(current);
    if(unchanged)
        return 1;

    vj_ndi_sender *replacement = veejay_ndi_create_sender(info, requested);
    if(!replacement)
        return 0;

    pthread_mutex_lock(&veejay_ndi_sender_gate.mutex);
    veejay_ndi_sender_wait_for_readers_locked();
    vj_ndi_sender *old = (vj_ndi_sender*)info->ndi_sender;
    info->ndi_sender = replacement;
    info->ndi_send_enabled = 1;
    snprintf(info->ndi_send_name, sizeof(info->ndi_send_name), "%s", requested);
    veejay_ndi_sender_finish_write_locked();
    pthread_mutex_unlock(&veejay_ndi_sender_gate.mutex);
    if(old)
        vj_ndi_sender_destroy(old);
    return 1;
}

int veejay_ndi_set_receiver(veejay_t *info, const char *source_name)
{
    if(info->instance_role == VJ_INSTANCE_ROLE_OUTPUT)
        return 0;
    const int disable = !source_name || !*source_name ||
                        strcmp(source_name, "-") == 0;
    const int old_id = info->ndi_stream_id;

    if(!disable && old_id > 0 && vj_tag_exists(old_id) &&
       strcmp(info->ndi_receive_name, source_name) == 0) {
        if(!info->uc ||
           info->uc->playback_mode != VJ_PLAYBACK_MODE_TAG ||
           info->uc->sample_id != old_id)
            return veejay_start_playing_stream(info, old_id) != 0;
        return 1;
    }

    if(disable) {
        if(old_id > 0 && vj_tag_exists(old_id)) {
            if(info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG &&
               info->uc->sample_id == old_id)
                veejay_stop_sampling(info);
            vj_tag_set_ndi_tally(old_id, 0, 0);
            vj_tag_set_active(old_id, 0);
        }
        info->ndi_stream_id = 0;
        info->ndi_receive_enabled = 0;
        info->ndi_receive_name[0] = '\0';
        return 1;
    }

    if(strlen(source_name) > VJ_NDI_SOURCE_NAME_MAX)
        return 0;

    char old_name[sizeof(info->ndi_receive_name)];
    snprintf(old_name, sizeof(old_name), "%s", info->ndi_receive_name);
    const int old_mode = info->uc ? info->uc->playback_mode : VJ_PLAYBACK_MODE_PLAIN;
    const int old_sample = info->uc ? info->uc->sample_id : 0;
    editlist *old_edit_list = info->current_edit_list;

    int new_id = veejay_create_ndi_stream(info, source_name);
    if(new_id <= 0) {
        info->ndi_stream_id = old_id;
        info->ndi_receive_enabled = old_id > 0;
        snprintf(info->ndi_receive_name, sizeof(info->ndi_receive_name), "%s", old_name);
        if(old_id > 0 && vj_tag_exists(old_id))
            veejay_start_playing_stream(info, old_id);
        else if(info->uc) {
            info->uc->playback_mode = old_mode;
            info->uc->sample_id = old_sample;
            info->current_edit_list = old_edit_list;
        }
        return 0;
    }

    info->ndi_receive_enabled = 1;
    snprintf(info->ndi_receive_name, sizeof(info->ndi_receive_name), "%s", source_name);
    if(old_id > 0 && old_id != new_id && vj_tag_exists(old_id)) {
        vj_tag_set_ndi_tally(old_id, 0, 0);
        vj_tag_set_active(old_id, 0);
    }
    return 1;
}


static void veejay_ndi_status_value(char *dst, size_t dst_size, const char *src)
{
    if(!dst || dst_size == 0)
        return;
    if(!src) {
        dst[0] = '\0';
        return;
    }
    size_t out = 0;
    for(const unsigned char *p = (const unsigned char*)src;
        *p && out + 1 < dst_size; p++) {
        unsigned char c = *p;
        if(c == '\n' || c == '\r' || c == '\t' || c < 32)
            c = ' ';
        dst[out++] = (char)c;
    }
    while(out > 0 && dst[out - 1] == ' ')
        out--;
    dst[out] = '\0';
}

char *veejay_ndi_status(veejay_t *info)
{
    vj_ndi_stats rx;
    vj_ndi_stats tx;
    memset(&rx, 0, sizeof(rx));
    memset(&tx, 0, sizeof(tx));

    int rx_stream_id = info ? info->ndi_stream_id : 0;
    if(info && info->uc &&
       info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG &&
       info->uc->sample_id > 0 &&
       vj_tag_get_type(info->uc->sample_id) == VJ_TAG_TYPE_NDI)
        rx_stream_id = info->uc->sample_id;

    if(rx_stream_id > 0)
        vj_tag_get_ndi_stats(rx_stream_id, &rx);
    int tx_active = 0;
    char tx_name_raw[256] = {0};
    if(info) {
        vj_ndi_sender *sender = veejay_ndi_sender_acquire(info);
        if(sender) {
            tx_active = 1;
            vj_ndi_sender_get_stats(sender, &tx);
        }
        snprintf(tx_name_raw, sizeof(tx_name_raw), "%s",
                 info->ndi_send_name[0] ? info->ndi_send_name : info->instance_id);
        veejay_ndi_sender_release(sender);
    }
    char metadata[256];
    char runtime[128];
    char source_raw[256] = {0};
    char source[256];
    char tx_name[256];
    char tx_source[256];
    char tx_url[512];
    if(rx_stream_id > 0 && rx.published_name[0])
        snprintf(source_raw, sizeof(source_raw), "%s", rx.published_name);
    else if(rx_stream_id > 0)
        vj_tag_get_source_name(rx_stream_id, source_raw, sizeof(source_raw));
    else if(info)
        snprintf(source_raw, sizeof(source_raw), "%s", info->ndi_receive_name);
    veejay_ndi_status_value(metadata, sizeof(metadata), rx.last_metadata);
    veejay_ndi_status_value(runtime, sizeof(runtime), vj_ndi_runtime_version());
    veejay_ndi_status_value(source, sizeof(source), source_raw);
    veejay_ndi_status_value(tx_name, sizeof(tx_name), tx_name_raw);
    veejay_ndi_status_value(tx_source, sizeof(tx_source),
                            tx.published_name[0] ? tx.published_name : tx_name_raw);
    veejay_ndi_status_value(tx_url, sizeof(tx_url), tx.published_url);
    const size_t status_size = 4096;
    char *status = (char*)malloc(status_size);
    if(!status)
        return NULL;
    snprintf(status, status_size,
             "VJNDI 1\n"
             "runtime=%s\n"
             "rx.enabled=%d\nrx.source=%s\nrx.connected=%d\n"
             "rx.video=%llu\nrx.audio=%llu\nrx.drop_video=%llu\n"
             "rx.drop_audio=%llu\nrx.audio_underruns=%llu\n"
             "rx.unsupported_video=%llu\nrx.format=%dx%d@%d/%d\n"
             "rx.audio_format=%d/%d\nrx.tally_program=%d\n"
             "rx.tally_preview=%d\nrx.video_timecode=%lld\n"
             "rx.video_timestamp=%lld\nrx.audio_timecode=%lld\n"
             "rx.audio_timestamp=%lld\nrx.clock_follow=%d\n"
             "rx.clock_available=%d\nrx.clock_age_ms=%d\n"
             "rx.clock_drift_ms=%.3f\nrx.metadata=%s\n"
             "tx.enabled=%d\ntx.name=%s\ntx.source=%s\ntx.url=%s\ntx.connections=%d\n"
             "tx.self=%d\ntx.instance_id=%s\ntx.role=%s\n"
             "tx.video=%llu\ntx.audio=%llu\ntx.tally_program=%d\n"
             "tx.tally_preview=%d\n",
             runtime, rx_stream_id > 0,
             source, rx.connected,
             (unsigned long long)rx.video_frames,
             (unsigned long long)rx.audio_frames,
             (unsigned long long)rx.dropped_video_frames,
             (unsigned long long)rx.dropped_audio_frames,
             (unsigned long long)rx.audio_underruns,
             (unsigned long long)rx.unsupported_video_frames,
             rx.width, rx.height, rx.source_fps_n, rx.source_fps_d,
             rx.audio_rate, rx.audio_channels,
             rx.program_tally, rx.preview_tally,
             (long long)rx.last_video_timecode,
             (long long)rx.last_video_timestamp,
             (long long)rx.last_audio_timecode,
             (long long)rx.last_audio_timestamp,
             info ? info->ndi_follow_clock : 0,
             rx.clock_available, rx.clock_age_ms, rx.clock_drift_ms,
             metadata,
             tx_active,
             tx_name, tx_source, tx_url, tx.connected,
             tx_active ? 1 : 0,
             info ? info->instance_id : "",
             info ? veejay_instance_role_name(info->instance_role) : "standalone",
             (unsigned long long)tx.video_frames,
             (unsigned long long)tx.audio_frames,
             tx.program_tally, tx.preview_tally);
    return status;
}

int veejay_setup_video_out(veejay_t *info)
{
    switch(info->video_out) {
        case VIDEO_OUT_SDL:
            veejay_msg(VEEJAY_MSG_INFO, "Using output driver SDL");
            break;

        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
        case 6:
        case 7:
        case 8:
            break;

        default:
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Invalid playback mode. Use -O [012345678]");
            return -1;
    }

#ifdef HAVE_SDL
    if(!info->sdl) {
        info->sdl = vj_sdl_allocate(info->effect_frame1,
                                    info->use_keyb,
                                    info->use_mouse,
                                    info->show_cursor,
                                    info->borderless);
        if(!info->sdl)
            return -1;
    }
    atomic_store_int(&info->sdl_output_enabled,
                     info->video_out == VIDEO_OUT_SDL ? 1 : 0);
    atomic_store_int(&info->sdl_output_initialized, 0);
    atomic_store_int(&info->sdl_output_width,
                     info->bes_width > 0 ? info->bes_width : info->video_output_width);
    atomic_store_int(&info->sdl_output_height,
                     info->bes_height > 0 ? info->bes_height : info->video_output_height);
    atomic_store_int(&info->sdl_output_x, info->uc ? info->uc->geox : -1);
    atomic_store_int(&info->sdl_output_y, info->uc ? info->uc->geoy : -1);
    atomic_store_int(&info->sdl_output_fullscreen,
                     info->settings ? info->settings->full_screen : 0);
    if(info->settings)
        atomic_store_long_long(&info->settings->display_frame.seq, -1);
#endif

    if(!veejay_ndi_start_sender(info)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to start requested NDI sender");
        info->ndi_send_enabled = 0;
        veejay_msg(VEEJAY_MSG_WARNING,
                   "Continuing without NDI output; the primary output driver remains active");
    }
    return 0;
}

int veejay_sdl_output_set(veejay_t *info, int enabled, int width, int height, int x, int y)
{
#ifdef HAVE_SDL
    if(!info->sdl || width < 0 || height < 0 ||
       ((width == 0) != (height == 0)))
        return 0;

    if(width > 0 && height > 0) {
        atomic_store_int(&info->sdl_output_width, width);
        atomic_store_int(&info->sdl_output_height, height);
        atomic_store_int(&info->sdl_output_x, x);
        atomic_store_int(&info->sdl_output_y, y);
    }

    atomic_store_int(&info->sdl_output_enabled, enabled ? 1 : 0);

    if(enabled && atomic_load_int(&info->sdl_output_initialized)) {
        if(width > 0 && height > 0 &&
           !vj_sdl_set_window_size(info->sdl, width, height, x, y))
            return 0;
    }
    return 1;
#else
    (void)info;
    (void)enabled;
    (void)width;
    (void)height;
    (void)x;
    (void)y;
    return 0;
#endif
}

static double vj_get_relative_time(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);

    double t = (double)ts.tv_sec + (double)ts.tv_nsec / 1.0e9;
    return t;
}

int veejay_mjpeg_software_frame_sync_interruptible(veejay_t *info, long wait_us, pthread_cond_t *sync_cv)
{
    video_playback_setup *settings = (video_playback_setup *) info->settings;
    if (wait_us <= 0) return 0;

    double start_time = vj_get_relative_time();

    struct timespec abstime;
    clock_gettime(CLOCK_MONOTONIC, &abstime);

    long total_ns = abstime.tv_nsec + wait_us * 1000L;
    abstime.tv_sec += total_ns / 1000000000L;
    abstime.tv_nsec = total_ns % 1000000000L;

    pthread_mutex_lock(&settings->mutex);

    struct timespec now;
    const long max_sleep_us = 2000; // 2 ms maximum sleep interval

    while (atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {
        clock_gettime(CLOCK_MONOTONIC, &now);

        long rem_us = (abstime.tv_sec - now.tv_sec) * 1000000L +
                      (abstime.tv_nsec - now.tv_nsec) / 1000L;

        if (rem_us <= 0) break; // done waiting

        long sleep_us = rem_us > max_sleep_us ? max_sleep_us : rem_us;

        struct timespec short_abstime;
        clock_gettime(CLOCK_MONOTONIC, &short_abstime);
        long total_ns2 = short_abstime.tv_nsec + sleep_us * 1000L;
        short_abstime.tv_sec += total_ns2 / 1000000000L;
        short_abstime.tv_nsec = total_ns2 % 1000000000L;

        pthread_cond_timedwait(sync_cv, &settings->mutex, &short_abstime);
    }

    pthread_mutex_unlock(&settings->mutex);

    double end_time = vj_get_relative_time();
    veejay_msg(VEEJAY_MSG_DEBUG, "[DISPLAY] Display thread slept %.6f s (requested %.6f s)",end_time - start_time, wait_us / 1.0e6);

    return 0;
}

char	*veejay_title(veejay_t *info)
{
	char tmp[128];
	snprintf(tmp,sizeof(tmp), "Veejay %s on port %d in %dx%d@%2.2f", VERSION,
	      info->uc->port, info->video_output_width,info->video_output_height,info->settings->output_fps );
	return strdup(tmp);
}


static const char *veejay_instance_role_name(int role)
{
    switch(role) {
        case VJ_INSTANCE_ROLE_PROGRAM: return "program";
        case VJ_INSTANCE_ROLE_OUTPUT: return "output";
        default: return "standalone";
    }
}

typedef struct {
    VJFrame *transport_frame;
    uint8_t *transport_buffer;
    uint8_t *canonical_buffer;
    void *to_output;
    VJFrame *projection_source_frame;
    VJFrame *projection_frame;
    VJFrame *present_frame;
    uint8_t *projection_source_buffer;
    uint8_t *projection_buffer;
    uint8_t *present_buffer;
    void *to_projection;
    void *from_projection;
    int capacity[4];
    int native_format;
    int output_format;
    int projection_format;
    int source_mode;
    int remote_stream_id;
    uint64_t remote_sequence;
    int projection_preview_valid;
    pthread_mutex_t projection_preview_mutex;
    int projection_preview_mutex_initialized;
    int projection_preview_users;
    volatile long long projection_preview_deadline_ms;
} veejay_output_source_state;

static pthread_mutex_t veejay_output_preview_gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t veejay_output_preview_cond = PTHREAD_COND_INITIALIZER;

static veejay_output_source_state *veejay_output_preview_state_acquire(veejay_t *info)
{
    pthread_mutex_lock(&veejay_output_preview_gate);
    veejay_output_source_state *state =
        (veejay_output_source_state*)info->output_input_buffer;
    if(state && state->projection_source_frame &&
       state->projection_preview_mutex_initialized)
        state->projection_preview_users++;
    else
        state = NULL;
    pthread_mutex_unlock(&veejay_output_preview_gate);
    return state;
}

static void veejay_output_preview_state_release(veejay_output_source_state *state)
{
    if(!state)
        return;

    pthread_mutex_lock(&veejay_output_preview_gate);
    if(state->projection_preview_users > 0)
        state->projection_preview_users--;
    if(state->projection_preview_users == 0)
        pthread_cond_broadcast(&veejay_output_preview_cond);
    pthread_mutex_unlock(&veejay_output_preview_gate);
}

static void veejay_output_source_free(veejay_t *info)
{
    if(info->input_shm) {
        vj_shm_free_slave(info->input_shm);
        info->input_shm = NULL;
    }

    pthread_mutex_lock(&veejay_output_preview_gate);
    veejay_output_source_state *state =
        (veejay_output_source_state*)info->output_input_buffer;
    info->output_input_buffer = NULL;
    while(state && state->projection_preview_users > 0)
        pthread_cond_wait(&veejay_output_preview_cond, &veejay_output_preview_gate);
    pthread_mutex_unlock(&veejay_output_preview_gate);
    if(state) {
        if(state->remote_stream_id > 0 && vj_tag_exists(state->remote_stream_id)) {
            vj_tag_del(state->remote_stream_id, 0);
            if(info->nstreams > 0)
                info->nstreams--;
            state->remote_stream_id = 0;
        }
        if(state->to_output)
            yuv_free_swscaler(state->to_output);
        if(state->to_projection)
            yuv_free_swscaler(state->to_projection);
        if(state->from_projection)
            yuv_free_swscaler(state->from_projection);
        free(state->projection_source_frame);
        free(state->projection_frame);
        free(state->present_frame);
        free(state->projection_source_buffer);
        free(state->projection_buffer);
        free(state->present_buffer);
        if(state->transport_frame &&
           state->transport_frame != info->output_input_frame)
            free(state->transport_frame);
        if(state->canonical_buffer &&
           state->canonical_buffer != state->transport_buffer)
            free(state->canonical_buffer);
        free(state->transport_buffer);
        if(state->projection_preview_mutex_initialized)
            pthread_mutex_destroy(&state->projection_preview_mutex);
        free(state);
    }

    info->output_input_buffer = NULL;
    free(info->output_input_frame);
    info->output_input_frame = NULL;
    info->output_input_sequence = 0;
}

static int veejay_output_alloc_frame_storage(VJFrame *frame, uint8_t **storage)
{
    if(!frame || !storage)
        return 0;
    const size_t bytes = (size_t)frame->len + (size_t)frame->uv_len * 2u;
    uint8_t *buffer = (uint8_t*)vj_malloc(bytes);
    if(!buffer)
        return 0;
    frame->data[0] = buffer;
    frame->data[1] = buffer + frame->len;
    frame->data[2] = frame->data[1] + frame->uv_len;
    frame->data[3] = NULL;
    *storage = buffer;
    return 1;
}

static int veejay_output_projection_init(veejay_t *info,
                                         veejay_output_source_state *state)
{
    if(!state)
        return 0;

    if(!state->projection_preview_mutex_initialized) {
        if(pthread_mutex_init(&state->projection_preview_mutex, NULL) != 0)
            return 0;
        state->projection_preview_mutex_initialized = 1;
    }

    state->projection_format = (info->pixel_format == FMT_422F) ?
                               PIX_FMT_YUVJ444P : PIX_FMT_YUV444P;
    state->projection_source_frame = yuv_yuv_template(NULL, NULL, NULL,
                                                       info->video_output_width,
                                                       info->video_output_height,
                                                       state->projection_format);
    state->projection_frame = yuv_yuv_template(NULL, NULL, NULL,
                                                info->video_output_width,
                                                info->video_output_height,
                                                state->projection_format);
    state->present_frame = yuv_yuv_template(NULL, NULL, NULL,
                                             info->video_output_width,
                                             info->video_output_height,
                                             state->output_format);
    if(!state->projection_source_frame || !state->projection_frame || !state->present_frame)
        return 0;
    if(!veejay_output_alloc_frame_storage(state->projection_source_frame,
                                          &state->projection_source_buffer))
        return 0;
    if(!veejay_output_alloc_frame_storage(state->projection_frame,
                                          &state->projection_buffer))
        return 0;
    if(!veejay_output_alloc_frame_storage(state->present_frame,
                                          &state->present_buffer))
        return 0;

    state->projection_source_frame->fps = info->settings->output_fps;
    state->projection_frame->fps = info->settings->output_fps;
    state->present_frame->fps = info->settings->output_fps;
    atomic_store_long_long(&state->projection_preview_deadline_ms,
                           monotonic_now_ms() +
                           VJ_OUTPUT_PREVIEW_DEMAND_TTL_MS);

    if(state->output_format != state->projection_format) {
        sws_template templ;
        veejay_memset(&templ, 0, sizeof(templ));
        templ.flags = yuv_which_scaler();
        state->to_projection = yuv_init_swscaler(state->present_frame,
                                                  state->projection_source_frame,
                                                  &templ,
                                                  yuv_sws_get_cpu_flags());
        state->from_projection = yuv_init_swscaler(state->projection_frame,
                                                    state->present_frame,
                                                    &templ,
                                                    yuv_sws_get_cpu_flags());
        if(!state->to_projection || !state->from_projection)
            return 0;
    }
    return 1;
}

static void veejay_output_copy_444(VJFrame *dst, const VJFrame *src)
{
    if(!dst || !src || !dst->data[0] || !src->data[0])
        return;

    const int y_rows = dst->height < src->height ? dst->height : src->height;
    const int y_width = dst->width < src->width ? dst->width : src->width;
    const int uv_rows = dst->uv_height < src->uv_height
                      ? dst->uv_height : src->uv_height;
    const int uv_width = dst->uv_width < src->uv_width
                       ? dst->uv_width : src->uv_width;

    for(int y = 0; y < y_rows; y++)
        veejay_memcpy(dst->data[0] + (size_t)y * (size_t)dst->stride[0],
                      src->data[0] + (size_t)y * (size_t)src->stride[0],
                      (size_t)y_width);

    for(int plane = 1; plane < 3; plane++) {
        if(!dst->data[plane])
            continue;
        for(int y = 0; y < uv_rows; y++) {
            uint8_t *out = dst->data[plane] +
                           (size_t)y * (size_t)dst->stride[plane];
            if(src->data[plane])
                veejay_memcpy(out,
                              src->data[plane] +
                                  (size_t)y * (size_t)src->stride[plane],
                              (size_t)uv_width);
            else
                veejay_memset(out, 128, (size_t)uv_width);
        }
    }
}

static int veejay_output_capture_pre_projection(veejay_t *info, VJFrame *mapped)
{
    if(!mapped || info->instance_role != VJ_INSTANCE_ROLE_OUTPUT)
        return 0;

    veejay_output_source_state *state = veejay_output_preview_state_acquire(info);
    if(!state)
        return 0;

    /* Projection consumes this source every frame. Without projection, retain
     * the most recent valid snapshot and refresh it only while a preview
     * client is active. */
    if(!info->settings->composite &&
       monotonic_now_ms() >
           atomic_load_long_long(&state->projection_preview_deadline_ms)) {
        veejay_output_preview_state_release(state);
        return 0;
    }

    pthread_mutex_lock(&state->projection_preview_mutex);
    state->projection_preview_valid = 0;
    if(state->to_projection)
        yuv_convert_and_scale(state->to_projection, mapped, state->projection_source_frame);
    else
        veejay_output_copy_444(state->projection_source_frame, mapped);

    state->projection_source_frame->frame_num = mapped->frame_num;
    state->projection_source_frame->fps = mapped->fps;
    state->projection_preview_valid = 1;
    pthread_mutex_unlock(&state->projection_preview_mutex);
    veejay_output_preview_state_release(state);
    return 1;
}

void veejay_output_request_pre_projection_preview(veejay_t *info)
{
    veejay_output_source_state *state =
        veejay_output_preview_state_acquire(info);
    if(!state)
        return;

    atomic_store_long_long(&state->projection_preview_deadline_ms,
                           monotonic_now_ms() +
                           VJ_OUTPUT_PREVIEW_DEMAND_TTL_MS);
    veejay_output_preview_state_release(state);
}

void *veejay_output_lock_pre_projection_preview_frame(veejay_t *info, VJFrame *frame)
{
    if(!frame || info->instance_role != VJ_INSTANCE_ROLE_OUTPUT)
        return NULL;

    veejay_output_source_state *state = veejay_output_preview_state_acquire(info);
    if(!state)
        return NULL;

    pthread_mutex_lock(&state->projection_preview_mutex);
    if(!state->projection_preview_valid) {
        pthread_mutex_unlock(&state->projection_preview_mutex);
        veejay_output_preview_state_release(state);
        return NULL;
    }

    veejay_memcpy(frame, state->projection_source_frame, sizeof(VJFrame));
    return state;
}

void veejay_output_unlock_pre_projection_preview_frame(void *token)
{
    veejay_output_source_state *state = (veejay_output_source_state*)token;
    if(state && state->projection_preview_mutex_initialized) {
        pthread_mutex_unlock(&state->projection_preview_mutex);
        veejay_output_preview_state_release(state);
    }
}

static VJFrame *veejay_output_apply_projection(veejay_t *info, VJFrame *mapped)
{
    if(!mapped || !info->settings->composite || !info->composite ||
       info->instance_role != VJ_INSTANCE_ROLE_OUTPUT)
        return mapped;

    veejay_output_source_state *state =
        (veejay_output_source_state*)info->output_input_buffer;
    if(!state || !state->projection_source_frame ||
       !state->projection_frame || !state->present_frame)
        return mapped;

    if(!state->projection_preview_valid &&
       !veejay_output_capture_pre_projection(info, mapped))
        return mapped;

    void *viewport = composite_get_vp(info->composite);
    if(!viewport)
        return mapped;

    viewport_produce_full_img(viewport,
                              state->projection_source_frame->data,
                              state->projection_frame->data);
    state->projection_frame->frame_num = mapped->frame_num;
    state->projection_frame->fps = mapped->fps;

    if(state->from_projection)
        yuv_convert_and_scale(state->from_projection,
                              state->projection_frame, state->present_frame);
    else
        veejay_output_copy_444(state->present_frame, state->projection_frame);
    state->present_frame->frame_num = mapped->frame_num;
    state->present_frame->fps = mapped->fps;
    return state->present_frame;
}

static VJFrame *veejay_output_apply_pattern_projection(veejay_t *info, VJFrame *pattern)
{
    if(!pattern || !info->settings->composite || !info->composite ||
       info->instance_role == VJ_INSTANCE_ROLE_OUTPUT)
        return pattern;

    veejay_output_source_state *state =
        (veejay_output_source_state*)info->output_input_buffer;
    if(!state || !state->projection_source_frame ||
       !state->projection_frame || !state->present_frame)
        return pattern;

    if(state->to_projection)
        yuv_convert_and_scale(state->to_projection, pattern, state->projection_source_frame);
    else
        veejay_output_copy_444(state->projection_source_frame, pattern);
    state->projection_source_frame->frame_num = pattern->frame_num;
    state->projection_source_frame->fps = pattern->fps;

    void *viewport = composite_get_vp(info->composite);
    if(!viewport)
        return pattern;

    viewport_produce_full_img(viewport,
                              state->projection_source_frame->data,
                              state->projection_frame->data);
    state->projection_frame->frame_num = pattern->frame_num;
    state->projection_frame->fps = pattern->fps;

    if(state->from_projection)
        yuv_convert_and_scale(state->from_projection,
                              state->projection_frame, state->present_frame);
    else
        veejay_output_copy_444(state->present_frame, state->projection_frame);
    state->present_frame->frame_num = pattern->frame_num;
    state->present_frame->fps = pattern->fps;
    return state->present_frame;
}

static int veejay_output_source_host_is_local(const char *host)
{
    if(!host || !*host)
        return 1;

    return strcmp(host, "localhost") == 0 ||
           strcmp(host, "127.0.0.1") == 0 ||
           strcmp(host, "::1") == 0;
}


#define VJ_OUTPUT_SOURCE_NONE (-1)
#define VJ_OUTPUT_SOURCE_SHM 0
#define VJ_OUTPUT_SOURCE_NETWORK 1

static int veejay_output_pattern_projection_init(veejay_t *info)
{
    if(info->instance_role == VJ_INSTANCE_ROLE_OUTPUT ||
       !info->composite || info->output_input_buffer)
        return 1;

    veejay_output_source_state *state =
        (veejay_output_source_state*)vj_calloc(sizeof(veejay_output_source_state));
    if(!state)
        return 0;

    info->output_input_buffer = (uint8_t*)state;
    state->source_mode = VJ_OUTPUT_SOURCE_NONE;
    state->output_format = vj_to_pixfmt(info->pixel_format);
    state->native_format = state->output_format;
    state->remote_sequence = UINT64_MAX;

    if(!veejay_output_projection_init(info, state)) {
        veejay_output_source_free(info);
        return 0;
    }
    return 1;
}

static int veejay_output_source_attach_remote(veejay_t *info,
                                               const char *host,
                                               int port)
{
    veejay_output_source_state *state =
        (veejay_output_source_state*)vj_calloc(sizeof(veejay_output_source_state));
    if(!state)
        return 0;

    info->output_input_buffer = (uint8_t*)state;
    state->source_mode = VJ_OUTPUT_SOURCE_NETWORK;
    state->output_format = vj_to_pixfmt(info->pixel_format);
    state->native_format = state->output_format;
    state->remote_sequence = UINT64_MAX;

    info->output_input_frame = yuv_yuv_template(NULL, NULL, NULL,
                                                 info->video_output_width,
                                                 info->video_output_height,
                                                 state->output_format);
    if(!info->output_input_frame) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[OUTPUT] Unable to allocate remote Program staging frame");
        veejay_output_source_free(info);
        return 0;
    }
    if(!veejay_output_alloc_frame_storage(info->output_input_frame,
                                          &state->canonical_buffer)) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[OUTPUT] Unable to allocate remote Program staging frame");
        veejay_output_source_free(info);
        return 0;
    }

    info->output_input_frame->fps = info->settings->output_fps;
    info->output_input_frame->data[3] = NULL;
    memset(info->output_input_frame->data[0], 0,
           (size_t)info->output_input_frame->len);
    memset(info->output_input_frame->data[1], 128,
           (size_t)info->output_input_frame->uv_len);
    memset(info->output_input_frame->data[2], 128,
           (size_t)info->output_input_frame->uv_len);
    info->output_input_sequence = UINT64_MAX;

    if(!veejay_output_projection_init(info, state)) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[OUTPUT] Unable to initialize projection staging for remote Program");
        veejay_output_source_free(info);
        return 0;
    }

    state->remote_stream_id = veejay_create_tag(info, VJ_TAG_TYPE_NET,
                                                 (char*)host,
                                                 info->nstreams,
                                                 port, 0);
    if(state->remote_stream_id <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[OUTPUT] Unable to create TCP video source %s:%d",
                   host, port);
        veejay_output_source_free(info);
        return 0;
    }

    vj_tag *tag = vj_tag_get(state->remote_stream_id);
    if(!tag) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[OUTPUT] Unable to start TCP Program receiver for %s:%d",
                   host, port);
        veejay_output_source_free(info);
        return 0;
    }
    if(!net_thread_start_screen(tag, info->output_input_frame, -1)) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[OUTPUT] Unable to start TCP Program receiver for %s:%d",
                   host, port);
        veejay_output_source_free(info);
        return 0;
    }

    if(info->output_graph)
        vj_output_graph_destroy((vj_output_graph*)info->output_graph);
    info->output_graph = vj_output_graph_create(info->video_output_width,
                                                 info->video_output_height,
                                                 info->output_input_frame);
    if(!info->output_graph) {
        veejay_output_source_free(info);
        return 0;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[OUTPUT] Attached remote Program %s:%d over VIMS TCP frames; graph format is %s",
               host, port, yuv_get_pixfmt_description(state->output_format));
    return 1;
}

static int veejay_output_source_attach(veejay_t *info)
{
    int key = info->output_source_shm_id;

    if(info->output_source_port <= 0 && info->output_source_pid <= 0 && key <= 0) {
        veejay_output_source_state *state =
            (veejay_output_source_state*)vj_calloc(sizeof(veejay_output_source_state));
        if(!state)
            return 0;

        info->output_input_buffer = (uint8_t*)state;
        state->source_mode = VJ_OUTPUT_SOURCE_NONE;
        state->output_format = vj_to_pixfmt(info->pixel_format);
        state->native_format = state->output_format;
        state->remote_sequence = UINT64_MAX;

        info->output_input_frame = yuv_yuv_template(NULL, NULL, NULL,
                                                     info->video_output_width,
                                                     info->video_output_height,
                                                     state->output_format);
        if(!info->output_input_frame) {
            veejay_output_source_free(info);
            return 0;
        }
        if(!veejay_output_alloc_frame_storage(info->output_input_frame,
                                              &state->canonical_buffer)) {
            veejay_output_source_free(info);
            return 0;
        }

        info->output_input_frame->fps = info->settings->output_fps;
        info->output_input_frame->data[3] = NULL;
        memset(info->output_input_frame->data[0], 0,
               (size_t)info->output_input_frame->len);
        memset(info->output_input_frame->data[1], 128,
               (size_t)info->output_input_frame->uv_len);
        memset(info->output_input_frame->data[2], 128,
               (size_t)info->output_input_frame->uv_len);
        info->output_input_sequence = UINT64_MAX;

        if(!veejay_output_projection_init(info, state)) {
            veejay_output_source_free(info);
            return 0;
        }

        if(info->output_graph)
            vj_output_graph_destroy((vj_output_graph*)info->output_graph);
        info->output_graph = vj_output_graph_create(info->video_output_width,
                                                     info->video_output_height,
                                                     info->output_input_frame);
        if(!info->output_graph) {
            veejay_output_source_free(info);
            return 0;
        }

        veejay_msg(VEEJAY_MSG_INFO,
                   "[OUTPUT] Started without a primary video feed; presenting blank canvas");
        return 1;
    }

    if(info->output_source_port > 0) {
        char loopback_host[] = "127.0.0.1";
        char *host = info->output_source_host[0] ?
                     info->output_source_host : loopback_host;

        if(!veejay_output_source_host_is_local(host))
            return veejay_output_source_attach_remote(info, host, info->output_source_port);

        if(key <= 0)
            key = vj_share_pull_master(NULL, host, info->output_source_port);
    }

    if(info->output_source_pid > 0)
        info->input_shm = vj_shm_new_slave_by_pid(info->homedir, info->output_source_pid);
    else if(key > 0)
        info->input_shm = vj_shm_new_slave(key);

    if(!info->input_shm) {
        veejay_msg(VEEJAY_MSG_ERROR, "[OUTPUT] Unable to attach program shared-memory source");
        return 0;
    }

    vj_shm_frame_info source;
    if(!vj_shm_get_frame_info(info->input_shm, &source)) {
        veejay_msg(VEEJAY_MSG_ERROR, "[OUTPUT] Unable to read source frame metadata");
        veejay_output_source_free(info);
        return 0;
    }
    if(source.protocol_version != VJ_SHM_PROTOCOL_VERSION) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[OUTPUT] Incompatible SHM protocol %d (required %d)",
                   source.protocol_version, VJ_SHM_PROTOCOL_VERSION);
        veejay_output_source_free(info);
        return 0;
    }

    if(source.width <= 0 || source.height <= 0 ||
       source.width > 32768 || source.height > 32768 ||
       source.plane_size[0] <= 0 || source.plane_size[1] <= 0 ||
       source.plane_size[2] <= 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[OUTPUT] Invalid SHM frame metadata");
        veejay_output_source_free(info);
        return 0;
    }

    const size_t y_len = (size_t)source.width * (size_t)source.height;
    if(y_len > INT_MAX || (size_t)source.plane_size[0] != y_len ||
       source.plane_size[2] != source.plane_size[1])
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[OUTPUT] Invalid SHM plane layout");
        veejay_output_source_free(info);
        return 0;
    }

    int format;
    if((size_t)source.plane_size[1] == y_len)
        format = PIX_FMT_YUV444P;
    else if((size_t)source.plane_size[1] * 2u == y_len)
        format = PIX_FMT_YUV422P;
    else if((size_t)source.plane_size[1] * 4u == y_len)
        format = PIX_FMT_YUV420P;
    else {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[OUTPUT] Unsupported SHM frame layout %dx%d planes=%d/%d/%d",
                   source.width, source.height,
                   source.plane_size[0], source.plane_size[1], source.plane_size[2]);
        veejay_output_source_free(info);
        return 0;
    }

    veejay_output_source_state *state =
        (veejay_output_source_state*)vj_calloc(sizeof(veejay_output_source_state));
    if(!state) {
        veejay_output_source_free(info);
        return 0;
    }
    info->output_input_buffer = (uint8_t*)state;
    state->source_mode = VJ_OUTPUT_SOURCE_SHM;
    state->remote_sequence = UINT64_MAX;
    state->native_format = format;
    state->output_format = vj_to_pixfmt(info->pixel_format);

    state->transport_frame = yuv_yuv_template(NULL, NULL, NULL,
                                              source.width, source.height, format);
    info->output_input_frame = yuv_yuv_template(NULL, NULL, NULL,
                                                source.width, source.height,
                                                state->output_format);
    if(!state->transport_frame || !info->output_input_frame ||
       state->transport_frame->len != source.plane_size[0] ||
       state->transport_frame->uv_len != source.plane_size[1])
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[OUTPUT] Unable to construct SHM source format %dx%d planes=%d/%d/%d",
                   source.width, source.height,
                   source.plane_size[0], source.plane_size[1], source.plane_size[2]);
        veejay_output_source_free(info);
        return 0;
    }

    const size_t transport_bytes = (size_t)source.plane_size[0] +
                                   (size_t)source.plane_size[1] * 2u;
    const size_t output_bytes = (size_t)info->output_input_frame->len +
                                (size_t)info->output_input_frame->uv_len * 2u;
    state->transport_buffer = (uint8_t*)vj_malloc(transport_bytes);
    if(!state->transport_buffer) {
        veejay_output_source_free(info);
        return 0;
    }

    state->transport_frame->data[0] = state->transport_buffer;
    state->transport_frame->data[1] =
        state->transport_frame->data[0] + source.plane_size[0];
    state->transport_frame->data[2] =
        state->transport_frame->data[1] + source.plane_size[1];

    if(format == state->output_format) {
        state->canonical_buffer = state->transport_buffer;
        info->output_input_frame->data[0] = state->transport_frame->data[0];
        info->output_input_frame->data[1] = state->transport_frame->data[1];
        info->output_input_frame->data[2] = state->transport_frame->data[2];
    }
    else {
        state->canonical_buffer = (uint8_t*)vj_malloc(output_bytes);
        if(!state->canonical_buffer) {
            veejay_output_source_free(info);
            return 0;
        }
        info->output_input_frame->data[0] = state->canonical_buffer;
        info->output_input_frame->data[1] =
            info->output_input_frame->data[0] + info->output_input_frame->len;
        info->output_input_frame->data[2] =
            info->output_input_frame->data[1] + info->output_input_frame->uv_len;

        sws_template templ;
        veejay_memset(&templ, 0, sizeof(templ));
        templ.flags = yuv_which_scaler();
        state->to_output = yuv_init_swscaler(state->transport_frame,
                                             info->output_input_frame,
                                             &templ,
                                             yuv_sws_get_cpu_flags());
        if(!state->to_output) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "[OUTPUT] Unable to initialize %s to %s conversion",
                       yuv_get_pixfmt_description(format),
                       yuv_get_pixfmt_description(state->output_format));
            veejay_output_source_free(info);
            return 0;
        }
    }

    if(!veejay_output_projection_init(info, state)) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[OUTPUT] Unable to initialize projection staging frames");
        veejay_output_source_free(info);
        return 0;
    }

    state->transport_frame->data[3] = NULL;
    state->transport_frame->fps = info->settings->output_fps;
    state->capacity[0] = source.plane_size[0];
    state->capacity[1] = source.plane_size[1];
    state->capacity[2] = source.plane_size[2];
    state->capacity[3] = 0;

    info->output_input_frame->data[3] = NULL;
    info->output_input_frame->fps = info->settings->output_fps;
    memset(info->output_input_frame->data[0], 0,
           (size_t)info->output_input_frame->len);
    memset(info->output_input_frame->data[1], 128,
           (size_t)info->output_input_frame->uv_len);
    memset(info->output_input_frame->data[2], 128,
           (size_t)info->output_input_frame->uv_len);
    info->output_input_sequence = UINT64_MAX;

    if(info->output_graph)
        vj_output_graph_destroy((vj_output_graph*)info->output_graph);
    info->output_graph = vj_output_graph_create(info->video_output_width,
                                                 info->video_output_height,
                                                 info->output_input_frame);
    if(!info->output_graph) {
        veejay_output_source_free(info);
        return 0;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[OUTPUT] Attached video source %dx%d %s; output graph format is %s, SHM sequence=%llu",
               source.width, source.height,
               yuv_get_pixfmt_description(format),
               yuv_get_pixfmt_description(state->output_format),
               (unsigned long long)source.sequence);
    return 1;
}

static void veejay_output_graph_snapshot(veejay_t *info,
                                         int *pattern,
                                         vj_output_slice_config slices[VJ_OUTPUT_GRAPH_MAX_SLICES],
                                         int valid[VJ_OUTPUT_GRAPH_MAX_SLICES])
{
    if(pattern)
        *pattern = VJ_OUTPUT_PATTERN_PROGRAM;
    for(int i = 0; i < VJ_OUTPUT_GRAPH_MAX_SLICES; i++)
        valid[i] = 0;
    if(!info->output_graph)
        return;
    if(pattern)
        *pattern = vj_output_graph_get_pattern((vj_output_graph*)info->output_graph);
    for(int i = 0; i < VJ_OUTPUT_GRAPH_MAX_SLICES; i++)
        valid[i] = vj_output_graph_get_slice((vj_output_graph*)info->output_graph,
                                             i, &slices[i]);
}

static void veejay_output_graph_restore(veejay_t *info,
                                        int pattern,
                                        const vj_output_slice_config slices[VJ_OUTPUT_GRAPH_MAX_SLICES],
                                        const int valid[VJ_OUTPUT_GRAPH_MAX_SLICES])
{
    if(!info->output_graph)
        return;
    vj_output_graph_set_pattern((vj_output_graph*)info->output_graph, pattern);
    for(int i = 0; i < VJ_OUTPUT_GRAPH_MAX_SLICES; i++) {
        if(valid[i])
            vj_output_graph_set_slice((vj_output_graph*)info->output_graph,
                                      i, &slices[i]);
    }
}

static int veejay_output_switch_source_internal(veejay_t *info,
                                                const char *host,
                                                int port,
                                                int32_t known_shm_key)
{
    if(info->instance_role != VJ_INSTANCE_ROLE_OUTPUT ||
       !host || !host[0] || port <= 0 || port > 65535 || known_shm_key < 0)
        return 0;

    if(known_shm_key > 0 &&
       veejay_output_source_host_is_local(host) &&
       info->output_source_shm_id == known_shm_key &&
       info->input_shm) {
        snprintf(info->output_source_host, sizeof(info->output_source_host), "%s", host);
        info->output_source_port = port;
        return 1;
    }

    if(known_shm_key == 0 &&
       info->output_source_port == port &&
       strcasecmp(info->output_source_host, host) == 0 &&
       info->output_input_buffer)
        return 1;

    int pattern = VJ_OUTPUT_PATTERN_PROGRAM;
    vj_output_slice_config slices[VJ_OUTPUT_GRAPH_MAX_SLICES];
    int valid[VJ_OUTPUT_GRAPH_MAX_SLICES];
    veejay_output_graph_snapshot(info, &pattern, slices, valid);

    char old_host[sizeof(info->output_source_host)];
    snprintf(old_host, sizeof(old_host), "%s", info->output_source_host);
    const int old_port = info->output_source_port;
    const int old_pid = info->output_source_pid;
    const int old_shm = info->output_source_shm_id;

    veejay_output_source_free(info);
    snprintf(info->output_source_host, sizeof(info->output_source_host), "%s", host);
    info->output_source_port = port;
    info->output_source_pid = 0;
    info->output_source_shm_id = known_shm_key;

    if(!veejay_output_source_attach(info)) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[OUTPUT] Unable to switch video source to %s:%d; restoring previous source",
                   host, port);
        snprintf(info->output_source_host, sizeof(info->output_source_host), "%s", old_host);
        info->output_source_port = old_port;
        info->output_source_pid = old_pid;
        info->output_source_shm_id = old_shm;
        if(!veejay_output_source_attach(info)) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "[OUTPUT] Previous video source could not be restored");
            return 0;
        }
        veejay_output_graph_restore(info, pattern, slices, valid);
        return 0;
    }

    veejay_output_graph_restore(info, pattern, slices, valid);
    veejay_msg(VEEJAY_MSG_INFO,
               "[OUTPUT] Switched live video source to %s:%d%s",
               host, port, known_shm_key > 0 ? " using supplied SHM key" : "");
    return 1;
}

int veejay_output_switch_source(veejay_t *info, const char *host, int port)
{
    return veejay_output_switch_source_internal(info, host, port, 0);
}

int veejay_output_switch_source_shm(veejay_t *info, int port, int32_t key)
{
    if(key <= 0)
        return 0;
    return veejay_output_switch_source_internal(info, "127.0.0.1", port, key);
}

int veejay_output_disconnect_source(veejay_t *info)
{
    if(info->instance_role != VJ_INSTANCE_ROLE_OUTPUT)
        return 0;

    veejay_output_source_state *state =
        (veejay_output_source_state*)info->output_input_buffer;
    if(!state)
        return 0;

    if(info->input_shm) {
        vj_shm_free_slave(info->input_shm);
        info->input_shm = NULL;
    }
    if(state->remote_stream_id > 0 && vj_tag_exists(state->remote_stream_id)) {
        vj_tag_del(state->remote_stream_id, 0);
        if(info->nstreams > 0)
            info->nstreams--;
    }
    state->remote_stream_id = 0;
    state->remote_sequence = 0;
    state->source_mode = VJ_OUTPUT_SOURCE_NONE;
    state->projection_preview_valid = 0;
    info->output_source_host[0] = '\0';
    info->output_source_port = 0;
    info->output_source_pid = 0;
    info->output_source_shm_id = 0;
    info->output_input_sequence = UINT64_MAX;

    if(info->output_input_frame) {
        if(info->output_input_frame->data[0])
            veejay_memset(info->output_input_frame->data[0], 0, info->output_input_frame->len);
        if(info->output_input_frame->data[1])
            veejay_memset(info->output_input_frame->data[1], 128, info->output_input_frame->uv_len);
        if(info->output_input_frame->data[2])
            veejay_memset(info->output_input_frame->data[2], 128, info->output_input_frame->uv_len);
    }

    veejay_msg(VEEJAY_MSG_INFO, "[OUTPUT] Disconnected live video source");
    return 1;
}

static uint64_t veejay_output_frame_interval_ns(const video_playback_setup *settings)
{
    double fps = settings ? settings->output_fps : 25.0;
    if(fps < 1.0)
        fps = 25.0;
    return (uint64_t)(1000000000.0 / fps + 0.5);
}

static int veejay_output_present_idle_graph(veejay_t *info,
                                            uint64_t now_ns,
                                            uint64_t *next_present_ns,
                                            int force)
{
    if(!info->output_graph || !info->output_input_frame || !next_present_ns)
        return 0;
    if(!force && now_ns < *next_present_ns)
        return 0;

    const long long timeline_frame = info->output_input_sequence == UINT64_MAX ?
                                     0LL : (long long)info->output_input_sequence;
    info->output_input_frame->frame_num = timeline_frame;
    veejay_output_push_frame(info, info->output_input_frame, timeline_frame);
    *next_present_ns = now_ns + veejay_output_frame_interval_ns(info->settings);
    return 1;
}

#ifdef HAVE_SDL
static int veejay_sdl_output_initialize_owner(veejay_t *info)
{
    if(!info->sdl)
        return 0;
    if(atomic_load_int(&info->sdl_output_initialized))
        return 1;

    video_playback_setup *settings = info->settings;
    editlist *el = info->edit_list;
    char *title = veejay_title(info);
    const int x = atomic_load_int(&info->sdl_output_x);
    const int y = atomic_load_int(&info->sdl_output_y);
    const int requested_width = atomic_load_int(&info->sdl_output_width);
    const int requested_height = atomic_load_int(&info->sdl_output_height);
    const int width = requested_width > 0 ? requested_width : info->video_output_width;
    const int height = requested_height > 0 ? requested_height : info->video_output_height;

    vj_sdl_set_perf(info->sdl, info->perf);
    const int initialized = vj_sdl_init(info->sdl,
                                        x,
                                        y,
                                        info->video_output_width,
                                        info->video_output_height,
                                        width,
                                        height,
                                        title,
                                        1,
                                        atomic_load_int(&info->sdl_output_fullscreen) ? 1 : 0,
                                        info->pixel_format,
                                        el->video_fps,
                                        &settings->vsync_interval_s);
    free(title);
    if(!initialized) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[DISPLAY] Error initializing SDL in renderer thread");
        return 0;
    }
    atomic_store_int(&info->sdl_output_initialized, 1);
    atomic_store_int(&settings->sdl_visible,1);
    veejay_msg(VEEJAY_MSG_INFO, "[DISPLAY] SDL output opened");
    return 1;
}

static int veejay_sdl_output_sync_owner(veejay_t *info)
{
    if(!info->sdl)
        return 1;

    const int enabled = atomic_load_int(&info->sdl_output_enabled);
    const int initialized = atomic_load_int(&info->sdl_output_initialized);
    if(enabled && !initialized)
        return veejay_sdl_output_initialize_owner(info);
    if(!enabled && initialized) {
        atomic_store_int(&info->settings->sdl_visible, 0);
        vj_sdl_shutdown(info->sdl);
        atomic_store_int(&info->sdl_output_initialized, 0);
        
        veejay_msg(VEEJAY_MSG_INFO, "[DISPLAY] SDL output closed");
    }
    return 1;
}
#endif

static int veejay_output_initialize_owner(veejay_t *info)
{
#ifdef HAVE_SDL
    if(atomic_load_int(&info->sdl_output_enabled) &&
       !veejay_sdl_output_initialize_owner(info))
        return 0;
#else
    (void)info;
#endif
    return 1;
}

typedef enum {
    VJ_PACKET_CURRENT = 0,
    VJ_PACKET_STALE_FPS,
    VJ_PACKET_STALE_CLOCK,
    VJ_PACKET_STALE_TRANSPORT,
    VJ_PACKET_STALE_MAPPING
} veejay_packet_state_t;

static veejay_packet_state_t
veejay_video_packet_state(video_playback_setup *settings,
                          const vj_video_packet_t *packet)
{
    if(packet->fps_generation != atomic_load_int(&settings->fps_generation))
        return VJ_PACKET_STALE_FPS;
    if(packet->present_epoch !=
       atomic_load_int(&settings->video_present_epoch))
        return VJ_PACKET_STALE_CLOCK;

    if(packet->flags & VJ_VIDEO_PACKET_CLOCKED_SOURCE) {
        const int mapping_epoch =
            atomic_load_int(&settings->video_mapping_epoch);
        if((mapping_epoch & 1) ||
           packet->video_mapping_epoch != mapping_epoch)
            return VJ_PACKET_STALE_MAPPING;
    }
    else {
        const int current_transport =
            atomic_load_int(&settings->transport_epoch);
        if (packet->transport_epoch != current_transport) {
            /* Grace period: accept packets whose epoch is exactly
             * one generation behind. This covers the in-flight
             * packet that was stamped between the video producer
             * reading the epoch and the audio producer bumping it. */
            const int prev_transport =
                ((current_transport - 1) & VJ_SEQUENCE_STATUS_TRANSPORT_EPOCH_BITS);
            if (packet->transport_epoch != prev_transport || prev_transport == 0)
                return VJ_PACKET_STALE_TRANSPORT;
            /* Accept this one transitional packet. The next one
             * must carry the new epoch. */
        }
    }

    return VJ_PACKET_CURRENT;
}

#ifdef HAVE_SDL
enum {
    VJ_PRESENT_REFRESH_MEDIAN_SAMPLES = 5
};

typedef struct {
    int initialized;
    int vsync_requested;
    int vsync_blocking;
    int phase_valid;
    int sample_count;
    int blocking_evidence;
    int refresh_candidate_count;
    int refresh_candidate_next;
    unsigned int sdl_generation;
    int present_epoch;
    int fps_generation;
    double reported_refresh_s;
    double refresh_s;
    double phase_s;
    double last_phase_observation_s;
    double refresh_candidates[VJ_PRESENT_REFRESH_MEDIAN_SAMPLES];
    double prepare_estimate_s;
    double present_estimate_s;
    double submit_guard_s;
    double last_pts_s;
} veejay_present_clock_t;

static double veejay_present_guard_base(double refresh_s)
{
    return vj_clampd(refresh_s * 0.20, 0.0005, 0.0040);
}

static double
veejay_present_refresh_median(const veejay_present_clock_t *clock)
{
    double sorted[VJ_PRESENT_REFRESH_MEDIAN_SAMPLES];
    const int count = clock->refresh_candidate_count;

    for(int i = 0; i < count; i++) {
        int j = i;
        sorted[i] = clock->refresh_candidates[i];
        while(j > 0 && sorted[j - 1] > sorted[j]) {
            const double swap = sorted[j - 1];
            sorted[j - 1] = sorted[j];
            sorted[j] = swap;
            j--;
        }
    }

    return count > 0 ? sorted[count / 2] : clock->reported_refresh_s;
}

static void
veejay_present_clock_note_refresh_candidate(veejay_present_clock_t *clock,
                                            double candidate_s)
{
    const double nominal_s = clock->reported_refresh_s;
    const double lower_s = nominal_s * (1.0 - 0.0025);
    const double upper_s = nominal_s * (1.0 + 0.0025);

    clock->refresh_candidates[clock->refresh_candidate_next] = candidate_s;
    clock->refresh_candidate_next =
        (clock->refresh_candidate_next + 1) %
        VJ_PRESENT_REFRESH_MEDIAN_SAMPLES;
    if(clock->refresh_candidate_count < VJ_PRESENT_REFRESH_MEDIAN_SAMPLES)
        clock->refresh_candidate_count++;

    if(clock->refresh_candidate_count == VJ_PRESENT_REFRESH_MEDIAN_SAMPLES) {
        const double median_s = veejay_present_refresh_median(clock);
        const double max_step_s = nominal_s * 0.00005;
        const double requested_step_s =
            (median_s - clock->refresh_s) * 0.05;
        const double step_s =
            vj_clampd(requested_step_s, -max_step_s, max_step_s);
        const double refresh_s =
            vj_clampd(clock->refresh_s + step_s, lower_s, upper_s);

        if(fabs(refresh_s - clock->refresh_s) > 0.000000000001)
            clock->refresh_s = refresh_s;
    }
}

static void veejay_present_clock_reset(veejay_present_clock_t *clock,
                                       int vsync_requested,
                                       double refresh_s,
                                       unsigned int sdl_generation,
                                       const vj_video_packet_t *packet)
{
    veejay_memset(clock, 0, sizeof(*clock));
    clock->initialized = 1;
    clock->vsync_requested = vsync_requested ? 1 : 0;
    clock->vsync_blocking = clock->vsync_requested;
    clock->reported_refresh_s =
        vj_clampd(refresh_s, 1.0 / 1000.0, 1.0 / 20.0);
    clock->refresh_s = clock->reported_refresh_s;
    clock->sdl_generation = sdl_generation;
    clock->present_epoch = packet->present_epoch;
    clock->fps_generation = packet->fps_generation;
    clock->prepare_estimate_s = 0.0020;
    clock->present_estimate_s = 0.00025;
    clock->submit_guard_s = veejay_present_guard_base(clock->refresh_s);
    clock->last_pts_s = packet->pts_s;
}

static int veejay_present_clock_sync(veejay_t *info,
                                     const vj_video_packet_t *packet,
                                     veejay_present_clock_t *clock)
{
    int vsync_requested = 0;
    double refresh_s = 1.0 / 60.0;
    unsigned int sdl_generation = 0;
    const double spvf = packet->duration_s > 0.0 ?
                        packet->duration_s :
                        vj_runtime_effective_spvf(info->settings);
    int discontinuity = 0;

    if(!veejay_output_sdl_active(info) ||
       !vj_sdl_get_present_mode(info->sdl, &vsync_requested,
                                &refresh_s, &sdl_generation))
    {
        atomic_store_double(&info->settings->video_present_ready_lead_s, 0.0);
        return 0;
    }

    if(clock->initialized) {
        const double pts_step = packet->pts_s - clock->last_pts_s;
        const double max_step = fmax(spvf * 4.0, 0.250);
        discontinuity = pts_step <= -(spvf * 0.25) || pts_step > max_step;
    }

    if(!clock->initialized ||
       clock->vsync_requested != (vsync_requested ? 1 : 0) ||
       clock->sdl_generation != sdl_generation ||
       fabs(clock->reported_refresh_s - refresh_s) > 0.000001 ||
       clock->present_epoch != packet->present_epoch ||
       clock->fps_generation != packet->fps_generation ||
       discontinuity)
    {
        veejay_present_clock_reset(clock, vsync_requested, refresh_s,
                                   sdl_generation, packet);
    }
    else
        clock->last_pts_s = packet->pts_s;

    return 1;
}

static double
veejay_present_clock_ready_lead(const veejay_present_clock_t *clock,
                                double spvf)
{
    double commit_lead = clock->present_estimate_s;

    if(clock->vsync_requested)
        commit_lead = clock->submit_guard_s;

    return vj_clampd(clock->prepare_estimate_s + commit_lead + 0.0005,
                     0.0015, spvf * 0.45);
}

static void
veejay_present_clock_note_prepare(veejay_present_clock_t *clock,
                                  double sample_s)
{
    if(sample_s <= 0.0)
        return;
    if(sample_s > clock->prepare_estimate_s)
        clock->prepare_estimate_s =
            clock->prepare_estimate_s * 0.65 + sample_s * 0.35;
    else
        clock->prepare_estimate_s =
            clock->prepare_estimate_s * 0.95 + sample_s * 0.05;
}

static double
veejay_present_clock_submit_time(veejay_present_clock_t *clock,
                                 double pts_s,
                                 double now_s,
                                 double *target_s,
                                 int *target_is_vblank)
{
    *target_s = pts_s;
    *target_is_vblank = 0;

    if(clock->vsync_requested) {
        if(clock->phase_valid) {
            double cycles = ceil((pts_s - clock->phase_s - 0.000001) /
                                  clock->refresh_s);
            double target = clock->phase_s + cycles * clock->refresh_s;

            if(target < pts_s - 0.00005)
                target += clock->refresh_s;
            if(target < now_s + 0.00010) {
                cycles = ceil((now_s + 0.00010 - clock->phase_s) /
                              clock->refresh_s);
                target = clock->phase_s + cycles * clock->refresh_s;
            }
            *target_s = target;
            *target_is_vblank = 1;
        }
        return *target_s - clock->submit_guard_s;
    }

    return pts_s - clock->present_estimate_s;
}

static double
veejay_present_completion_master_s(veejay_t *info,
                                   const vj_sdl_present_timing_t *timing)
{
    const uint64_t now_ns = vj_perf_now_ns();
    const double master_now_s = vj_runtime_master_clock_now_s(info, NULL);

    if(timing->completed_ns > 0 && timing->completed_ns <= now_ns)
        return master_now_s -
               (double)(now_ns - timing->completed_ns) / 1000000000.0;
    return master_now_s;
}

static void
veejay_present_clock_note_present(veejay_present_clock_t *clock,
                                  const vj_sdl_present_timing_t *timing,
                                  double submit_s,
                                  double completion_s,
                                  double target_s,
                                  int target_is_vblank)
{
    const double block_s =
        (double)timing->present_block_ns / 1000000000.0;
    const double blocking_threshold =
        fmax(0.00035, clock->refresh_s * 0.08);
    const int blocking_observation =
        block_s >= blocking_threshold &&
        block_s <= clock->refresh_s * 1.25;

    clock->sample_count++;
    if(blocking_observation)
        clock->blocking_evidence++;

    if(clock->sample_count == 1) {
        clock->present_estimate_s = fmax(block_s, 0.00005);
    }
    else {
        clock->present_estimate_s =
            clock->present_estimate_s * 0.90 + block_s * 0.10;
    }

    if(clock->vsync_requested && clock->vsync_blocking &&
       clock->sample_count >= 12 &&
       clock->blocking_evidence * 4 < clock->sample_count)
    {
        clock->vsync_blocking = 0;
    }

    if(clock->vsync_requested && blocking_observation) {
        if(!clock->phase_valid) {
            clock->phase_s = completion_s;
            clock->phase_valid = 1;
        }
        else {
            const double observation_refresh_s = clock->refresh_s;
            const double cycles = nearbyint((completion_s - clock->phase_s) /
                                             observation_refresh_s);
            const double predicted_s =
                clock->phase_s + cycles * observation_refresh_s;
            const double phase_error_s =
                vj_clampd(completion_s - predicted_s,
                          -observation_refresh_s * 0.50,
                          observation_refresh_s * 0.50);
            const double phase_step_limit_s =
                clock->reported_refresh_s * 0.05;
            const double phase_step_s =
                vj_clampd(phase_error_s * 0.15,
                          -phase_step_limit_s,
                          phase_step_limit_s);

            if(clock->last_phase_observation_s > 0.0) {
                const double observation_delta_s =
                    completion_s - clock->last_phase_observation_s;
                const long long refresh_cycles =
                    llround(observation_delta_s / observation_refresh_s);
                int valid_candidate =
                    refresh_cycles >= 24 && refresh_cycles <= 120 &&
                    fabs(phase_error_s) <=
                        clock->reported_refresh_s * 0.35;

                if(valid_candidate) {
                    const double candidate_s =
                        observation_delta_s / (double)refresh_cycles;
                    const double lower_s =
                        clock->reported_refresh_s * (1.0 - 0.0025);
                    const double upper_s =
                        clock->reported_refresh_s * (1.0 + 0.0025);

                    valid_candidate =
                        candidate_s >= lower_s && candidate_s <= upper_s;
                    if(valid_candidate)
                        veejay_present_clock_note_refresh_candidate(
                            clock, candidate_s);
                }

            }

            clock->phase_s = predicted_s + phase_step_s;
        }

        clock->last_phase_observation_s = completion_s;
    }

    if(clock->vsync_requested) {
        if(target_is_vblank &&
           blocking_observation &&
           completion_s > target_s + clock->refresh_s * 0.45)
        {
            clock->submit_guard_s =
                fmin(clock->submit_guard_s + clock->refresh_s * 0.12,
                     clock->refresh_s * 0.75);
        }
        else {
            const double base_guard =
                veejay_present_guard_base(clock->refresh_s);
            clock->submit_guard_s =
                clock->submit_guard_s * 0.997 + base_guard * 0.003;
        }

        if(target_is_vblank && submit_s > target_s) {
            clock->submit_guard_s =
                fmin(clock->submit_guard_s + clock->refresh_s * 0.06,
                     clock->refresh_s * 0.75);
        }
    }

}
#endif

void *veejay_display_renderer_thread(void *arg)
{
    veejay_t *info = (veejay_t *)arg;
    video_playback_setup *settings = info->settings;
    veejay_sample_thread_diag_t sample_diag;

    memset(&sample_diag, 0, sizeof(sample_diag));

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &mask, NULL);

    pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, NULL);
    pthread_setcanceltype(PTHREAD_CANCEL_DEFERRED, NULL);

    const int output_ready = veejay_output_initialize_owner(info);

    pthread_mutex_lock(&settings->start_mutex);
    settings->video_out_ready = output_ready ? 1 : -1;
    pthread_cond_broadcast(&settings->start_cond);
    pthread_mutex_unlock(&settings->start_mutex);

    if(!output_ready) {
        veejay_change_state(info, LAVPLAY_STATE_STOP);
#ifdef HAVE_SDL
        if(info->sdl) {
            atomic_store_int(&info->settings->sdl_visible, 0);
            vj_sdl_shutdown(info->sdl);
            atomic_store_int(&info->sdl_output_initialized, 0);
        }
#endif
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[DISPLAY] Renderer thread stopped during output initialization");
        return NULL;
    }

    if(info->instance_role == VJ_INSTANCE_ROLE_OUTPUT) {
        veejay_output_source_state *source_state =
            (veejay_output_source_state*)info->output_input_buffer;
        uint64_t last_stall_note_ns = vj_perf_now_ns();
        uint64_t next_idle_present_ns = 0;
        int last_graph_pattern = VJ_OUTPUT_PATTERN_PROGRAM;

        if(source_state->source_mode == VJ_OUTPUT_SOURCE_NETWORK)
            veejay_msg(VEEJAY_MSG_INFO, "[OUTPUT] Renderer consuming video frames over TCP");
        else if(source_state->source_mode == VJ_OUTPUT_SOURCE_SHM)
            veejay_msg(VEEJAY_MSG_INFO, "[OUTPUT] Renderer consuming video frames from shared memory");
        else
            veejay_msg(VEEJAY_MSG_INFO, "[OUTPUT] Renderer presenting blank canvas until a source is connected");

        while(atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {
            veejay_output_poll_events(info);
            source_state = (veejay_output_source_state*)info->output_input_buffer;
            if(!source_state) {
                veejay_msg(VEEJAY_MSG_ERROR, "[OUTPUT] Video source is unavailable");
                veejay_change_state(info, LAVPLAY_STATE_STOP);
                break;
            }
            const uint64_t renderer_start = vj_perf_now_ns();
            const uint64_t read_start = renderer_start;
            const uint64_t previous_sequence = info->output_input_sequence;
            int read_result = 0;

            if(source_state->source_mode == VJ_OUTPUT_SOURCE_NETWORK) {
                vj_tag *remote = vj_tag_get(source_state->remote_stream_id);
                if(remote) {
                    read_result = net_thread_get_frame_since(remote,
                                                             info->output_input_frame,
                                                             &source_state->remote_sequence);
                    if(read_result > 0)
                        info->output_input_sequence = source_state->remote_sequence;
                }
            }
            else if(source_state->source_mode == VJ_OUTPUT_SOURCE_SHM) {
                read_result = vj_shm_read_latest(info->input_shm,
                                                 source_state->transport_frame->data,
                                                 source_state->capacity,
                                                 &info->output_input_sequence);
            }

            const uint64_t read_end = vj_perf_now_ns();
            if(read_result > 0) {
                if(source_state->source_mode == VJ_OUTPUT_SOURCE_NETWORK) {
                    vj_perf_record((vj_perf_context*)info->perf,
                                   VJ_PERF_STAGE_NETWORK,
                                   read_start, read_end);
                }
                else {
                    vj_perf_record((vj_perf_context*)info->perf,
                                   VJ_PERF_STAGE_SHM_READ,
                                   read_start, read_end);
                    if(source_state->to_output) {
                        const uint64_t convert_start = vj_perf_now_ns();
                        yuv_convert_and_scale(source_state->to_output,
                                              source_state->transport_frame,
                                              info->output_input_frame);
                        vj_perf_record((vj_perf_context*)info->perf,
                                       VJ_PERF_STAGE_CONVERT,
                                       convert_start, vj_perf_now_ns());
                    }
                }
            }

            if(read_result < 0 &&
               source_state->source_mode == VJ_OUTPUT_SOURCE_SHM) {
                veejay_msg(VEEJAY_MSG_ERROR,
                           "[OUTPUT] Program shared-memory source became unreadable");
                veejay_change_state(info, LAVPLAY_STATE_STOP);
                break;
            }

            if(read_result == 0) {
                const int graph_pattern =
                    vj_output_graph_get_pattern((vj_output_graph*)info->output_graph);
                const int pattern_changed = graph_pattern != last_graph_pattern;
                const int have_cached_program = info->output_input_sequence != UINT64_MAX;

                if(pattern_changed)
                    next_idle_present_ns = 0;

                if(source_state->source_mode == VJ_OUTPUT_SOURCE_NONE ||
                   graph_pattern != VJ_OUTPUT_PATTERN_PROGRAM ||
                   (pattern_changed && have_cached_program))
                {
                    if(veejay_output_present_idle_graph(info, read_end,
                                                        &next_idle_present_ns,
                                                        pattern_changed))
                    {
                        vj_perf_record((vj_perf_context*)info->perf,
                                       VJ_PERF_STAGE_RENDERER_TOTAL,
                                       renderer_start, vj_perf_now_ns());
                    }
                }

                last_graph_pattern = graph_pattern;
                if(read_end - last_stall_note_ns >= 500000000ULL) {
                    vj_perf_note_source_stall((vj_perf_context*)info->perf, 1);
                    last_stall_note_ns = read_end;
                }
                usleep_accurate(1000, settings);
                continue;
            }

            last_stall_note_ns = read_end;
            if(previous_sequence != UINT64_MAX &&
               info->output_input_sequence > previous_sequence + 1ULL)
            {
                vj_perf_note_replace((vj_perf_context*)info->perf,
                                     info->output_input_sequence - previous_sequence - 1ULL);
            }
            info->output_input_frame->frame_num =
                (long long)info->output_input_sequence;
            veejay_output_push_frame(info,
                                     info->output_input_frame,
                                     (long long)info->output_input_sequence);
            last_graph_pattern =
                vj_output_graph_get_pattern((vj_output_graph*)info->output_graph);
            if(last_graph_pattern != VJ_OUTPUT_PATTERN_PROGRAM)
                next_idle_present_ns = vj_perf_now_ns() +
                                       veejay_output_frame_interval_ns(settings);
            veejay_output_poll_events(info);
            vj_perf_record((vj_perf_context*)info->perf,
                           VJ_PERF_STAGE_RENDERER_TOTAL,
                           renderer_start, vj_perf_now_ns());
        }
    }
    else {
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[DISPLAY] Waiting for first audio frame to be ready");
        while(atomic_load_int(&settings->first_audio_frame_ready) == 0 &&
              atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {
            veejay_output_poll_events(info);
            usleep_accurate(200, settings);
        }

        const double audio_start_offset =
            atomic_load_double(&settings->audio_start_offset);
        veejay_msg(VEEJAY_MSG_INFO,
                   "[DISPLAY] Audio anchor established at %.6f s",
                   audio_start_offset);

#ifdef HAVE_SDL
        veejay_present_clock_t present_clock;
        veejay_memset(&present_clock, 0, sizeof(present_clock));
#endif

        while(atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {
            veejay_output_poll_events(info);

            const uint64_t renderer_start = vj_perf_now_ns();
            const uint64_t queue_wait_start = renderer_start;
            vj_video_packet_t *packet = veejay_video_queue_get_packet(info);
            const uint64_t queue_wait_end = vj_perf_now_ns();
            uint64_t diag_blocked_ns = queue_wait_end - queue_wait_start;
            vj_perf_record((vj_perf_context*)info->perf,
                           VJ_PERF_STAGE_QUEUE_WAIT,
                           queue_wait_start, queue_wait_end);
            if(atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP) {
                if(packet)
                    veejay_video_queue_return_packet(info, packet);
                break;
            }

            if(!packet)
                continue;

            if(!packet->frame || packet->timeline_frame < 0) {
                veejay_video_queue_return_packet(info, packet);
                continue;
            }

            veejay_packet_state_t packet_state =
                veejay_video_packet_state(settings, packet);
            if(packet_state != VJ_PACKET_CURRENT) {
                info->stats.dropped_frames++;
                vj_perf_note_drop((vj_perf_context*)info->perf, 1);
                veejay_video_queue_return_packet(info, packet);
                continue;
            }

            const double spvf = packet->duration_s > 0.0 ?
                                packet->duration_s :
                                vj_runtime_effective_spvf(settings);

            double ready_lead_s = 0.0;
#ifdef HAVE_SDL
            int timed_sdl =
                veejay_present_clock_sync(info, packet, &present_clock);
            if(timed_sdl) {
                ready_lead_s =
                    veejay_present_clock_ready_lead(&present_clock, spvf);
                atomic_store_double(&settings->video_present_ready_lead_s,
                                    ready_lead_s);
            }
#else
            atomic_store_double(&settings->video_present_ready_lead_s, 0.0);
#endif

            const uint64_t sync_wait_start = vj_perf_now_ns();
            veejay_output_wait_until(info,
                                     packet->pts_s - ready_lead_s);
            const uint64_t sync_wait_end = vj_perf_now_ns();
            diag_blocked_ns += sync_wait_end - sync_wait_start;
            vj_perf_record((vj_perf_context*)info->perf,
                           VJ_PERF_STAGE_SYNC_WAIT,
                           sync_wait_start, sync_wait_end);
            if(atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP) {
                veejay_video_queue_return_packet(info, packet);
                break;
            }

            veejay_output_poll_events(info);
            packet_state = veejay_video_packet_state(settings, packet);
            if(packet_state != VJ_PACKET_CURRENT) {
                info->stats.dropped_frames++;
                vj_perf_note_drop((vj_perf_context*)info->perf, 1);
                veejay_video_queue_return_packet(info, packet);
                continue;
            }

            veejay_prepared_output_t prepared;
#ifdef HAVE_SDL
            const uint64_t output_prepare_start = vj_perf_now_ns();
#endif
            if(!veejay_output_prepare_frame(info, packet->frame,
                                            packet->timeline_frame,
                                            &prepared))
            {
                info->stats.dropped_frames++;
                vj_perf_note_drop((vj_perf_context*)info->perf, 1);
                veejay_video_queue_return_packet(info, packet);
                continue;
            }

#ifdef HAVE_SDL
            timed_sdl = timed_sdl && prepared.sdl_prepared;
            if(timed_sdl) {
                const double prepare_s =
                    (double)(vj_perf_now_ns() - output_prepare_start) /
                    1000000000.0;
                veejay_present_clock_note_prepare(&present_clock, prepare_s);
            }
#endif

            double submit_target_s = packet->pts_s;
#ifdef HAVE_SDL
            double display_target_s = packet->pts_s;
            int target_is_vblank = 0;
            if(timed_sdl) {
                const double master_now_s =
                    vj_runtime_master_clock_now_s(info, NULL);
                submit_target_s =
                    veejay_present_clock_submit_time(&present_clock,
                                                     packet->pts_s,
                                                     master_now_s,
                                                     &display_target_s,
                                                     &target_is_vblank);
            }
#endif

            const uint64_t commit_wait_start = vj_perf_now_ns();
            veejay_output_wait_until(info, submit_target_s);
            const uint64_t commit_wait_end = vj_perf_now_ns();
            diag_blocked_ns += commit_wait_end - commit_wait_start;
            vj_perf_record((vj_perf_context*)info->perf,
                           VJ_PERF_STAGE_SYNC_WAIT,
                           commit_wait_start, commit_wait_end);
            if(atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP) {
                veejay_output_discard_prepared(info, &prepared);
                veejay_video_queue_return_packet(info, packet);
                break;
            }

            veejay_output_poll_events(info);
            packet_state = veejay_video_packet_state(settings, packet);
            if(packet_state != VJ_PACKET_CURRENT) {
                veejay_output_discard_prepared(info, &prepared);
                info->stats.dropped_frames++;
                vj_perf_note_drop((vj_perf_context*)info->perf, 1);
                veejay_video_queue_return_packet(info, packet);
                continue;
            }

#ifdef HAVE_SDL
            const double submit_master_s =
                vj_runtime_master_clock_now_s(info, NULL);
#endif
            if(!veejay_output_present_prepared(info, &prepared)) {
                veejay_output_discard_prepared(info, &prepared);
                info->stats.dropped_frames++;
                vj_perf_note_drop((vj_perf_context*)info->perf, 1);
                veejay_video_queue_return_packet(info, packet);
                continue;
            }

#ifdef HAVE_SDL
            if(timed_sdl) {
                const double present_master_s =
                    veejay_present_completion_master_s(info,
                                                       &prepared.sdl_timing);
                veejay_present_clock_note_present(&present_clock,
                                                  &prepared.sdl_timing,
                                                  submit_master_s,
                                                  present_master_s,
                                                  display_target_s,
                                                  target_is_vblank);
                atomic_store_double(
                    &settings->video_present_ready_lead_s,
                    veejay_present_clock_ready_lead(&present_clock, spvf));
            }
#endif

            veejay_output_publish_prepared(info, &prepared);
            veejay_output_poll_events(info);

            veejay_video_queue_return_packet(info, packet);
            const uint64_t renderer_end = vj_perf_now_ns();
            vj_perf_record((vj_perf_context*)info->perf,
                           VJ_PERF_STAGE_RENDERER_TOTAL,
                           renderer_start, renderer_end);
            veejay_sample_thread_diag_note(info,
                                           &sample_diag,
                                           "DISPLAY",
                                           renderer_end,
                                           renderer_end - renderer_start,
                                           diag_blocked_ns);

        }
    }

    atomic_store_double(&settings->video_present_ready_lead_s, 0.0);
#ifdef HAVE_SDL
    if(info->sdl && atomic_load_int(&info->sdl_output_initialized)) {
        atomic_store_int(&info->settings->sdl_visible, 0);
        vj_sdl_shutdown(info->sdl);
        atomic_store_int(&info->sdl_output_initialized, 0);
    }
#endif

    veejay_msg(VEEJAY_MSG_INFO, "[DISPLAY] Renderer thread exiting...");
    return NULL;
}


static void Welcome(veejay_t *info)
{
    const char *timing_name = "custom";
    if(fabs(info->current_edit_list->video_fps - 23.976f) < 0.01f)
        timing_name = "23.976";
    else if(fabs(info->current_edit_list->video_fps - 25.0f) < 0.01f)
        timing_name = "PAL/25";
    else if(fabs(info->current_edit_list->video_fps - 29.97f) < 0.01f)
        timing_name = "NTSC/29.97";
    else if(fabs(info->current_edit_list->video_fps - 30.0f) < 0.01f)
        timing_name = "30";

    veejay_msg(VEEJAY_MSG_INFO, "Instance: %s (%s), control port %d",
               info->instance_id,
               veejay_instance_role_name(info->instance_role),
               info->uc->port);
	veejay_msg(VEEJAY_MSG_INFO, "Video project settings: %ldx%ld, Timing: [%s], fps [%.3f], %s",
			info->video_output_width,
			info->video_output_height,
			timing_name,
			info->current_edit_list->video_fps, 
			info->current_edit_list->video_inter==0 ? "Not interlaced" : "Interlaced" );
	if(info->audio==AUDIO_PLAY && info->edit_list->has_audio)
		veejay_msg(VEEJAY_MSG_INFO, "                        %ldHz %d Channels %dBps (%d Bit)",
				info->current_edit_list->audio_rate,
				info->current_edit_list->audio_chans,
				info->current_edit_list->audio_bps,
				info->current_edit_list->audio_bits);

	veejay_msg(VEEJAY_MSG_INFO, "Bezeker: %s", (info->bezerk == 1 ? "Sample restart when switching mixing channels" : 
		"No sample restart when switching mixing channels" ));
  	veejay_msg(VEEJAY_MSG_INFO, "Log level: %s", (info->verbose == 0 ? "Normal" : "Verbose" ));

	if(info->settings->composite )
	{
		veejay_msg(VEEJAY_MSG_INFO, "Software composite - projection screen is %d x %d",
			info->video_output_width, info->video_output_height );
	}

	veejay_msg(VEEJAY_MSG_INFO,"Type 'man veejay' in a shell to learn more about veejay");
	veejay_msg(VEEJAY_MSG_INFO,"For a list of events, type 'veejay -u |less' in a shell");
	veejay_msg(VEEJAY_MSG_INFO,"Use 'reloaded' to enter interactive mode");
	veejay_msg(VEEJAY_MSG_INFO,"Alternatives are OSC applications or 'sendVIMS' extension for PD"); 

	int k = verify_working_dir();
	if( k > 0 )
	{
		veejay_msg(VEEJAY_MSG_WARNING,
			"Found %d veejay project files in current working directory (.edl,.sl, .cfg,.avi)",k);
		veejay_msg(VEEJAY_MSG_WARNING,
			"If you want to start a new project, start veejay in an empty directory");
	}
	if( info->is_master ) {
		veejay_msg(VEEJAY_MSG_INFO, "This instance is the master video out");
	}
	else if(info->master_origin != NULL){
		veejay_msg(VEEJAY_MSG_INFO, "Syncing changes with %s:%d", info->master_origin, info->master_origin_port );
	}
}



#ifdef HAVE_JACK
static void veejay_audio_beat_ensure_default_action(vj_audio_beat_shared_t *s, const char *reason)
{
    if(!s)
        return;

    if(!atomic_load_int(&s->initialized))
        return;

    if(atomic_load_int(&s->action_mode) == VJ_AUDIO_BEAT_ACTION_NONE)
    {
        vj_audio_beat_set_action(s, VJ_AUDIO_BEAT_ACTION_AUTO_FX);
        veejay_msg(VEEJAY_MSG_INFO,
                   "[AUDIO-BEAT] default action corrected to auto-fx(2) at %s",
                   reason ? reason : "unknown");
    }
}

#endif

int veejay_open(veejay_t * info)
{
    video_playback_setup *settings = (video_playback_setup *) info->settings;
	pthread_condattr_t attr;
	pthread_condattr_init(&attr);
	pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);

    int i;
    
    pthread_mutex_init(&(settings->control_mutex), NULL);
    pthread_mutex_init(&(settings->start_mutex), NULL);

    pthread_mutex_init(&settings->mutex, NULL);
    pthread_cond_init(&settings->producer_wait_cv, &attr);
    pthread_cond_init(&settings->renderer_wait_cv, &attr);
    pthread_cond_init(&settings->data_ready_cv, &attr);
    pthread_cond_init(&settings->start_cond, &attr);
    pthread_condattr_destroy(&attr);
    
    settings->producer_index = 0;
    settings->renderer_index = 0;
    settings->frames_available = 0;
	settings->warmup_frames = 2;
    atomic_store_int(&settings->video_present_epoch, 0);
    atomic_store_double(&settings->video_present_ready_lead_s, 0.0);
    atomic_store_int(&settings->record_audio_source, VJ_RECORD_AUDIO_SOURCE_AUTO);

#ifdef HAVE_JACK
    vj_audio_sync_init(&settings->audio_sync, 2);

    /*
     * Beat analysis is independent from audio playback.
     * Starting veejay with playback disabled must not make the beat detector
     * unavailable; the detector thread can still open JACK capture later.
     */
    vj_audio_beat_init(&settings->audio_beat, 2);
    vj_audio_beat_set_video_fps(&settings->audio_beat, settings->output_fps);
    vj_audio_beat_bind_sync(&settings->audio_beat, &settings->audio_sync);
    veejay_audio_beat_ensure_default_action(&settings->audio_beat, "open");
#endif

    for(i = 0; i < VIDEO_QUEUE_LEN ; i ++ )
    {
        settings->buffers[i] = veejay_allocate_frame_buffer(info); 
        if (!settings->buffers[i]) {
             veejay_msg(VEEJAY_MSG_ERROR, "Failed to allocate queue buffer %d. Aborting.", i);
             return 0;
        }
        settings->video_packets[i].frame = settings->buffers[i];
        settings->video_packets[i].queue_index = i;
        settings->video_packets[i].timeline_frame = -1;
        settings->video_packets[i].source_frame = -1;
        settings->states[i] = BUFFER_FREE;
    }

	return 1;
}

static int veejay_get_norm( char n )
{
	if( n == 'p' )
		return VIDEO_MODE_PAL;
	if( n == 's' )
		return VIDEO_MODE_SECAM;
	if( n == 'n' )
		return VIDEO_MODE_NTSC;

	return VIDEO_MODE_PAL;
}

static int veejay_mjpeg_set_playback_rate(veejay_t *info, float video_fps, int norm)
{
	video_playback_setup *settings = (video_playback_setup *) info->settings;

    video_fps = vj_runtime_clamp_fps(video_fps);
    settings->spvf = vj_runtime_spvf_from_fps(video_fps);
    settings->output_fps = video_fps;
	settings->usec_per_frame = vj_el_get_usec_per_frame(video_fps);
    double media_fps = (info->edit_list && info->edit_list->video_fps > 0.0) ? info->edit_list->video_fps : video_fps;
    atomic_store_double(&settings->runtime_playback_rate, (double)video_fps / media_fps);
    atomic_store_double(&settings->fps_epoch_s, 0.0);
    atomic_store_long_long(&settings->fps_epoch_frame, 0);
    atomic_store_int(&settings->fps_generation, 0);
    atomic_store_int(&settings->video_mapping_epoch, 0);
    atomic_store_long_long(&settings->video_mapping_frame, 0);
    atomic_store_int(&settings->video_present_epoch, 0);
    atomic_store_double(&settings->video_present_ready_lead_s, 0.0);

	veejay_msg(
		VEEJAY_MSG_INFO,
		"Playback rate is %f FPS, %d usec_per_frame, SPVF=%g",
		video_fps,
		settings->usec_per_frame,
		settings->spvf
	);

	return 1;
}


int veejay_close(veejay_t *info)
{
    video_playback_setup *settings = (video_playback_setup *)info->settings;
    int success = 1;

    veejay_wake_playback_waiters(info);

    safe_join(&settings->renderer_thread, "Renderer");
    safe_join(&settings->producer_thread, "Producer");
    safe_join(&settings->audio_playback_thread, "Audio playback");
#ifdef HAVE_JACK
    safe_join(&settings->audio_beat_thread, "Audio beat");
    safe_join(&settings->audio_sync_thread, "Audio sync");
    vj_perform_audio_stop(info);
    vj_audio_sync_free(&settings->audio_sync);
#endif

    veejay_change_state_save(info, LAVPLAY_STATE_STOP);

    pthread_mutex_destroy(&settings->mutex);
    pthread_mutex_destroy(&settings->control_mutex);
    pthread_mutex_destroy(&settings->start_mutex);
    pthread_cond_destroy(&settings->producer_wait_cv);
    pthread_cond_destroy(&settings->renderer_wait_cv);
    pthread_cond_destroy(&settings->data_ready_cv);
    pthread_cond_destroy(&settings->start_cond);

    for (int i = 0; i < VIDEO_QUEUE_LEN; i++)
        if (settings->buffers[i]) veejay_free_frame_buffer(settings->buffers[i]);

    return success;
}

int veejay_init(veejay_t * info, int x, int y,char *arg, int def_tags, int gen_tags )
{
	editlist *el = NULL;
	video_playback_setup *settings = info->settings;

	int id=0;

	if(info->video_out<0)
	{
		veejay_msg(VEEJAY_MSG_ERROR, "No video output driver selected (see man veejay)");
		return -1;
	}
	// A configured geometry overrides automatic CLI placement. Zero is a valid
	// coordinate, so either configured axis makes the pair authoritative.
	if(info->uc->geox != 0 || info->uc->geoy != 0) {
		x = info->uc->geox;
		y = info->uc->geoy;
	}
	if(x != -1 || y != -1) {
		info->uc->geox = x == -1 ? 0 : x;
		info->uc->geoy = y == -1 ? 0 : y;
	}

	vj_event_init((void*)info);

	if (veejay_init_editlist(info) != 0)
	{
		veejay_msg(VEEJAY_MSG_ERROR, 
		           "Cannot initialize the EditList");
		return -1;
	}

	el = info->edit_list;

	if(!vj_mem_threaded_init( info->video_output_width, info->video_output_height ) )
		return 0;

	vj_tag_set_veejay_t(info);

	int driver = 1;
	if (vj_tag_init(info->video_output_width, info->video_output_height, info->pixel_format,driver) != 0)
	{
		veejay_msg(VEEJAY_MSG_ERROR, "Error while initializing Stream Manager");
		return -1;
	}
#ifdef HAVE_FREETYPE
	info->font = vj_font_init( info->video_output_width,info->video_output_height,el->video_fps,0 );

	if(!info->font) {
		veejay_msg(VEEJAY_MSG_ERROR, "Error while initializing font system");
		return -1;
	}
#endif

	if(info->settings->splitscreen) {
		char split_cfg[1024];
		snprintf(split_cfg,sizeof(split_cfg),"%s/splitscreen.cfg", info->homedir );

		vj_split_set_master( info->uc->port );
		
		info->splitter = vj_split_new_from_file( split_cfg, info->video_output_width,info->video_output_height, PIX_FMT_YUV444P );
	}

	info->osd = vj_font_single_init(info->video_output_width,
	                                info->video_output_height,
	                                el->video_fps,
	                                info->homedir);

	if(!info->osd) {
		veejay_msg(VEEJAY_MSG_ERROR, "Error while initializing font system for OSD");
		return -1;
	}

	if(!sample_init( (info->video_output_width * info->video_output_height), info->font, info->plain_editlist,info ) ) {
		veejay_msg(VEEJAY_MSG_ERROR, "Internal error while initializing sample administrator");
		return -1;
	}

	sample_set_project(info->pixel_format,
	                   info->auto_deinterlace,
	                   info->preserve_pathnames,
	                   0,
	                   el->video_norm,
	                   info->video_output_width,
	                   info->video_output_height);

	int full_range = veejay_set_yuv_range( info );
	yuv_set_pixel_range(full_range);
    vje_set_rgb_parameter_conversion_type(full_range);

	info->settings->sample_mode = SSM_422_444;

	if((info->effect_frame1->width & 1) != 0 || (info->effect_frame1->height & 1) != 0) {
		veejay_msg(VEEJAY_MSG_WARNING,
		           "Odd output resolution %dx%d may be incompatible with subsampled YUV paths",
		           info->effect_frame1->width,
		           info->effect_frame1->height);
	}

    if(!vj_perform_init(info))
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to initialize Veejay Performer");
        return -1;
    }

    info->output_graph = vj_output_graph_create(info->video_output_width,
                                                 info->video_output_height,
                                                 info->effect_frame1);
    if(!info->output_graph) {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to initialize output graph");
        return -1;
    }

    info->shm = vj_shm_new_master( info->homedir,info->effect_frame1 );
	if( !info->shm ) {
		veejay_msg(VEEJAY_MSG_WARNING, "Unable to initialize shared resource");
	}

	if( info->settings->composite || info->instance_role == VJ_INSTANCE_ROLE_OUTPUT )
	{
		char path[1024];
		snprintf(path,sizeof(path),"%s/viewport.cfg", info->homedir);
		int comp_mode = info->settings->composite;

		info->composite = composite_init( info->video_output_width, info->video_output_height,
		                                 info->video_output_width, info->video_output_height,
		                                 path,
		                                 info->settings->sample_mode,
		                                 yuv_which_scaler(),
		                                 info->pixel_format,
		                                 &comp_mode);

		if(!info->composite) {
			return -1;
		}
		composite_set_file_mode( info->composite, info->homedir, info->uc->playback_mode,info->uc->sample_id);

		info->settings->zoom = 0;
		info->settings->composite = ( comp_mode == 1 ? 1: 0);
	}

	if(!info->bes_width)
		info->bes_width = info->video_output_width;
	if(!info->bes_height)
		info->bes_height = info->video_output_height;


	vje_init( info->video_output_width,info->video_output_height);
#ifdef HAVE_JACK
    /*
     * Build the audio-beat auto-FX metadata table for every JACK build,
     * even when audio playback is disabled.
     *
     * info->audio == NO_AUDIO only means playback is off.  The beat detector
     * can still run as JACK capture-only and needs this table to translate
     * active FX parameters into beat modulation targets.
     */
    if(!vj_audio_beat_auto_build_table()) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-BEAT] auto-fx metadata table could not be built after vje_init(); auto-FX mapping will have no targets");
    }
#endif

	if(info->dump)
		vje_dump();
	
    if( info->settings->action_scheduler.sl && info->settings->action_scheduler.state )
	{
		int initial_sample = info->uc->sample_id;
		int initial_mode = info->uc->playback_mode;
		if(sample_open_and_watch( info->settings->action_scheduler.sl,
		                       info->composite,
		                       info->seq, info->font, el, &initial_sample, &initial_mode) )
			veejay_msg(VEEJAY_MSG_INFO, "Loaded samplelist %s from actionfile (mode %d, sample %d)",
			           info->settings->action_scheduler.sl, initial_mode, initial_sample );
		info->uc->playback_mode = initial_mode;
		info->uc->sample_id = initial_sample;
	}

	if( settings->action_scheduler.state )
	{
		settings->action_scheduler.state = 0;
	}

	int instances = 0;
	int server_ready = vj_server_setup(info);
	const char *strict_port_env = getenv("VEEJAY_STRICT_PORT");
	const int strict_port = strict_port_env && *strict_port_env && atoi(strict_port_env) != 0;

	if(!server_ready && strict_port) {
		veejay_msg(VEEJAY_MSG_ERROR,
			"Port %d -~ %d is in use and strict port binding was requested; refusing automatic port fallback",
			info->uc->port, info->uc->port + 6);
		return -1;
	}

	while((instances < 4) && !server_ready)
	{
		int port = info->uc->port;
		int new_port = info->uc->port + 1000;
		instances ++;
		veejay_msg((instances < 4 ? VEEJAY_MSG_WARNING: VEEJAY_MSG_ERROR),
			"Port %d -~ %d in use, trying to start on port %d (%d/%d attempts)", port,port+6, new_port , instances, 4 - instances);
		info->uc->port = new_port;
		if(instances < 4)
			server_ready = vj_server_setup(info);
	}

	if(!server_ready || instances >= 4) {
		veejay_msg(VEEJAY_MSG_ERROR,"Unable to start network server. Most likely, there is already a veejay running");
		veejay_msg(VEEJAY_MSG_ERROR,"If you want to run multiple veejay's on the same machine, use the '-p/--port' option");
		veejay_msg(VEEJAY_MSG_ERROR,"For example: $ veejay -p 4490 -d");
		return -1;
	}

    if(!info->instance_id_explicit)
        snprintf(info->instance_id, sizeof(info->instance_id), "%s-%d",
                 veejay_instance_role_name(info->instance_role), info->uc->port);

    if(info->instance_role == VJ_INSTANCE_ROLE_PROGRAM && info->shm)
        vj_shm_set_status(info->shm, 1);

    if(info->instance_role == VJ_INSTANCE_ROLE_OUTPUT && !veejay_output_source_attach(info))
        return -1;

    vj_perf_set_identity((vj_perf_context*)info->perf,
                         info->instance_id,
                         info->instance_role,
                         info->uc->port,
                         settings->output_fps);

    if(info->vjs[VEEJAY_PORT_CMD])
        vj_server_discovery_enable(info->vjs[VEEJAY_PORT_CMD],
                                   info->instance_id,
                                   veejay_instance_role_name(info->instance_role),
                                   info->uc->port);

    veejay_msg(VEEJAY_MSG_INFO, "[INSTANCE] role=%s id=%s port=%d",
               veejay_instance_role_name(info->instance_role),
               info->instance_id, info->uc->port);

    if(info->composite) {
        int viewport_active = 0;
        composite_bind_port_configuration(info->composite,
                                          info->homedir,
                                          info->uc->port,
                                          &viewport_active);
        composite_set_status(info->composite, viewport_active);
        info->settings->composite = viewport_active ? 1 : 0;
        info->settings->zoom = 0;
    }

    if(info->instance_role != VJ_INSTANCE_ROLE_OUTPUT && info->composite &&
       !veejay_output_pattern_projection_init(info))
    {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "Unable to initialize renderer projection staging for test patterns");
    }

	/* now setup the output driver */
	switch (info->video_out)
	{
		case 0:
		case 1:
		case 2:
			break;
		case 3:
			veejay_msg(VEEJAY_MSG_INFO, "Entering headless mode (no visual output)");
		break;

		case 4:
			veejay_msg(VEEJAY_MSG_INFO, "Entering Y4M streaming mode (420JPEG)");
			info->y4m = vj_yuv4mpeg_alloc( info->video_output_width,info->video_output_height,info->effect_frame1->fps, info->pixel_format );
			if( vj_yuv_stream_start_write( info->y4m, info->effect_frame1, info->y4m_file, Y4M_CHROMA_420JPEG ) == -1 )
			{
				return -1;
			}
		break;

		case 5:
			veejay_msg(VEEJAY_MSG_INFO, "Entering vloopback streaming mode. ");
			info->vloopback = vj_vloopback_open( info->y4m_file, info->effect_frame1, info->video_output_width, info->video_output_height, -1 );
			if( info->vloopback == NULL )
			{
				veejay_msg(0, "Cannot open %s as vloopback", info->y4m_file);
				return -1;
			}
		break;

		case 6:
			veejay_msg(VEEJAY_MSG_INFO, "Entering Y4M streaming mode (422)");
			info->y4m = vj_yuv4mpeg_alloc( info->video_output_width,info->video_output_height,info->effect_frame1->fps, info->pixel_format );
			if( vj_yuv_stream_start_write( info->y4m, info->effect_frame1, info->y4m_file, Y4M_CHROMA_422 ) == -1 ) {
				return -1;
			}
		break;
		case 7:
			veejay_msg(VEEJAY_MSG_INFO, "Entering vloopback streaming mode. ");
			info->vloopback = vj_vloopback_open( info->y4m_file, info->effect_frame1, info->video_output_width, info->video_output_height, PIX_FMT_YUV420P );
			if( info->vloopback == NULL )
			{
				veejay_msg(0, "Cannot open %s as vloopback", info->y4m_file);
				return -1;
			}
		break;
		case 8:
			veejay_msg(VEEJAY_MSG_INFO, "Entering vloopback streaming mode. ");
			info->vloopback = vj_vloopback_open( info->y4m_file, info->effect_frame1, info->video_output_width, info->video_output_height, PIX_FMT_BGR24);
			if( info->vloopback == NULL )
			{
				veejay_msg(0, "Cannot open %s as vloopback", info->y4m_file);
				return -1;
			}
		break;		
		default:
			break;
	}

	if( gen_tags > 0 ) {
		int total  = 0;
		int *world = plug_find_all_generator_plugins( &total );
		if( total == 0 ) {
			veejay_msg(0,"No generator plugins found");
			return -1;
		}
		int i;
		int plugrdy = 0;
		for ( i = 0; i < total; i ++ ) {
			int plugid = world[i];
			if( vj_tag_new( VJ_TAG_TYPE_GENERATOR, NULL,-1, el, info->pixel_format,
			               plugid, 0, 0 ) > 0 )
				plugrdy++;
		}

		free(world);

		if( plugrdy > 0 ) {
			veejay_msg(VEEJAY_MSG_INFO, "Initialized %d generators", plugrdy);
			info->uc->playback_mode = VJ_PLAYBACK_MODE_TAG;
			info->uc->sample_id = ( gen_tags <= plugrdy ? gen_tags : 1 );
		} else {
			return -1;
		}
	}

	if(def_tags >= 0 && id <= 0)
	{
		char vidfile[1024];
		int default_chan = 1;
		char *chanid = getenv("VEEJAY_DEFAULT_CHANNEL");
		if(chanid != NULL )
			default_chan = atoi(chanid);
		else
			veejay_msg(VEEJAY_MSG_DEBUG, "env VEEJAY_DEFAULT_CHANNEL=channel not set (defaulting to 1)");

		snprintf(vidfile,sizeof(vidfile),"/dev/video%d", def_tags);
		int nid =	veejay_create_tag( info, VJ_TAG_TYPE_V4L, vidfile, info->nstreams, default_chan, def_tags );
		if( nid> 0)
		{
			veejay_msg(VEEJAY_MSG_INFO, "Requested capture device available as stream %d", nid );
		}
		else
		{
			return -1;
		}
		if(!info->load_sample_file && !info->load_action_file) {
			info->uc->playback_mode = VJ_PLAYBACK_MODE_TAG;
			info->uc->sample_id = nid;
		}
	
	}
	else if( info->uc->file_as_sample && id <= 0)
	{
		long i,n=el->num_video_files;
		for(i = 0; i < n; i ++ )
		{
			long start=0,end=2;
			if(vj_el_get_file_entry( info->edit_list, &start,&end, i ))
			{
				editlist *sample_el = veejay_edit_copy_to_new(	info,info->edit_list,start,end );
				if(!el)
				{
					veejay_msg(0, "Unable to start from file, Abort");
					return -1;
				}
			
				sample_info *skel = sample_skeleton_new( 0, end - start );
				if(skel)
				{
					skel->edit_list = sample_el;
          char* sample_name;
          if(!vj_get_sample_display_name(&sample_name, el->video_file_list[i])){
            veejay_msg(VEEJAY_MSG_ERROR,"Failed to create new sample filename for '%s'", el->video_file_list[i]);
          } else {
            snprintf(skel->descr, SAMPLE_MAX_DESCR_LEN, "%s", sample_name);
            free (sample_name);
          }
					sample_store(skel,0);
				}
			}
		}
		if(!info->load_sample_file && !info->load_action_file) {
			info->uc->playback_mode = VJ_PLAYBACK_MODE_SAMPLE;
			info->uc->sample_id = 1;
		}
	}
	else if(info->dummy->active && id <= 0 && !info->load_sample_file && !info->load_action_file)
	{
		int dummy_id;
		/* Use dummy mode, action file could have specified something */
		if( vj_tag_size() <= 0 )
			dummy_id = vj_tag_new( VJ_TAG_TYPE_COLOR, (char*) "Solid", -1, el,info->pixel_format,-1,0,0);
		else
			dummy_id = vj_tag_highest_valid_id();
		
		if( info->uc->sample_id <= 0 )
		{
			info->uc->playback_mode = VJ_PLAYBACK_MODE_TAG;
			info->uc->sample_id = dummy_id;
		}
	}

	if (!veejay_mjpeg_set_playback_rate(info, info->dummy->fps, veejay_get_norm(info->dummy->norm) ))
	{
		return -1;
	}


    info->settings->transition.ptr = shapewipe_malloc( info->video_output_width, info->video_output_height);
    if(!info->settings->transition.ptr) {
        veejay_msg(VEEJAY_MSG_ERROR,"Unable to initialize shapewipe");
        return -1;
    }

	if(veejay_open(info) != 1)
	{
		veejay_msg(VEEJAY_MSG_ERROR, "Unable to initialize the threading system");
		return -1;
	}

	return 0;
}

static double vj_measure_pause_cost_once(void)
{
    const int iterations = 10000000;
    struct timespec start, end;

    for (int i = 0; i < 10000; ++i) {
#if defined(__i386__) || defined(__x86_64__)
        __builtin_ia32_pause();
#elif defined(__arm__) || defined(__aarch64__)
        __asm__ volatile("yield");
#endif
    }

    clock_gettime(CLOCK_MONOTONIC, &start);

    for (int i = 0; i < iterations; ++i) {
#if defined(__i386__) || defined(__x86_64__)
        __builtin_ia32_pause();
#elif defined(__arm__) || defined(__aarch64__)
        __asm__ volatile("yield" ::: "memory");
#endif
    }

    clock_gettime(CLOCK_MONOTONIC, &end);

    long sec  = end.tv_sec  - start.tv_sec;
    long nsec = end.tv_nsec - start.tv_nsec;
    long long total_ns = (long long)sec * 1000000000LL + nsec;

    return (double)total_ns / (double)iterations;
}

double vj_calibrate_pause_cost_ns(void)
{
    double best = 1e9;

    for (int i = 0; i < 3; ++i) {
        double v = vj_measure_pause_cost_once();
        if (v < best)
            best = v;
    }

    return best;
}
static long long vj_calibrate_nanosleep_overshoot(int iterations)
{
    struct timespec t1, t2;
    const long long request_ns = 100000;

    long long max_overshoot = 0;

    for (int i = 0; i < iterations; i++) {

        struct timespec req = {
            .tv_sec = 0,
            .tv_nsec = request_ns
        };

        clock_gettime(CLOCK_MONOTONIC, &t1);
        nanosleep(&req, NULL);
        clock_gettime(CLOCK_MONOTONIC, &t2);

        long long elapsed =
            (t2.tv_sec - t1.tv_sec) * 1000000000LL +
            (t2.tv_nsec - t1.tv_nsec);

        long long overshoot = elapsed - request_ns;

        if (overshoot > max_overshoot)
            max_overshoot = overshoot;
    }

    return max_overshoot;
}

static int vj_detect_preempt_rt(void) {
    FILE *fp = fopen("/sys/kernel/realtime", "r");
    if (fp) {
        int is_rt = 0;
        if (fscanf(fp, "%d", &is_rt) == 1) {
            fclose(fp);
            return is_rt;
        }
        fclose(fp);
    }
    return 0;
}

static void vj_set_realtime_priority(video_playback_setup *settings, int user_max_priority) {
    struct sched_param param;
    int policy;
    int ret;

    ret = pthread_getschedparam(pthread_self(), &policy, &param);
    if (ret != 0) {
        perror("pthread_getschedparam failed");
        return;
    }

    int max_priority = sched_get_priority_max(SCHED_FIFO);
    if (max_priority == -1) {
        perror("sched_get_priority_max failed");
        return;
    }
    
    if(max_priority > user_max_priority)
	max_priority = user_max_priority;

    param.sched_priority = max_priority;
    
    ret = pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);

	if(settings->is_rt_kernel) {
		veejay_msg(VEEJAY_MSG_INFO, " PERFORMANCE: PREEMPT_RT kernel detected!");
		veejay_msg(VEEJAY_MSG_INFO, " SCHEDULER:   Hard real-time constraints enabled.");
		veejay_msg(VEEJAY_MSG_INFO, " AUDIO:       Jitter minimized for stable playback.");
	}
	else {
		veejay_msg(VEEJAY_MSG_INFO, "[PERF] Standard kernel detected. Using safety sleep thresholds.");
	}
    
    if (ret != 0) {
        veejay_msg(VEEJAY_MSG_WARNING, "pthread_setschedparam failed. Not running as RT thread.");
    } else {
        veejay_msg(VEEJAY_MSG_INFO, "[AUDIO] TID %lu: Priority successfully set to SCHED_FIFO with level %d", 
               (unsigned long)gettid(), max_priority);
    }
    

    veejay_msg(VEEJAY_MSG_INFO, "[AUDIO] TID %lu: Running as high-priority task, clock overshoot set to %lld µs", (unsigned long)gettid(), atomic_load_long_long(&settings->clock_overshoot));
}

static void vj_audio_setup_rt_thread(video_playback_setup *settings) {

	long long overshoot = vj_calibrate_nanosleep_overshoot(10000);
    long long clock_overshoot = overshoot + overshoot / 4;

    if (clock_overshoot < 30000)
        clock_overshoot = 30000;
    if (clock_overshoot > 300000)
        clock_overshoot = 300000;

    atomic_store_long_long(&settings->clock_overshoot, clock_overshoot);
    atomic_store_double(&settings->pause_cost_ns, vj_calibrate_pause_cost_ns());
	

	settings->is_rt_kernel = vj_detect_preempt_rt();

    vj_set_realtime_priority(settings,49);
	
	if (seteuid(getuid()) < 0)
	{
		veejay_msg(VEEJAY_MSG_ERROR, "Unable to drop privileges to effective user: %s", strerror(errno));
		return;
	}

}

static void vj_suggest_fit_preview_size(int w, int h, int *out_w, int *out_h)
{
    const int max_w = 500;
    const int max_h = 300;

    double scale_w = (double)max_w / (double)w;
    double scale_h = (double)max_h / (double)h;

    double s = (scale_w < scale_h) ? scale_w : scale_h;

    if (s > 1.0) s = 1.0;

    *out_w = (int)(w * s);
    *out_h = (int)(h * s);
}

static void veejay_producer_initialize_playmode(veejay_t *info) {
	video_playback_setup *settings = info->settings;
 
	switch(info->uc->playback_mode)
    {
        case VJ_PLAYBACK_MODE_PLAIN:
            info->current_edit_list = info->edit_list;

			atomic_store_long_long(&settings->min_frame_num, 0);
			atomic_store_long_long(&settings->max_frame_num, info->edit_list->total_frames);
			veejay_msg(VEEJAY_MSG_INFO, "Playing plain video, frames %lld - %lld", settings->min_frame_num, settings->max_frame_num );
            atomic_store_int(&settings->current_playback_speed, 1);
        break;

        case VJ_PLAYBACK_MODE_TAG:
            veejay_start_playing_stream(info,info->uc->sample_id);    
            veejay_msg(VEEJAY_MSG_INFO, "Playing stream %d", info->uc->sample_id);
        break;

        case VJ_PLAYBACK_MODE_PATTERN:
            info->uc->playback_mode = VJ_PLAYBACK_MODE_SAMPLE;

        case VJ_PLAYBACK_MODE_SAMPLE:
            veejay_start_playing_sample(info, info->uc->sample_id);
            veejay_msg(VEEJAY_MSG_INFO, "Playing sample %d", info->uc->sample_id);
        break;
    }
}  

/*
 * Unit-speed PLAIN and normal-loop SAMPLE video are presented from the video
 * clock, not from the audio producer's ring-buffer write head.  Keep wrapping
 * deliberately free of audio-rate assumptions: the bounds are media frames
 * and the producer's master tick supplies the cadence.
 */
static int veejay_clocked_video_source_bounds(veejay_t *info,
                                               long long *min_frame,
                                               long long *max_frame)
{
    video_playback_setup *settings;

    if(!info->uc || !min_frame || !max_frame)
        return 0;

    settings = info->settings;
    if(info->uc->playback_mode == VJ_PLAYBACK_MODE_PLAIN) {
        *min_frame = atomic_load_long_long(&settings->min_frame_num);
        *max_frame = atomic_load_long_long(&settings->max_frame_num);
        return *max_frame >= *min_frame;
    }

    if(info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
        int start = 0;
        int end = 0;
        int loop = 0;
        int speed = 0;

        if(sample_get_short_info(info->uc->sample_id,
                                 &start,
                                 &end,
                                 &loop,
                                 &speed) != 0)
            return 0;

        *min_frame = start;
        *max_frame = end;
        return end >= start;
    }

    return 0;
}

static long long veejay_clocked_video_source_wrap(veejay_t *info,
                                                   long long frame)
{
    long long min_frame;
    long long max_frame;
    long long span;
    long long relative;

    if(!veejay_clocked_video_source_bounds(info, &min_frame, &max_frame))
        return frame;
    if(frame >= min_frame && frame <= max_frame)
        return frame;

    span = (max_frame - min_frame) + 1;
    if(span <= 0)
        return frame;

    relative = (frame - min_frame) % span;
    if(relative < 0)
        relative += span;

    return min_frame + relative;
}

static inline int veejay_video_source_is_clocked(veejay_t *info)
{
    video_playback_setup *settings;
    int start = 0;
    int end = 0;
    int loop = 0;
    int speed = 0;

    if(!info->uc)
        return 0;

    settings = info->settings;

    if(info->uc->playback_mode == VJ_PLAYBACK_MODE_PLAIN) {
        /* Keep non-unit speed and frame-dup/trick-play on the legacy transport
         * cursor until those modes get their own explicit video state. */
        if(atomic_load_int(&settings->current_playback_speed) != 1)
            return 0;
        if(atomic_load_int(&settings->audio_slice_len) > 1)
            return 0;
        return 1;
    }

    if(info->uc->playback_mode != VJ_PLAYBACK_MODE_SAMPLE)
        return 0;

    /* Sequence, transition and random-play state is tied to the legacy
     * transport cursor.  Preserve those semantics along with reverse,
     * ping-pong, random-loop, speed and frame-dup trick play. */
    if(info->seq && info->seq->active)
        return 0;
    if(settings->randplayer.mode != RANDMODE_INACTIVE)
        return 0;
    if(atomic_load_int(&settings->transition.active) &&
       atomic_load_int(&settings->transition.global_state))
        return 0;
    if(sample_get_short_info(info->uc->sample_id,
                             &start,
                             &end,
                             &loop,
                             &speed) != 0)
        return 0;
    if(end < start || loop != 1 || speed != 1 ||
    atomic_load_int(&settings->current_playback_speed) != 1)
        return 0;
    if(sample_get_framedup(info->uc->sample_id) > 1 ||
       atomic_load_int(&settings->audio_slice_len) > 1)
        return 0;

    return 1;
}

static double veejay_video_render_lead_base(double spvf)
{
    double lead;
    double max_lead;

    if(spvf <= 0.0)
        spvf = 1.0 / 25.0;

    lead = spvf * 0.25;
    max_lead = spvf * 0.50;

    if(lead < 0.002)
        lead = 0.002;
    if(lead > 0.010)
        lead = 0.010;
    if(lead > max_lead)
        lead = max_lead;

    return lead;
}

static void veejay_video_render_lead_update(double spvf,
                                            double work_s,
                                            double ready_margin_s,
                                            double *estimate_s,
                                            double *lead_s)
{
    double base_lead;
    double max_lead;
    double guard_s;
    double target_lead;

    if(!estimate_s || !lead_s)
        return;
    if(spvf <= 0.0)
        spvf = 1.0 / 25.0;

    base_lead = veejay_video_render_lead_base(spvf);
    max_lead = spvf * 0.50;
    guard_s = vj_clampd(spvf * 0.025, 0.0005, 0.0015);

    if(*estimate_s <= 0.0)
        *estimate_s = base_lead > guard_s ? base_lead - guard_s : base_lead;

    if(work_s > *estimate_s)
        *estimate_s = work_s;
    else if(work_s > 0.0)
        *estimate_s += (work_s - *estimate_s) * 0.02;

    target_lead = *estimate_s + guard_s;
    if(target_lead < base_lead)
        target_lead = base_lead;

    if(ready_margin_s < guard_s) {
        const double corrected_lead =
            *lead_s + (guard_s - ready_margin_s);
        if(target_lead < corrected_lead)
            target_lead = corrected_lead;
    }

    if(target_lead > max_lead)
        target_lead = max_lead;

    if(*lead_s <= 0.0 || target_lead > *lead_s)
        *lead_s = target_lead;
    else
        *lead_s += (target_lead - *lead_s) * 0.02;

    if(*lead_s < base_lead)
        *lead_s = base_lead;
    if(*lead_s > max_lead)
        *lead_s = max_lead;
}

#ifdef HAVE_JACK
static inline void vj_audio_wait_for_jack_space(
    int jack_frames_needed,
    video_playback_setup *settings
) {

    long min_busy_us = (long)atomic_load_long_long(&settings->clock_overshoot);

    while (vj_jack_get_ringbuffer_frames_free() < jack_frames_needed) {

        usleep_accurate(1500, settings);

        if (atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP) return;
    }

    struct timespec start, current;
    clock_gettime(CLOCK_MONOTONIC, &start);

    while (vj_jack_get_ringbuffer_frames_free() < jack_frames_needed) {
#if defined(__i386__) || defined(__x86_64__)
        __builtin_ia32_pause();
#elif defined(__arm__) || defined(__aarch64__)
        __asm__ volatile("yield");
#endif
        clock_gettime(CLOCK_MONOTONIC, &current);

        long elapsed_us = (current.tv_sec - start.tv_sec) * 1000000L +
                          (current.tv_nsec - start.tv_nsec) / 1000L;

        if (elapsed_us >= min_busy_us) break;

        if (atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP) break;
    }
}


static inline long vj_audio_required_jack_frames_for_client_chunk(int client_frames,
                                                                  long client_rate,
                                                                  long jack_rate)
{
    long required_jack;

    if(client_frames <= 0)
        return 0;

    required_jack = vj_jack_get_required_free_frames(client_frames);
    if(required_jack <= 0)
        required_jack = vj_jack_client_to_jack_frames(client_frames);
    if(required_jack <= 0 && client_rate > 0 && jack_rate > 0) {
        required_jack = (long)((((long long)client_frames * (long long)jack_rate) +
                                (long long)client_rate - 1LL) /
                               (long long)client_rate);
    }
    if(required_jack <= 0)
        required_jack = client_frames;

    return required_jack;
}

static inline int vj_audio_client_frames_that_fit_jack_free(int want_client_frames,
                                                            int free_jack_frames,
                                                            long client_rate,
                                                            long jack_rate)
{
    int lo;
    int hi;
    int best;

    if(want_client_frames <= 0 || free_jack_frames <= 0)
        return 0;

    lo = 1;
    hi = want_client_frames;
    best = 0;

    while(lo <= hi) {
        int mid = lo + ((hi - lo) >> 1);
        long required = vj_audio_required_jack_frames_for_client_chunk(mid,
                                                                       client_rate,
                                                                       jack_rate);
        if(required <= free_jack_frames) {
            best = mid;
            lo = mid + 1;
        }
        else {
            hi = mid - 1;
        }
    }

    return best;
}

static inline int vj_audio_external_tape_min_partial_client_frames(long client_rate)
{
    int frames;

    if(client_rate <= 0)
        return 128;

    /* About 5ms at the client rate.  This is small enough to avoid waiting
     * for a full video-frame audio block, but large enough to avoid turning
     * the producer into a tiny busy-write loop.
     */
    frames = (int)(client_rate / 200L);
    if(frames < 64)
        frames = 64;
    else if(frames > 512)
        frames = 512;

    return frames;
}

static inline int vj_audio_external_tape_max_chunk_client_frames(long client_rate,
                                                                 long jack_rate,
                                                                 int *period_out,
                                                                 int *target_jack_out)
{
    int period = vj_jack_get_period_size();
    long target_jack;
    long frames;
    int min_partial;

    if(period <= 0)
        period = 1024;

    target_jack = period / 2;
    if(target_jack < 256)
        target_jack = period > 64 ? (period - 64) : period;
    if(target_jack < 64)
        target_jack = 64;
    if(target_jack > 1024)
        target_jack = 1024;

    if(client_rate > 0 && jack_rate > 0)
        frames = (target_jack * client_rate) / jack_rate;
    else
        frames = target_jack;

    min_partial = vj_audio_external_tape_min_partial_client_frames(client_rate);
    if(frames < min_partial)
        frames = min_partial;
    if(frames < 64)
        frames = 64;
    if(frames > 1024)
        frames = 1024;

    if(period_out)
        *period_out = period;
    if(target_jack_out)
        *target_jack_out = (int)target_jack;

    return (int)frames;
}

typedef struct
{
    const char *policy;
    double block_s;
    double played_s;
    double queued_s;
    double queue_depth_s;
    double low_water_s;
    double target_s;
    double high_water_s;
    double sleep_s;
} vj_audio_producer_pace_budget_t;

static inline double vj_audio_clampd_local(double v, double lo, double hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline double vj_audio_producer_queue_pace_sleep_s(long client_rate,
                                                          long jack_rate,
                                                          int frames_written,
                                                          double queued_s,
                                                          video_playback_setup *settings,
                                                          vj_audio_producer_pace_budget_t *budget)
{
    double block_s;
    double low_water_s;
    double max_sleep_s;
    double played_now_s;
    double queue_depth_s;
    double sleep_s;

    (void)settings;

    if(budget)
        veejay_memset(budget, 0, sizeof(*budget));

    if(client_rate <= 0 || jack_rate <= 0 || frames_written <= 0 || queued_s <= 0.0)
        return 0.0005;

    block_s = (double)frames_written / (double)client_rate;
    if(block_s <= 0.0)
        return 0.0005;

    played_now_s = (double)vj_jack_get_played_frames() / (double)jack_rate;
    if(played_now_s <= 0.0)
        return 0.0005;

    queue_depth_s = queued_s - played_now_s;
    if(queue_depth_s <= 0.0)
        sleep_s = 0.0;
    else {
        low_water_s = block_s * VJ_AUDIO_PRODUCER_QUEUE_LOW_WATER_FRACTION;
        if(low_water_s < (VJ_AUDIO_PRODUCER_QUEUE_MIN_LOW_WATER_MS / 1000.0))
            low_water_s = VJ_AUDIO_PRODUCER_QUEUE_MIN_LOW_WATER_MS / 1000.0;
        if(low_water_s > (VJ_AUDIO_PRODUCER_QUEUE_MAX_LOW_WATER_MS / 1000.0))
            low_water_s = VJ_AUDIO_PRODUCER_QUEUE_MAX_LOW_WATER_MS / 1000.0;

        sleep_s = queue_depth_s - low_water_s;
        if(sleep_s <= 0.0)
            sleep_s = 0.0;
        else {
            max_sleep_s = block_s * VJ_AUDIO_PRODUCER_QUEUE_MAX_SLEEP_FRACTION;
            if(max_sleep_s > (VJ_AUDIO_PRODUCER_QUEUE_MAX_SLEEP_MS / 1000.0))
                max_sleep_s = VJ_AUDIO_PRODUCER_QUEUE_MAX_SLEEP_MS / 1000.0;
            if(max_sleep_s < 0.001)
                max_sleep_s = 0.001;

            if(sleep_s > max_sleep_s)
                sleep_s = max_sleep_s;
        }
    }

    if(budget) {
        budget->policy = "seekable-queue";
        budget->block_s = block_s;
        budget->played_s = played_now_s;
        budget->queued_s = queued_s;
        budget->queue_depth_s = queue_depth_s;
        budget->low_water_s = block_s * VJ_AUDIO_PRODUCER_QUEUE_LOW_WATER_FRACTION;
        budget->target_s = 0.0;
        budget->high_water_s = 0.0;
        budget->sleep_s = sleep_s;
    }

    return sleep_s;
}

static inline double vj_audio_producer_live_cadence_sleep_s(long client_rate,
                                                            long jack_rate,
                                                            int frames_written,
                                                            double queued_s,
                                                            video_playback_setup *settings,
                                                            vj_audio_producer_pace_budget_t *budget)
{
    double block_s;
    double played_now_s;
    double queue_depth_s;
    double low_water_s;
    double target_s;
    double high_water_s;
    double sleep_s;
    double min_sleep_s;
    double max_sleep_s;

    (void)settings;

    if(budget)
        veejay_memset(budget, 0, sizeof(*budget));

    if(client_rate <= 0 || jack_rate <= 0 || frames_written <= 0 || queued_s <= 0.0)
        return 0.0005;

    block_s = (double)frames_written / (double)client_rate;
    if(block_s <= 0.0)
        return 0.0005;

    played_now_s = (double)vj_jack_get_played_frames() / (double)jack_rate;
    if(played_now_s <= 0.0)
        return 0.0005;

    queue_depth_s = queued_s - played_now_s;

    low_water_s = block_s * VJ_AUDIO_PRODUCER_LIVE_LOW_WATER_FRACTION;
    target_s = block_s * VJ_AUDIO_PRODUCER_LIVE_TARGET_FRACTION;
    high_water_s = block_s * VJ_AUDIO_PRODUCER_LIVE_HIGH_WATER_FRACTION;

    min_sleep_s = VJ_AUDIO_PRODUCER_LIVE_MIN_SLEEP_MS / 1000.0;
    max_sleep_s = VJ_AUDIO_PRODUCER_LIVE_MAX_SLEEP_MS / 1000.0;

    if(queue_depth_s <= 0.0)
        sleep_s = block_s * VJ_AUDIO_PRODUCER_LIVE_UNDER_SLEEP_FRACTION;
    else if(queue_depth_s < low_water_s)
        sleep_s = block_s * VJ_AUDIO_PRODUCER_LIVE_UNDER_SLEEP_FRACTION;
    else if(queue_depth_s < target_s)
        sleep_s = block_s * 0.55;
    else if(queue_depth_s > high_water_s)
        sleep_s = block_s * VJ_AUDIO_PRODUCER_LIVE_HIGH_SLEEP_FRACTION;
    else
        sleep_s = block_s * VJ_AUDIO_PRODUCER_LIVE_STEADY_SLEEP_FRACTION;

    sleep_s = vj_audio_clampd_local(sleep_s, min_sleep_s, max_sleep_s);

    if(budget) {
        budget->policy = "external-live-cadence";
        budget->block_s = block_s;
        budget->played_s = played_now_s;
        budget->queued_s = queued_s;
        budget->queue_depth_s = queue_depth_s;
        budget->low_water_s = low_water_s;
        budget->target_s = target_s;
        budget->high_water_s = high_water_s;
        budget->sleep_s = sleep_s;
    }

    return sleep_s;
}

static inline double vj_audio_producer_pace_sleep_s(long client_rate,
                                                    long jack_rate,
                                                    int frames_written,
                                                    double queued_s,
                                                    int live_cadence,
                                                    video_playback_setup *settings,
                                                    vj_audio_producer_pace_budget_t *budget)
{
    if(live_cadence)
        return vj_audio_producer_live_cadence_sleep_s(client_rate,
                                                      jack_rate,
                                                      frames_written,
                                                      queued_s,
                                                      settings,
                                                      budget);

    return vj_audio_producer_queue_pace_sleep_s(client_rate,
                                                jack_rate,
                                                frames_written,
                                                queued_s,
                                                settings,
                                                budget);
}

#ifndef VJ_AUDIO_MONITOR_AUTO_FALLBACK_RATE
#define VJ_AUDIO_MONITOR_AUTO_FALLBACK_RATE 48000
#endif
#ifndef VJ_AUDIO_MONITOR_AUTO_FALLBACK_PERIOD
#define VJ_AUDIO_MONITOR_AUTO_FALLBACK_PERIOD 256
#endif
#ifndef VJ_AUDIO_MONITOR_AUTO_FALLBACK_FPS
#define VJ_AUDIO_MONITOR_AUTO_FALLBACK_FPS 25.0f
#endif
#ifndef VJ_AUDIO_MONITOR_AUTO_PERIODS
#define VJ_AUDIO_MONITOR_AUTO_PERIODS 2.0
#endif
#ifndef VJ_AUDIO_MONITOR_LATENCY_MAX_MS
#define VJ_AUDIO_MONITOR_LATENCY_MAX_MS 64
#endif

static inline float vj_audio_monitor_nominal_video_fps(veejay_t *info,
                                                       video_playback_setup *settings)
{
    editlist *el = NULL;

    if(info && info->dummy && info->dummy->fps > 0.0f)
        return vj_runtime_clamp_fps(info->dummy->fps);

    if(info)
        el = info->current_edit_list ? info->current_edit_list : info->edit_list;
    if(el && el->video_fps > 0.0)
        return vj_runtime_clamp_fps((float)el->video_fps);

    if(settings && settings->output_fps > 0.0f)
        return vj_runtime_clamp_fps(settings->output_fps);

    return VJ_AUDIO_MONITOR_AUTO_FALLBACK_FPS;
}

static inline int vj_audio_monitor_auto_latency_ms(veejay_t *info,
                                                   video_playback_setup *settings)
{
    int rate = vj_jack_get_rate();
    int period = vj_jack_get_period_size();
    float fps = vj_audio_monitor_nominal_video_fps(info, settings);
    int frame_ms;
    int ms;

    if(rate <= 0)
        rate = VJ_AUDIO_MONITOR_AUTO_FALLBACK_RATE;
    if(period <= 0)
        period = VJ_AUDIO_MONITOR_AUTO_FALLBACK_PERIOD;

    frame_ms = vj_clampi((int)((1000.0f / fps) + 0.5f),
                         1,
                         VJ_AUDIO_MONITOR_LATENCY_MAX_MS);

    ms = (int)(((double)period * VJ_AUDIO_MONITOR_AUTO_PERIODS * 1000.0 / (double)rate) + 0.5);
    return vj_clampi(ms, 0, frame_ms);
}

static inline int vj_audio_monitor_configured_latency_ms(video_playback_setup *settings)
{
    int ms = VJ_AUDIO_BEAT_MONITOR_LATENCY_DEFAULT_MS;

    if(settings)
        ms = vj_audio_beat_get_monitor_latency_ms(&settings->audio_beat);

    return ms < 0 ? -1 : vj_clampi(ms, 0, VJ_AUDIO_MONITOR_LATENCY_MAX_MS);
}

static inline int vj_audio_monitor_passthrough_heard_latency_ms(veejay_t *info,
                                                                  video_playback_setup *settings)
{
    int ms = vj_audio_monitor_configured_latency_ms(settings);

    if(ms >= 0)
        return ms;

    return vj_audio_monitor_auto_latency_ms(info, settings);
}

static inline int vj_audio_uses_external_audio_playback_source(
    video_playback_setup *settings,
    int audio_source,
    int sync_mode,
    int sync_enabled
);

static inline int vj_audio_monitor_direct_heard_latency_ms(veejay_t *info,
                                                           video_playback_setup *settings,
                                                           int audio_source,
                                                           int sync_mode,
                                                           int sync_enabled)
{
    if(!vj_audio_uses_external_audio_playback_source(settings,
                                                     audio_source,
                                                     sync_mode,
                                                     sync_enabled))
        return -1;

    if(sync_mode != VJ_AUDIO_SYNC_MODE_MONITOR)
        return -1;

    if(atomic_load_int(&settings->audio_sync.source) != VJ_AUDIO_SYNC_SOURCE_JACK)
        return -1;

    {
        int configured_ms = vj_audio_monitor_configured_latency_ms(settings);
        if(configured_ms >= 0)
            return configured_ms;
    }

    return vj_jack_get_input_passthrough() ?
           vj_audio_monitor_passthrough_heard_latency_ms(info, settings) : 0;
}

static inline int vj_audio_uses_external_audio_playback_source(
    video_playback_setup *settings,
    int audio_source,
    int sync_mode,
    int sync_enabled
) {
    int source;

    if(!settings || !sync_enabled)
        return 0;

    if(sync_mode == VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW)
        return 0;

    if(!vj_audio_sync_mode_uses_external_playback(sync_mode))
        return 0;

    source = atomic_load_int(&settings->audio_sync.source);
    if(source != VJ_AUDIO_SYNC_SOURCE_JACK &&
       source != VJ_AUDIO_SYNC_SOURCE_WAV_FILE)
        return 0;

    return audio_source != VJ_RECORD_AUDIO_SOURCE_SILENCE;
}

static int vj_tempo_bridge_reverse_should_reanchor(
    video_playback_setup *settings,
    double diff,
    double spvf,
    double skip_tolerance,
    long long now_ms,
    long long last_ms,
    double *threshold_out
) {
    double threshold_s;
    int sync_mode;

    if(threshold_out)
        *threshold_out = 0.0;

    if(!settings || spvf <= 0.0 || diff <= 0.0)
        return 0;

    if(atomic_load_int(&settings->current_playback_speed) >= 0)
        return 0;

    sync_mode = atomic_load_int(&settings->audio_sync.mode);
    if(sync_mode != VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE)
        return 0;

    if(!vj_audio_sync_is_enabled(&settings->audio_sync))
        return 0;

    if(!vj_audio_uses_external_audio_playback_source(
           settings,
           atomic_load_int(&settings->record_audio_source),
           sync_mode,
           1))
        return 0;

    threshold_s = spvf * VJ_TEMPO_BRIDGE_REVERSE_REANCHOR_MIN_BLOCKS;

    if(threshold_s < skip_tolerance)
        threshold_s = skip_tolerance;

    if(threshold_s < (VJ_TEMPO_BRIDGE_REVERSE_REANCHOR_JITTER_FLOOR_MS * 0.001))
        threshold_s = VJ_TEMPO_BRIDGE_REVERSE_REANCHOR_JITTER_FLOOR_MS * 0.001;

    if(threshold_out)
        *threshold_out = threshold_s;

    if(diff <= threshold_s)
        return 0;

    if(last_ms > 0 &&
       (now_ms - last_ms) < VJ_TEMPO_BRIDGE_REVERSE_REANCHOR_COOLDOWN_MS)
        return 0;

    return 1;
}

static inline int vj_audio_external_jack_transport_is_neutral(
    int speed,
    double runtime_rate,
    int sfd
) {
    if(speed != 1)
        return 0;

    if(sfd > 1)
        return 0;

    return (runtime_rate >= 0.995 && runtime_rate <= 1.005);
}

static inline int vj_audio_pacing_effective_sfd(veejay_t *info)
{
    video_playback_setup *settings;
    int sfd = veejay_track_align_current_sfd(info);
    int settings_sfd = 1;
    int info_sfd = 1;
    int slice_len = 1;

    settings = info->settings;

    if(settings->sfd > 0)
        settings_sfd = settings->sfd;
    if(info->sfd > 0)
        info_sfd = info->sfd;

    slice_len = atomic_load_int(&settings->audio_slice_len);
    if(slice_len <= 0)
        slice_len = 1;

    if(settings_sfd > sfd)
        sfd = settings_sfd;
    if(info_sfd > sfd)
        sfd = info_sfd;
    if(slice_len > sfd)
        sfd = slice_len;

    if(sfd <= 0)
        sfd = 1;

    return sfd;
}

static inline int vj_audio_should_pace_direct_jack_monitor(
    video_playback_setup *settings,
    int audio_source,
    int sync_mode,
    int sync_enabled,
    int speed,
    double runtime_rate,
    int sfd,
    int *external_tape_source
) {
    int external_monitor = 0;
    int neutral = 0;
    int mute = 1;
    int external_tape = 0;

    if(external_tape_source)
        *external_tape_source = 0;

    if(!settings)
        return 0;

    external_monitor = vj_audio_uses_external_audio_playback_source(
        settings, audio_source, sync_mode, sync_enabled
    );

    neutral = vj_audio_external_jack_transport_is_neutral(
        speed, runtime_rate, sfd
    );

    mute = atomic_load_int(&settings->audio_mute);

    external_tape = external_monitor && !mute &&
        vj_audio_sync_mode_uses_transport_driven_playback(sync_mode) &&
        (sync_mode == VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE ||
         sync_mode == VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY ||
         !neutral);

    if(external_tape_source)
        *external_tape_source = external_tape;

    return 0;
}

static inline double vj_audio_pace_direct_jack_monitor_block(
    video_playback_setup *settings,
    int client_frames,
    long client_rate,
    long jack_rate,
    unsigned long long *next_hw_frame,
    int *pace_active,
    unsigned long long *hw_before,
    unsigned long long *hw_target,
    unsigned long long *hw_after,
    int *waits
) {
    double start_s;
    unsigned long long now_hw;
    unsigned long long need_hw;
    unsigned long long target;
    int local_waits = 0;

    if(hw_before) *hw_before = 0;
    if(hw_target) *hw_target = 0;
    if(hw_after) *hw_after = 0;
    if(waits) *waits = 0;

    if(!settings || client_frames <= 0 || client_rate <= 0 || jack_rate <= 0 ||
       !next_hw_frame || !pace_active)
        return 0.0;

    now_hw = (unsigned long long)vj_jack_get_played_frames();
    need_hw = (((unsigned long long)client_frames * (unsigned long long)jack_rate) +
               (unsigned long long)client_rate - 1ULL) /
              (unsigned long long)client_rate;
    if(need_hw < 1ULL)
        need_hw = 1ULL;

    if(!(*pace_active) || *next_hw_frame == 0ULL ||
       now_hw > (*next_hw_frame + (need_hw * 4ULL)))
    {
        target = now_hw + need_hw;
        *pace_active = 1;
    }
    else {
        target = *next_hw_frame + need_hw;
        if(target <= now_hw)
            target = now_hw + need_hw;
    }

    *next_hw_frame = target;
    if(hw_before) *hw_before = now_hw;
    if(hw_target) *hw_target = target;

    start_s = monotonic_now_s();
    while(atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {
        unsigned long long cur = (unsigned long long)vj_jack_get_played_frames();
        if(cur >= target)
            break;

        unsigned long long remain = target - cur;
        long sleep_us = (long)((remain * 1000000ULL) / (unsigned long long)jack_rate);
        if(sleep_us < 100)
            sleep_us = 100;
        else if(sleep_us > 2000)
            sleep_us = 2000;

        local_waits++;
        usleep_accurate(sleep_us, settings);
    }

    now_hw = (unsigned long long)vj_jack_get_played_frames();
    if(hw_after) *hw_after = now_hw;
    if(waits) *waits = local_waits;

    return (monotonic_now_s() - start_s) * 1000.0;
}
 
#endif

#ifdef HAVE_JACK
typedef struct
{
    double rate_mul;
    int snap_frames;
    int locked;
    int confidence;
    int offset_ms;
} veejay_track_align_adjustment_t;
static int veejay_track_align_get_adjustment(veejay_t *info,
                                             double media_fps,
                                             veejay_track_align_adjustment_t *adj)
{
    static long last_snap_ms = 0;
    static int last_pm = -9999;
    static int last_id = -9999;
    static int last_reacquire_seq = -9999;
    static int wav_plain_lock_applied = 0;
    static long long wav_plain_last_frame = -1;

    video_playback_setup *settings;
    vj_audio_sync_snapshot_t snap;
    int mode;
    int pm;
    int id;

    if(adj) {
        adj->rate_mul = 1.0;
        adj->snap_frames = 0;
        adj->locked = 0;
        adj->confidence = 0;
        adj->offset_ms = 0;
    }

    if(!adj)
        return 0;

    if(media_fps <= 0.0)
        media_fps = 25.0;

    settings = info->settings;
    mode = atomic_load_int(&settings->audio_sync.mode);
    if(mode != VJ_AUDIO_SYNC_MODE_TRACK_ALIGN)
        return 0;
    if(!vj_audio_sync_is_enabled(&settings->audio_sync))
        return 0;
    if(atomic_load_int(&settings->current_playback_speed) < 0)
        return 0;
    if(!vj_audio_sync_get_snapshot(&settings->audio_sync, &snap))
        return 0;

    pm = info->uc ? info->uc->playback_mode : -1;
    id = info->uc ? info->uc->sample_id : -1;
    {
        int reacquire_seq = atomic_load_int(&settings->track_align_reacquire_seq);
        if(pm != last_pm || id != last_id || reacquire_seq != last_reacquire_seq) {
            last_pm = pm;
            last_id = id;
            last_reacquire_seq = reacquire_seq;
            last_snap_ms = 0;
            wav_plain_lock_applied = 0;
            wav_plain_last_frame = -1;
        }
    }

    adj->locked = snap.track_align_locked ? 1 : 0;
    adj->confidence = snap.track_align_confidence_pct;
    adj->offset_ms = snap.track_align_offset_ms;

    if(pm == VJ_PLAYBACK_MODE_PLAIN &&
       snap.source == VJ_AUDIO_SYNC_SOURCE_WAV_FILE)
    {
        int cached_delta = 0;
        int cached_conf = 0;

        if(vj_audio_sync_wav_plain_lock_get(&settings->audio_sync,
                                            &cached_delta,
                                            &cached_conf))
        {
            long long cur = atomic_load_long_long(&settings->current_frame_num);
            long long min_frame = atomic_load_long_long(&settings->min_frame_num);
            int start_window_frames =
                (int)((media_fps * (double)VJ_WAV_PLAIN_LOCK_START_WINDOW_MS / 1000.0) + 0.5);

            if(start_window_frames < 2)
                start_window_frames = 2;

            if(wav_plain_last_frame >= 0 && cur < wav_plain_last_frame)
                wav_plain_lock_applied = 0;
            wav_plain_last_frame = cur;

            if(!wav_plain_lock_applied &&
               cur >= min_frame &&
               cur <= (min_frame + start_window_frames))
            {
                vj_audio_sync_wav_restart(&settings->audio_sync);

                adj->snap_frames = cached_delta;
                adj->confidence = cached_conf;
                adj->locked = 1;
                adj->offset_ms = 0;

                wav_plain_lock_applied = 1;
                last_snap_ms = (long)(monotonic_now_s() * 1000.0);

                veejay_msg(VEEJAY_MSG_INFO,
                           "[TRACK-ALIGN][WAV] applying cached PLAIN lock %+dfr conf=%d%% at replay-start frame=%lld",
                           cached_delta,
                           cached_conf,
                           cur);
                return 1;
            }
        }
    }


    {
        int snap_delta = 0;
        int snap_conf = 0;
        if(vj_audio_sync_track_align_consume_snap(&settings->audio_sync,
                                                  &snap_delta,
                                                  &snap_conf))
        {
            long now_ms = (long)(monotonic_now_s() * 1000.0);
            {
                int tiny_servo = ((snap_delta == 1 || snap_delta == -1) &&
                                  snap_conf >= VJ_TRACK_ALIGN_SNAP_CONSUME_SERVO_MIN_CONF);
                long required_cooldown = tiny_servo ?
                                         VJ_TRACK_ALIGN_SNAP_CONSUME_SERVO_COOLDOWN_MS :
                                         VJ_TRACK_ALIGN_SNAP_CONSUME_COOLDOWN_MS;

                if(snap_conf >= VJ_TRACK_ALIGN_SNAP_CONSUME_MIN_CONF &&
                   ((snap_delta <= -2 || snap_delta >= 2) || tiny_servo) &&
                   (last_snap_ms == 0 ||
                    snap_delta >= 0 ||
                    tiny_servo ||
                    fabs((double)snap_delta * 1000.0 / media_fps) >= VJ_TRACK_ALIGN_SETTLED_BACKWARD_SNAP_BLOCK_MS) &&
                   (last_snap_ms == 0 ||
                    (now_ms - last_snap_ms) >= required_cooldown))
                {
                    int original_delta = snap_delta;
                    int wav_plain_lock =
                        (pm == VJ_PLAYBACK_MODE_PLAIN &&
                         snap.source == VJ_AUDIO_SYNC_SOURCE_WAV_FILE &&
                         snap_conf >= VJ_WAV_PLAIN_LOCK_MIN_CONF);

                    if(wav_plain_lock) {
                        vj_audio_sync_wav_plain_lock_store(&settings->audio_sync,
                                                           original_delta,
                                                           snap_conf);
                        snap_delta = original_delta;
                    }
                    else {
                        int max_frames = (int)(media_fps * 8.0 + 0.5);
                        if(max_frames < 2)
                            max_frames = 2;
                        if(snap_delta > max_frames)
                            snap_delta = max_frames;
                        else if(snap_delta < -max_frames)
                            snap_delta = -max_frames;
                    }

                    {
                        int bound_sample_id = 0;
                        int bound_source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
                        int bound_profile = 0;
                        int bound_mode = veejay_audio_sync_current_sample_profile_mode(info,
                                                                                       &bound_sample_id,
                                                                                       &bound_source,
                                                                                       &bound_profile);
                        if(bound_source == SAMPLE_AUDIO_SYNC_SOURCE_WAV &&
                           bound_mode == SAMPLE_AUDIO_SYNC_TRACK_ALIGN && bound_sample_id > 0) {
                            long cur = (long)atomic_load_long_long(&settings->current_frame_num);
                            sample_set_audio_sync_lock(bound_sample_id, original_delta, snap_conf);
                            veejay_audio_sync_activate_sample_profile(info, bound_sample_id, cur, 1);
                            last_snap_ms = now_ms;
                            veejay_msg(VEEJAY_MSG_INFO,
                                       "[TRACK-ALIGN][PROFILE] learned WAV slot %d correction %+dfr conf=%d%% for sample %d; video remains master",
                                       bound_profile,
                                       original_delta,
                                       snap_conf,
                                       bound_sample_id);
                            return 0;
                        }
                    }

                    adj->snap_frames = snap_delta;
                    adj->confidence = snap_conf;

                    if(!tiny_servo)
                        veejay_track_align_arm_audio_guard(settings,
                                                           now_ms,
                                                           snap_delta,
                                                           media_fps,
                                                           wav_plain_lock ?
                                                               "wav-plain-lock" :
                                                               "snap-consume");
                    last_snap_ms = now_ms;
                    return 1;
                }
            }
        }
    }

    adj->rate_mul = 1.0;
    return 0;
}
#endif

void *veejay_audio_producer_thread(void *arg)
{
    veejay_t *info = (veejay_t *)arg;
    video_playback_setup *settings = info->settings;
    editlist *el = info->current_edit_list ? info->current_edit_list : info->edit_list;
    veejay_sample_audio_diag_t sample_diag;
    int BPS = 4;
    int media_audio = 0;
    int embedded_media_audio = 0;

    memset(&sample_diag, 0, sizeof(sample_diag));

#ifdef HAVE_JACK
    const int playback_enabled =
        (info->audio == AUDIO_PLAY) &&
        !atomic_load_int(&settings->audio_threads_disabled);

    if(playback_enabled) {
        media_audio = vj_perform_init_audio(info,0) &&
                      vj_perform_init_audio(info,1);
        el = info->current_edit_list ? info->current_edit_list : info->edit_list;
    }
#else
    media_audio = (el && el->has_audio &&
                   vj_perform_init_audio(info,0) &&
                   vj_perform_init_audio(info,1) &&
                   info->audio == AUDIO_PLAY);
#endif

    if(el) {
        embedded_media_audio = (el->has_audio && el->audio_bps > 0);
        if(el->audio_bps > 0)
            BPS = el->audio_bps;
    }

#ifdef HAVE_JACK
    int has_audio = playback_enabled && media_audio;
#else
    int has_audio = media_audio;
#endif
#ifndef HAVE_JACK
	has_audio = 0;
#endif

#ifdef HAVE_JACK
    if(has_audio) {
        vj_audio_setup_rt_thread(settings);
    } else
#endif
    {
        atomic_store_long_long(&settings->clock_overshoot, 30000);
        atomic_store_double(&settings->pause_cost_ns, 10.0);
    }

#ifdef HAVE_JACK
    const long CLIENT_RATE = vj_jack_get_client_samplerate();
    const long JACK_RATE   = vj_jack_get_rate();
#else
    const long CLIENT_RATE = el->audio_rate;
#endif

#ifdef HAVE_JACK
    if(has_audio)
        vj_perform_record_output_audio_tap_configure(info, BPS, (int)CLIENT_RATE);
#endif

    double anchor_s = 0;
    double audio_frame_accum = 0.0;
    double slow_video_phase = 0.0;
    int last_dynamic_slow = 0;
    unsigned long long loop_count = 0;
    const int MAX_CLIENT_FRAMES = (int)(((double)CLIENT_RATE / VJ_DYNAMIC_ALLOC_MIN_FPS) + 4096.0);

    uint8_t *audio_chunk = NULL;
    uint8_t *silenced    = NULL;
#ifdef HAVE_JACK
    uint8_t *external_tape_pending = NULL;
    int external_tape_pending_frames = 0;
    int external_tape_pending_capacity = 0;
#endif

	if( has_audio ) {
		size_t audio_buf_len = MAX_CLIENT_FRAMES * BPS * sizeof(uint8_t);
		audio_chunk = (uint8_t*) vj_calloc(audio_buf_len);
    	if(!audio_chunk) {
			goto AUDIO_PRODUCER_THREAD_EXIT;
		}
		silenced    = (uint8_t*) vj_calloc(audio_buf_len);
		if(!silenced) {
			free(audio_chunk);
			goto AUDIO_PRODUCER_THREAD_EXIT;
		}
#ifdef HAVE_JACK
        external_tape_pending_capacity = MAX_CLIENT_FRAMES * 4;
        if(external_tape_pending_capacity < MAX_CLIENT_FRAMES)
            external_tape_pending_capacity = MAX_CLIENT_FRAMES;
        size_t external_tape_pending_len = (size_t)external_tape_pending_capacity * (size_t)BPS;
        external_tape_pending = (uint8_t*) vj_calloc(external_tape_pending_len);
        if(!external_tape_pending) {
            free(audio_chunk);
            free(silenced);
            goto AUDIO_PRODUCER_THREAD_EXIT;
        }
#endif
		mlock(audio_chunk,audio_buf_len);
		mlock(silenced,audio_buf_len);
#ifdef HAVE_JACK
        mlock(external_tape_pending, external_tape_pending_len);
#endif
	}

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &mask, NULL);

    atomic_store_int(&info->audio_running, 1);
    atomic_store_long_long(&settings->current_frame_num, -1);

#ifdef HAVE_JACK
    if (has_audio) {
        /* the producer treats an anchor <= 0 as "not set yet": wait briefly for
           JACK to report played frames, and never publish 0 */
        const double jack_rate = (JACK_RATE > 0) ? (double) JACK_RATE : 48000.0;
        for (int w = 0; w < 500 && vj_jack_get_played_frames() == 0 &&
                        atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP; w++) {
            const struct timespec poll_wait = { 0, 1000000L };
            nanosleep(&poll_wait, NULL);
        }
        anchor_s = (double) vj_jack_get_played_frames() / jack_rate;
        if (anchor_s <= 0.0)
            anchor_s = 1.0 / jack_rate;

        vj_runtime_publish_audio_clocks(settings, anchor_s, anchor_s);
        atomic_store_double(&settings->audio_start_offset, anchor_s);
        atomic_store_double(&settings->fps_epoch_s, anchor_s);
        atomic_store_long_long(&settings->fps_epoch_frame, 0);

        veejay_msg(VEEJAY_MSG_INFO, "[AUDIO] Audio anchor established at %fs", anchor_s);
        atomic_store_long_long(&settings->current_frame_num, 0);
    } else {
#endif    
		anchor_s = monotonic_now_s();
        atomic_store_double(&settings->audio_start_offset, anchor_s);
        vj_runtime_publish_audio_clocks(settings, anchor_s, anchor_s);
        atomic_store_double(&settings->fps_epoch_s, anchor_s);
        atomic_store_long_long(&settings->fps_epoch_frame, 0);
        atomic_store_long_long(&settings->current_frame_num, 0);

        veejay_msg(VEEJAY_MSG_INFO, "[AUDIO] Monotonic clock anchor established at %fs", anchor_s);

#ifdef HAVE_JACK
    }
#endif

	if (loop_count == 0) {
		atomic_store_int(&settings->first_audio_frame_ready, 1);
		veejay_msg(VEEJAY_MSG_INFO, has_audio
			? "[AUDIO] First audio frame queued, starting video"
			: "[AUDIO] Monotonic clock initialized, starting video");
	}

    while (atomic_load_int(&info->audio_running) &&
           atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP)
    {
        const uint64_t diag_audio_iteration_start_ns = vj_perf_now_ns();

#ifdef HAVE_JACK
        if (has_audio) {
            double media_fps = (el != NULL && el->video_fps > 0.0) ? (double)el->video_fps : 25.0;
            double runtime_rate = atomic_load_double(&settings->runtime_playback_rate);
            if (runtime_rate <= 0.0) {
                double fps = settings->output_fps;
                runtime_rate = (fps > 0.0) ? (fps / media_fps) : 1.0;
            }
            if (runtime_rate < 0.01)
                runtime_rate = 0.01;
            else if (runtime_rate > 16.0)
                runtime_rate = 16.0;

            const int dynamic_slow = (runtime_rate < 0.9995);
            double spvf = dynamic_slow ? (1.0 / media_fps) : settings->spvf;
            if (dynamic_slow != last_dynamic_slow) {
                audio_frame_accum = 0.0;
                slow_video_phase = 0.0;
                last_dynamic_slow = dynamic_slow;
            }
            audio_frame_accum += spvf * (double)CLIENT_RATE;
            int needed = (int)audio_frame_accum;
            if (needed < 1) needed = 1;
            if (needed > MAX_CLIENT_FRAMES) needed = MAX_CLIENT_FRAMES;
            audio_frame_accum -= (double)needed;
            if (audio_frame_accum < 0.0) audio_frame_accum = 0.0;
            long long media_frame = atomic_load_long_long(&settings->current_frame_num); 
            const int speed = atomic_load_int(&settings->current_playback_speed);
			int decoded;
            double audio_loop_start_s = monotonic_now_s();
            double master_before_s = atomic_load_double(&settings->audio_master_s);
            double queued_before_s = atomic_load_double(&settings->audio_queued_s);
            double played_before_s = (double)vj_jack_get_played_frames() / (double)JACK_RATE;
            if(queued_before_s <= 0.0)
                queued_before_s = master_before_s;
            if(played_before_s > 0.0) {
                if(queued_before_s < played_before_s)
                    queued_before_s = played_before_s;
                vj_runtime_publish_audio_clocks(settings, played_before_s, queued_before_s);
                master_before_s = played_before_s;
            }
            int audio_source_dbg = atomic_load_int(&settings->record_audio_source);
            int audio_sync_mode_dbg = atomic_load_int(&settings->audio_sync.mode);
            int audio_sync_enabled_dbg = vj_audio_sync_is_enabled(&settings->audio_sync);
            int external_tape_source_dbg = 0;
            int sfd_dbg = vj_audio_pacing_effective_sfd(info);

            const int external_tape_neutral_dbg =
                vj_audio_external_jack_transport_is_neutral(
                    speed,
                    runtime_rate,
                    sfd_dbg
                );
            int external_monitor_audio =
                vj_audio_uses_external_audio_playback_source(
                    settings,
                    audio_source_dbg,
                    audio_sync_mode_dbg,
                    audio_sync_enabled_dbg
                );
            external_tape_source_dbg =
                external_monitor_audio &&
                vj_audio_sync_mode_uses_transport_driven_playback(audio_sync_mode_dbg) &&
                (audio_sync_mode_dbg == VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE ||
                 audio_sync_mode_dbg == VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY ||
                 !external_tape_neutral_dbg);
            int external_live_source_dbg =
                external_monitor_audio && !external_tape_source_dbg;
				if(vj_jack_xrun_flag()) {
			
					atomic_add_fetch_old_int(&settings->xruns, 1);
					
					double played_hw = (double) vj_jack_get_played_frames() / (double)JACK_RATE;
					double master = atomic_load_double(&settings->audio_master_s);
					double queued = atomic_load_double(&settings->audio_queued_s);

					double delta = played_hw - master;
					double half_frame_s = 0.5 * spvf;
					if (delta > half_frame_s) {
						vj_runtime_publish_audio_clocks(settings, played_hw, queued > played_hw ? queued : played_hw);
					}
				}

			int tx_active = atomic_load_int(&settings->transition.active) && atomic_load_int(&settings->transition.global_state);
			int stream_playback = (info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG);
			int decode_retries = 0;
			const uint64_t diag_audio_decode_start_ns = vj_perf_now_ns();

			veejay_audio_sync_route_tick(info);

			if(has_audio && !stream_playback && tx_active &&
			   settings->transition.next_type == VJ_PLAYBACK_MODE_SAMPLE &&
			   embedded_media_audio && !external_monitor_audio) {
				const int target_id = settings->transition.next_id;
				const int manual =
					atomic_load_int(&settings->manual_transition);
				const int manual_locked =
					manual ?
					vj_perform_manual_transition_audio_begin(
						info, target_id) : 0;

				if(manual && !manual_locked) {
					decoded = vj_perform_queue_audio_chunk_ext(
						info, needed, media_frame, 0, audio_chunk);
				}
				else {
					const long long b_frame =
						manual ?
						vj_perform_take_manual_transition_audio_frame(
							info, target_id) :
						vj_calc_next_subframe(info, target_id);
					const long long start =
						atomic_load_long_long(&settings->transition.start);
					const long long end =
						atomic_load_long_long(&settings->transition.end);

					decoded = b_frame >= 0 ?
						vj_perform_queue_audio_chunk_crossfade(
							info, needed, media_frame, b_frame,
							audio_chunk, target_id, start, end) :
						vj_perform_queue_audio_chunk_ext(
							info, needed, media_frame, 0, audio_chunk);

					if(manual_locked)
						vj_perform_manual_transition_audio_end(info);
				}
			}
			else if(has_audio) {
				decoded = vj_perform_queue_audio_chunk_ext(info, needed, media_frame, 0, audio_chunk);
				
				if (decoded <= 0) { 
					long sleep_us = 100;

					while (decoded <= 0) {
	                        if(atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP)
	                            break;
	                        if(decode_retries >= 8)
	                            break;
	                        decode_retries++;
						usleep_accurate(sleep_us, settings);
						decoded = vj_perform_queue_audio_chunk_ext(info, needed, media_frame, 0, audio_chunk);
						sleep_us = sleep_us < 2000 ? sleep_us * 2 : 2000;
					}

                    if(decoded <= 0) {
                        veejay_memset(audio_chunk, 0, (size_t)needed * (size_t)BPS);
                        decoded = needed;
                    }
				}
			}
            else {
#ifdef HAVE_JACK
                vj_jack_set_input_passthrough(0);
#endif
                veejay_memset(audio_chunk, 0, (size_t)needed * (size_t)BPS);
                decoded = needed;
            }

            const uint64_t diag_audio_decode_end_ns = vj_perf_now_ns();
            vj_perf_record((vj_perf_context*)info->perf,
                           VJ_PERF_STAGE_AUDIO_DECODE,
                           diag_audio_decode_start_ns,
                           diag_audio_decode_end_ns);

            if(el && el->audio_bits == 16 && decoded > 0 &&
               BPS >= 2 && (BPS & 1) == 0) {
                vj_ndi_sender *ndi_sender = veejay_ndi_sender_acquire(info);
                if(ndi_sender)
                    vj_ndi_sender_send_audio_format(ndi_sender, audio_chunk, decoded,
                                                    (int)CLIENT_RATE, BPS / 2);
                veejay_ndi_sender_release(ndi_sender);
            }

            const uint64_t diag_audio_write_start_ns = vj_perf_now_ns();
            int frames_written = 0;
            int write_pos = 0;
            int remaining = decoded;
            int write_iters = 0;
            int write_waits = 0;
            int write_zero = 0;
            int write_short = 0;
            int write_split = 0;
            int write_tape_space_waits = 0;
            int write_tape_deferred = 0;
            int write_tape_pending_in = 0;
            int write_tape_pending_out = 0;
            int write_tape_pending_drop = 0;
            int write_wait_target_jack = 0;
            int write_tape_chunk_cap = 0;
            int write_tape_period = 0;
            int write_tape_target_jack = 0;
            int free_first = -1;
            int free_last = -1;
            int free_min = 0x7fffffff;
            int free_max = -1;

            const int external_tape_pending_allowed = 0;

            if(external_tape_source_dbg && external_tape_neutral_dbg &&
               external_tape_pending_frames > 0) {
                write_tape_pending_drop = external_tape_pending_frames;
                atomic_add_fetch_old_long_long(&settings->audio_osd.prod_pending_drop_frames,
                                               external_tape_pending_frames);
                external_tape_pending_frames = 0;
            }

            if(external_tape_pending_allowed &&
               external_tape_pending && external_tape_pending_capacity > 0) {

                write_tape_pending_in = external_tape_pending_frames;

                if(decoded > 0) {
                    int append_off = 0;
                    int append_frames = decoded;
                    int total = external_tape_pending_frames + decoded;

                    if(total > external_tape_pending_capacity) {
                        int drop = total - external_tape_pending_capacity;
                        write_tape_pending_drop = drop;

                        if(drop >= external_tape_pending_frames) {
                            int drop_from_current = drop - external_tape_pending_frames;
                            external_tape_pending_frames = 0;
                            if(drop_from_current > append_frames)
                                drop_from_current = append_frames;
                            append_off = drop_from_current;
                            append_frames -= drop_from_current;
                        }
                        else if(drop > 0) {
                            int keep = external_tape_pending_frames - drop;
                            memmove(external_tape_pending,
                                    external_tape_pending + ((size_t)drop * (size_t)BPS),
                                    (size_t)keep * (size_t)BPS);
                            external_tape_pending_frames = keep;
                        }
                    }

                    if(append_frames > 0) {
                        memcpy(external_tape_pending + ((size_t)external_tape_pending_frames * (size_t)BPS),
                               audio_chunk + ((size_t)append_off * (size_t)BPS),
                               (size_t)append_frames * (size_t)BPS);
                        external_tape_pending_frames += append_frames;
                    }
                }

                while (external_tape_pending_frames > 0 &&
                       atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP)
                {
                    int chunk = external_tape_pending_frames;
                    int cap_period = 0;
                    int cap_target_jack = 0;
                    int cap = vj_audio_external_tape_max_chunk_client_frames(CLIENT_RATE,
                                                                             JACK_RATE,
                                                                             &cap_period,
                                                                             &cap_target_jack);
                    if(cap > 0) {
                        if(write_tape_chunk_cap <= 0 || cap < write_tape_chunk_cap)
                            write_tape_chunk_cap = cap;
                        write_tape_period = cap_period;
                        write_tape_target_jack = cap_target_jack;
                        if(chunk > cap) {
                            chunk = cap;
                            write_split++;
                        }
                    }

                    if(chunk < 1)
                        chunk = 1;

                    long required_jack = vj_audio_required_jack_frames_for_client_chunk(chunk,
                                                                                       CLIENT_RATE,
                                                                                       JACK_RATE);
                    int free_jack = vj_jack_get_ringbuffer_frames_free();

                    if(free_first < 0)
                        free_first = free_jack;
                    free_last = free_jack;
                    if(free_jack < free_min)
                        free_min = free_jack;
                    if(free_jack > free_max)
                        free_max = free_jack;

                    if(free_jack < required_jack) {
                        int partial = vj_audio_client_frames_that_fit_jack_free(chunk,
                                                                                free_jack,
                                                                                CLIENT_RATE,
                                                                                JACK_RATE);
                        int min_partial = vj_audio_external_tape_min_partial_client_frames(CLIENT_RATE);

                        if(partial >= min_partial) {
                            chunk = partial;
                            required_jack = vj_audio_required_jack_frames_for_client_chunk(chunk,
                                                                                           CLIENT_RATE,
                                                                                           JACK_RATE);
                            write_split++;
                        }
                        else {
                            int wait_client = external_tape_pending_frames < min_partial ? external_tape_pending_frames : min_partial;
                            long wait_jack = vj_audio_required_jack_frames_for_client_chunk(wait_client,
                                                                                           CLIENT_RATE,
                                                                                           JACK_RATE);
                            if(wait_jack <= 0)
                                wait_jack = required_jack;
                            if(wait_jack > required_jack)
                                wait_jack = required_jack;
                            write_wait_target_jack = (int)wait_jack;
                            write_tape_deferred++;
                            break;
                        }
                    }

                    write_iters++;
                    int written = vj_perform_play_audio(info, settings,
                                                        external_tape_pending,
                                                        chunk * BPS,
                                                        silenced);
                    if(written <= 0) {
                        write_zero++;
                        write_tape_deferred++;
                        break;
                    }

                    if(written > chunk)
                        written = chunk;
                    if(written < chunk)
                        write_short++;

                    if(written < external_tape_pending_frames) {
                        memmove(external_tape_pending,
                                external_tape_pending + ((size_t)written * (size_t)BPS),
                                (size_t)(external_tape_pending_frames - written) * (size_t)BPS);
                    }
                    external_tape_pending_frames -= written;
                    frames_written += written;
                }

                remaining = external_tape_pending_frames;
                write_tape_pending_out = external_tape_pending_frames;

                if(frames_written <= 0 && external_tape_pending_frames > 0)
                    usleep_accurate(500, settings);
            }
            else if(external_tape_source_dbg) {

                if(external_tape_pending_frames > 0) {
                    write_tape_pending_drop = external_tape_pending_frames;
                    atomic_add_fetch_old_long_long(&settings->audio_osd.prod_pending_drop_frames,
                                                   external_tape_pending_frames);
                    external_tape_pending_frames = 0;
                }

                while (remaining > 0 && atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {
                    int chunk = remaining;
                    int cap_period = 0;
                    int cap_target_jack = 0;
                    int cap = vj_audio_external_tape_max_chunk_client_frames(CLIENT_RATE,
                                                                             JACK_RATE,
                                                                             &cap_period,
                                                                             &cap_target_jack);
                    if(cap > 0) {
                        if(write_tape_chunk_cap <= 0 || cap < write_tape_chunk_cap)
                            write_tape_chunk_cap = cap;
                        write_tape_period = cap_period;
                        write_tape_target_jack = cap_target_jack;
                        if(chunk > cap) {
                            chunk = cap;
                            write_split++;
                        }
                    }

                    if(chunk < 1)
                        chunk = 1;

                    long required_jack = vj_audio_required_jack_frames_for_client_chunk(chunk,
                                                                                       CLIENT_RATE,
                                                                                       JACK_RATE);
                    int free_jack = vj_jack_get_ringbuffer_frames_free();

                    if(free_first < 0)
                        free_first = free_jack;
                    free_last = free_jack;
                    if(free_jack < free_min)
                        free_min = free_jack;
                    if(free_jack > free_max)
                        free_max = free_jack;

                    if(free_jack < required_jack) {
                        int partial = vj_audio_client_frames_that_fit_jack_free(chunk,
                                                                                free_jack,
                                                                                CLIENT_RATE,
                                                                                JACK_RATE);
                        int min_partial = vj_audio_external_tape_min_partial_client_frames(CLIENT_RATE);

                        if(partial >= min_partial) {
                            chunk = partial;
                            required_jack = vj_audio_required_jack_frames_for_client_chunk(chunk,
                                                                                           CLIENT_RATE,
                                                                                           JACK_RATE);
                            write_split++;
                        }
                        else {
                            int wait_client = remaining < min_partial ? remaining : min_partial;
                            long wait_jack = vj_audio_required_jack_frames_for_client_chunk(wait_client,
                                                                                           CLIENT_RATE,
                                                                                           JACK_RATE);
                            if(wait_jack <= 0)
                                wait_jack = required_jack;
                            if(wait_jack > required_jack)
                                wait_jack = required_jack;

                            write_tape_space_waits++;
                            write_waits++;
                            write_wait_target_jack = (int)wait_jack;
                            vj_audio_wait_for_jack_space((int)wait_jack, settings);
                            continue;
                        }
                    }

                    write_iters++;
                    int written = vj_perform_play_audio(info, settings,
                                                        audio_chunk + ((size_t)write_pos * (size_t)BPS),
                                                        chunk * BPS,
                                                        silenced);
                    if(written <= 0) {
                        write_zero++;
                        usleep_accurate(500, settings);
                        continue;
                    }

                    if(written > chunk)
                        written = chunk;
                    if(written < chunk)
                        write_short++;

                    write_pos += written;
                    remaining -= written;
                    frames_written += written;
                }
            }
            else {
                if(external_tape_pending_frames > 0) {
                    write_tape_pending_drop = external_tape_pending_frames;
                    atomic_add_fetch_old_long_long(&settings->audio_osd.prod_pending_drop_frames,
                                                   external_tape_pending_frames);
                    external_tape_pending_frames = 0;
                }

                while (remaining > 0 && atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {
                    int chunk = remaining;
                    if (chunk > 8192)
                        chunk = 8192;
                    if (chunk < 1)
                        chunk = 1;

                    long required_jack = vj_audio_required_jack_frames_for_client_chunk(chunk,
                                                                                       CLIENT_RATE,
                                                                                       JACK_RATE);

                    int free_jack = vj_jack_get_ringbuffer_frames_free();

                    if(free_first < 0)
                        free_first = free_jack;
                    free_last = free_jack;
                    if(free_jack < free_min)
                        free_min = free_jack;
                    if(free_jack > free_max)
                        free_max = free_jack;

                    if (free_jack < required_jack) {
                        write_waits++;
                        write_wait_target_jack = (int)required_jack;
                        vj_audio_wait_for_jack_space((int)required_jack, settings);
                        continue;
                    }

                    write_iters++;
                    int written = vj_perform_play_audio(info, settings,
                                                        audio_chunk + ((size_t)write_pos * (size_t)BPS),
                                                        chunk * BPS,
                                                        silenced);
                    if (written <= 0) {
                        write_zero++;
                        usleep_accurate(500, settings);
                        continue;
                    }

                    if (written > chunk)
                        written = chunk;
                    if(written < chunk)
                        write_short++;

                    write_pos += written;
                    remaining -= written;
                    frames_written += written;
                }
            }

            const uint64_t diag_audio_write_end_ns = vj_perf_now_ns();
            vj_perf_record((vj_perf_context*)info->perf,
                           VJ_PERF_STAGE_AUDIO_WRITE,
                           diag_audio_write_start_ns,
                           diag_audio_write_end_ns);
	          
            (void)write_iters;
            (void)write_split;
            (void)write_tape_space_waits;
            (void)write_tape_deferred;
            (void)write_tape_pending_in;
            (void)write_tape_pending_out;
            (void)write_wait_target_jack;
            (void)write_tape_chunk_cap;
            (void)write_tape_period;
            (void)write_tape_target_jack;
            (void)free_first;
            (void)free_max;
            (void)played_before_s;

            double played_hw = (double) vj_jack_get_played_frames() / (double)JACK_RATE;
            double predicted = played_hw + (double)frames_written / (double)CLIENT_RATE;
            if(predicted < queued_before_s && external_tape_source_dbg)
                predicted = queued_before_s;
            vj_runtime_publish_audio_clocks(settings, played_hw, predicted);

            if(settings) {
                double queued_ms = (predicted - played_hw) * 1000.0;
                double jack_total_ms = vj_jack_get_total_latency() * 1000.0;
                int output_latency_ms;
                int heard_latency_ms;
                int monitor_heard_ms;

                if(queued_ms < 0.0)
                    queued_ms = 0.0;
                else if(queued_ms > 5000.0)
                    queued_ms = 5000.0;

                /* plus the master limiter's look-ahead (also part of
                   vj_jack_get_total_latency) */
                output_latency_ms = (int)(queued_ms + vj_audio_dyn_latency_s() * 1000.0 + 0.5);
                heard_latency_ms = output_latency_ms;

                monitor_heard_ms = vj_audio_monitor_direct_heard_latency_ms(info,
                                                                            settings,
                                                                            audio_source_dbg,
                                                                            audio_sync_mode_dbg,
                                                                            audio_sync_enabled_dbg);
                if(monitor_heard_ms >= 0)
                    heard_latency_ms = monitor_heard_ms;
                else if(jack_total_ms > 0.0 && jack_total_ms < 5000.0)
                    heard_latency_ms = (int)(jack_total_ms + 0.5);

                vj_audio_beat_set_output_latency_ms(&settings->audio_beat, output_latency_ms);
                vj_audio_beat_set_heard_latency_ms(&settings->audio_beat, heard_latency_ms);
            }

            {
                double audio_loop_elapsed_ms = (monotonic_now_s() - audio_loop_start_s) * 1000.0;
                long long predicted_ms = (long long)(predicted * 1000.0 + 0.5);

                if(free_min == 0x7fffffff)
                    free_min = -1;

                atomic_store_long_long(&settings->audio_osd.prod_loops, (long long)loop_count);
                if(write_zero > 0)
                    atomic_add_fetch_old_long_long(&settings->audio_osd.prod_write_zero, write_zero);
                if(write_short > 0)
                    atomic_add_fetch_old_long_long(&settings->audio_osd.prod_write_short, write_short);
                if(write_waits > 0)
                    atomic_add_fetch_old_long_long(&settings->audio_osd.prod_waits, write_waits);
                if(write_tape_pending_drop > 0 &&
                   !(external_tape_source_dbg && external_tape_neutral_dbg))
                    atomic_add_fetch_old_long_long(&settings->audio_osd.prod_pending_drop_frames,
                                                   write_tape_pending_drop);

                atomic_store_int(&settings->audio_osd.last_src, audio_source_dbg);
                atomic_store_int(&settings->audio_osd.last_sync, audio_sync_mode_dbg);
                atomic_store_int(&settings->audio_osd.last_speed, speed);
                atomic_store_int(&settings->audio_osd.last_sfd, sfd_dbg);
                atomic_store_int(&settings->audio_osd.last_needed, needed);
                atomic_store_int(&settings->audio_osd.last_decoded, decoded);
                atomic_store_int(&settings->audio_osd.last_written, frames_written);
                atomic_store_int(&settings->audio_osd.last_pending, external_tape_pending_frames);
                atomic_store_int(&settings->audio_osd.last_free_jack, free_last);
                atomic_store_int(&settings->audio_osd.last_elapsed_ms,
                                 (int)(audio_loop_elapsed_ms + 0.5));
                atomic_store_long_long(&settings->audio_osd.last_predicted_ms, predicted_ms);
                atomic_store_long_long(&settings->audio_osd.last_media_frame, media_frame);
            }

            if (dynamic_slow) {
                slow_video_phase += runtime_rate;
                int guard = 0;
                while (slow_video_phase >= 1.0 && guard < 32) {
                    vj_perform_inc_frame(info, veejay_sync_adjusted_increment(info, atomic_load_int(&settings->current_playback_speed)));
                    slow_video_phase -= 1.0;
                    guard++;
                }
            } else {
                slow_video_phase = 0.0;
                vj_perform_inc_frame(info, veejay_sync_adjusted_increment(info, atomic_load_int(&settings->current_playback_speed)));
            }

				loop_count++;

            {
                const uint64_t diag_audio_pace_start_ns = vj_perf_now_ns();
                const int external_live_cadence_pace =
                    (external_live_source_dbg || external_tape_source_dbg);
                vj_audio_producer_pace_budget_t pace_budget;
                double sleep_s = vj_audio_producer_pace_sleep_s(CLIENT_RATE,
                                                                JACK_RATE,
                                                                frames_written,
                                                                predicted,
                                                                external_live_cadence_pace,
                                                                settings,
                                                                &pace_budget);


                if(external_live_source_dbg && frames_written > 0 && CLIENT_RATE > 0) {
                    double block_s = (double)frames_written / (double)CLIENT_RATE;
                    double elapsed_s = monotonic_now_s() - audio_loop_start_s;
                    double wall_sleep_s = block_s - elapsed_s;
                    double max_sleep_s = VJ_AUDIO_PRODUCER_LIVE_MAX_SLEEP_MS / 1000.0;

                    if(wall_sleep_s < 0.0)
                        wall_sleep_s = 0.0;
                    if(max_sleep_s < 0.001)
                        max_sleep_s = 0.001;
                    if(wall_sleep_s > max_sleep_s)
                        wall_sleep_s = max_sleep_s;

                    sleep_s = wall_sleep_s;

                    pace_budget.policy = "external-live-wall";
                    pace_budget.block_s = block_s;
                    pace_budget.sleep_s = sleep_s;
                }

                atomic_store_int(&settings->audio_osd.last_qdepth_ms,
                                 (int)(pace_budget.queue_depth_s * 1000.0 + 0.5));
                atomic_store_int(&settings->audio_osd.last_sleep_ms,
                                 (int)(sleep_s * 1000.0 + 0.5));

                {
                    long long sleep_us = (long long)(sleep_s * 1000000.0 + 0.5);
                    if(sleep_us > 0)
                        usleep_accurate(sleep_us, settings);
                }

                const uint64_t diag_audio_pace_end_ns = vj_perf_now_ns();
                const uint64_t diag_audio_total_end_ns = diag_audio_pace_end_ns;
                vj_perf_record((vj_perf_context*)info->perf,
                               VJ_PERF_STAGE_AUDIO_PACE,
                               diag_audio_pace_start_ns,
                               diag_audio_pace_end_ns);
                vj_perf_record((vj_perf_context*)info->perf,
                               VJ_PERF_STAGE_AUDIO_TOTAL,
                               diag_audio_iteration_start_ns,
                               diag_audio_total_end_ns);
                veejay_sample_audio_diag_note(
                    info,
                    &sample_diag,
                    diag_audio_total_end_ns,
                    diag_audio_total_end_ns - diag_audio_iteration_start_ns,
                    diag_audio_decode_end_ns - diag_audio_decode_start_ns,
                    diag_audio_write_end_ns - diag_audio_write_start_ns,
                    diag_audio_pace_end_ns - diag_audio_pace_start_ns,
                    decode_retries,
                    write_waits,
                    write_zero,
                    write_short,
                    needed,
                    decoded,
                    frames_written);

            }

        } else {
#endif
				double spvf = vj_runtime_effective_spvf(settings);
				const double next_frame_target = vj_runtime_target_time_s(settings, (long long)(loop_count + 1));

				double now = monotonic_now_s();
				double remaining_s = next_frame_target - now;
				const uint64_t diag_audio_pace_start_ns = vj_perf_now_ns();

			if (remaining_s > 0.0) {
				if (remaining_s > spvf)
					remaining_s = spvf;

				usleep_hybrid((long long)(remaining_s * 1e6), settings);
			}

			now = monotonic_now_s();

			if (atomic_load_int(&info->sync_correction)) {

				double drift = now - next_frame_target;

				static double integral = 0.0;

				const double KP = 0.6;
				const double KI = 0.15;

				integral = integral * 0.90 + drift;

				if (integral > 0.15)  integral = 0.15;
				if (integral < -0.15) integral = -0.15;

				double correction = (KP * drift) + (KI * integral);
				const double max_correction = 0.5 * spvf;

				if (correction >  max_correction) correction =  max_correction;
				if (correction < -max_correction) correction = -max_correction;

				static double phase_offset = 0.0;

				phase_offset = 0.95 * phase_offset + correction;

				if (phase_offset >  spvf) phase_offset =  spvf;
				if (phase_offset < -spvf) phase_offset = -spvf;

				vj_runtime_publish_audio_clocks(settings, now + phase_offset, now + phase_offset);

			} else {
				vj_runtime_publish_audio_clocks(settings, now, now);
			}

                vj_perform_inc_frame(info, veejay_sync_adjusted_increment(info, atomic_load_int(&settings->current_playback_speed)));
				loop_count++;

				{
					const uint64_t diag_audio_end_ns = vj_perf_now_ns();
					vj_perf_record((vj_perf_context*)info->perf,
					               VJ_PERF_STAGE_AUDIO_PACE,
					               diag_audio_pace_start_ns,
					               diag_audio_end_ns);
					vj_perf_record((vj_perf_context*)info->perf,
					               VJ_PERF_STAGE_AUDIO_TOTAL,
					               diag_audio_iteration_start_ns,
					               diag_audio_end_ns);
					veejay_sample_audio_diag_note(info,
					                              &sample_diag,
					                              diag_audio_end_ns,
					                              diag_audio_end_ns - diag_audio_iteration_start_ns,
					                              0,
					                              0,
					                              diag_audio_end_ns - diag_audio_pace_start_ns,
					                              0, 0, 0, 0,
					                              0, 0, 0);
				}

			}
#ifdef HAVE_JACK
	}
#endif

	atomic_store_int(&info->audio_running, 0);

    free(audio_chunk);
    free(silenced);
#ifdef HAVE_JACK
    free(external_tape_pending);
#endif
AUDIO_PRODUCER_THREAD_EXIT:
    pthread_exit(NULL);
    return NULL;
}



static int veejay_audio_sync_mode_is_playback(int mode)
{
    if(mode == VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW)
        return 0;
    return vj_audio_sync_mode_uses_external_playback(mode);
}

static int veejay_audio_threads_disabled(video_playback_setup *settings)
{
    /* Legacy coarse kill-switch kept for older action files/config paths. */
    return settings ? (atomic_load_int(&settings->audio_threads_disabled) ? 1 : 0) : 1;
}

static int veejay_audio_sync_thread_disabled(video_playback_setup *settings)
{
    if(veejay_audio_threads_disabled(settings))
        return 1;

    return __sync_add_and_fetch(&veejay_audio_sync_thread_cli_disabled_, 0) ? 1 : 0;
}

static int veejay_audio_beat_thread_disabled(video_playback_setup *settings)
{
    if(veejay_audio_threads_disabled(settings))
        return 1;

    return __sync_add_and_fetch(&veejay_audio_beat_thread_cli_disabled_, 0) ? 1 : 0;
}

static int veejay_audio_beat_provider_needed(video_playback_setup *settings)
{
    if(!settings || veejay_audio_beat_thread_disabled(settings))
        return 0;

    return atomic_load_int(&settings->audio_beat.initialized) &&
           atomic_load_int(&settings->audio_beat.enabled);
}

static int veejay_audio_external_provider_needed(video_playback_setup *settings)
{
    int source;

    if(!settings || veejay_audio_sync_thread_disabled(settings))
        return 0;

    if(veejay_audio_beat_provider_needed(settings))
        return 1;

    source = atomic_load_int(&settings->record_audio_source);
    return source == VJ_RECORD_AUDIO_SOURCE_EXTERNAL;
}

static void veejay_audio_sync_leave_external_playback(veejay_t *info)
{
    video_playback_setup *settings;
    int mode;

    settings = info->settings;

    mode = atomic_load_int(&settings->audio_sync.mode);
    const int sync_enabled = vj_audio_sync_is_enabled(&settings->audio_sync);

    if(veejay_audio_sync_mode_is_playback(mode) && sync_enabled) {
        int pending_guard = vj_perform_audio_source_transition_guard_pending();
        if(pending_guard <= 0) {
            vj_perform_audio_source_transition_guard_ex(4,
                                                        "leave-external-playback",
                                                        atomic_load_int(&settings->record_audio_source),
                                                        atomic_load_int(&settings->record_audio_source),
                                                        mode,
                                                        atomic_load_int(&settings->audio_mute));
        }
    }

    vj_jack_set_input_passthrough(0);

    if(!veejay_audio_sync_mode_is_playback(mode))
        return;

    if(veejay_audio_external_provider_needed(settings)) {
        vj_audio_sync_set_mode(&settings->audio_sync,
                               VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL);
        vj_audio_sync_enable(&settings->audio_sync);
    } else {
        vj_audio_sync_set_mode(&settings->audio_sync,
                               VJ_AUDIO_SYNC_MODE_OFF);
        vj_audio_sync_disable(&settings->audio_sync);
    }
}

static void veejay_producer_thread_audio_startup(veejay_t *info)
{
    video_playback_setup *settings = info->settings;

	int has_audio = (info->audio == AUDIO_PLAY);
#ifndef HAVE_JACK
	has_audio = 0;
#endif

#ifdef HAVE_JACK
    if(veejay_audio_threads_disabled(settings)) {
        has_audio = 0;
        info->audio = NO_AUDIO;
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO] JACK audio services disabled; using monotonic fallback");
    }
#endif

    if (has_audio) {
#ifdef HAVE_JACK	    
        if (!vj_perform_audio_start(info)) {
            has_audio = 0;
            info->audio = NO_AUDIO;
        } else {
            vj_jack_enable();
        }
#endif
    } else {
        info->audio = NO_AUDIO;
        veejay_msg(VEEJAY_MSG_WARNING, "[AUDIO] Audio playback not enabled; using monotonic fallback");
    }

	veejay_msg(VEEJAY_MSG_INFO, "[AUDIO] Starting Audio Producer (Master Clock)");
    int ret = pthread_create(&(settings->audio_playback_thread), NULL,
                             veejay_audio_producer_thread, info);
    if (ret != 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO] Failed to start Audio Producer thread.");
        if (has_audio) {
            vj_perform_audio_stop(info);
            info->audio = NO_AUDIO;
        }
        atomic_store_int(&settings->audio_threads_disabled, 1);
        veejay_wake_playback_waiters(info);
        return;
    }

    while (!atomic_load_int(&info->audio_running) &&
           atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP)
        usleep_accurate(200,settings);

}

#ifdef HAVE_JACK


static void veejay_audio_sync_thread_startup(veejay_t *info)
{
    video_playback_setup *settings;
    int ret;

    settings = info->settings;

    if(veejay_audio_sync_thread_disabled(settings)) {
        veejay_msg(VEEJAY_MSG_INFO,
                   "[AUDIO-SYNC] Audio sync/control thread disabled by command line");
        return;
    }

    if(atomic_load_int(&settings->audio_sync.running))
        return;

    if(!atomic_load_int(&settings->audio_sync.initialized))
        vj_audio_sync_init(&settings->audio_sync, 2);

    atomic_store_int(&settings->audio_sync.stop_request, 0);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC] Starting Audio Sync/Control thread");

    ret = pthread_create(
        &(settings->audio_sync_thread),
        NULL,
        vj_audio_sync_thread,
        &settings->audio_sync
    );

    if(ret != 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC] Failed to start Audio Sync/Control thread.");
        vj_audio_sync_request_stop(&settings->audio_sync);
        settings->audio_sync_thread = 0;
        return;
    }

    while(!atomic_load_int(&settings->audio_sync.running) &&
          atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP)
        usleep_accurate(200, settings);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC] Sync thread state: initialized=%d running=%d enabled=%d open=%d",
               atomic_load_int(&settings->audio_sync.initialized),
               atomic_load_int(&settings->audio_sync.running),
               atomic_load_int(&settings->audio_sync.enabled),
               atomic_load_int(&settings->audio_sync.open));
}


int veejay_audio_sync_set_mode_control(veejay_t *info, int mode)
{
    video_playback_setup *settings;

    if(mode < VJ_AUDIO_SYNC_MODE_OFF)
        mode = VJ_AUDIO_SYNC_MODE_OFF;
    else if(mode > VJ_AUDIO_SYNC_MODE_MAX)
        mode = VJ_AUDIO_SYNC_MODE_MAX;

    settings = info->settings;

    if(veejay_audio_sync_thread_disabled(settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC] mode request ignored; audio sync/control thread is disabled");
        return -1;
    }

    if(!atomic_load_int(&settings->audio_sync.initialized))
        vj_audio_sync_init(&settings->audio_sync, 2);

    if(mode == VJ_AUDIO_SYNC_MODE_OFF) {
        if(veejay_audio_external_provider_needed(settings)) {
            vj_audio_sync_set_mode(&settings->audio_sync,
                                   VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL);
            vj_audio_sync_enable(&settings->audio_sync);
        } else {
            vj_audio_sync_set_mode(&settings->audio_sync,
                                   VJ_AUDIO_SYNC_MODE_OFF);
            vj_audio_sync_disable(&settings->audio_sync);
        }

        return VJ_AUDIO_SYNC_MODE_OFF;
    }

    veejay_audio_sync_thread_startup(info);

    if(atomic_load_int(&settings->audio_sync.source) == VJ_AUDIO_SYNC_SOURCE_NONE)
        vj_audio_sync_set_source_jack(&settings->audio_sync, 2);

    vj_audio_sync_set_mode(&settings->audio_sync, mode);
    if(mode == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN ||
       mode == VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW ||
       mode == VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE)
        vj_audio_sync_set_target_mode(&settings->audio_sync,
                                      VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP);

    return vj_audio_sync_enable(&settings->audio_sync) > 0 ? mode : -1;
}

int veejay_audio_sync_set_enabled(veejay_t *info, int enabled)
{
    video_playback_setup *settings;
    int mode;

    settings = info->settings;
    enabled = enabled ? 1 : 0;

    if(veejay_audio_sync_thread_disabled(settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC] request ignored; audio sync/control thread is disabled");
        return -1;
    }

    if(!atomic_load_int(&settings->audio_sync.initialized))
        vj_audio_sync_init(&settings->audio_sync, 2);

    if(!enabled) {
        veejay_audio_sync_leave_external_playback(info);

        if(!veejay_audio_external_provider_needed(settings))
            return vj_audio_sync_disable(&settings->audio_sync) > 0 ? 0 : -1;

        return 0;
    }

    veejay_audio_sync_thread_startup(info);

    if(atomic_load_int(&settings->audio_sync.source) == VJ_AUDIO_SYNC_SOURCE_NONE)
        vj_audio_sync_set_source_jack(&settings->audio_sync, 2);

    mode = atomic_load_int(&settings->audio_sync.mode);
    if(mode == VJ_AUDIO_SYNC_MODE_OFF)
        vj_audio_sync_set_mode(&settings->audio_sync,
                               VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL);

    return vj_audio_sync_enable(&settings->audio_sync) > 0 ? 1 : -1;
}

int veejay_audio_sync_set_bridge_correction(veejay_t *info, int max_pct)
{
    if(veejay_audio_sync_thread_disabled(info->settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC] bridge correction request ignored; audio sync/control thread is disabled");
        return -1;
    }

    if(!atomic_load_int(&info->settings->audio_sync.initialized))
        vj_audio_sync_init(&info->settings->audio_sync, 2);

    if(max_pct < 0)
        max_pct = 0;
    else if(max_pct > 25)
        max_pct = 25;

    vj_audio_sync_set_bridge_correction(&info->settings->audio_sync, max_pct);
    return max_pct;
}

static void veejay_audio_beat_thread_startup(veejay_t *info)
{
    video_playback_setup *settings;
    int ret;

    settings = info->settings;

    if(veejay_audio_beat_thread_disabled(settings)) {
        veejay_msg(VEEJAY_MSG_INFO,
                   "[AUDIO-BEAT] Audio beat detector thread disabled by command line");
        return;
    }

    if(atomic_load_int(&settings->audio_beat.running))
        return;

    if(!atomic_load_int(&settings->audio_sync.initialized))
        vj_audio_sync_init(&settings->audio_sync, 2);

    if(!atomic_load_int(&settings->audio_beat.initialized))
        vj_audio_beat_init(&settings->audio_beat, 2);

    if(!settings->audio_beat.sync)
        vj_audio_beat_bind_sync(&settings->audio_beat, &settings->audio_sync);

    veejay_audio_sync_thread_startup(info);

    veejay_audio_beat_ensure_default_action(&settings->audio_beat, "thread-startup");

    atomic_store_int(&settings->audio_beat.stop_request, 0);
    atomic_store_int(&settings->audio_beat.enabled, 0);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] Starting Audio Beat Detector thread%s",
               (info->audio == NO_AUDIO) ? " (capture only; playback disabled)" : "");

    ret = pthread_create(&(settings->audio_beat_thread), NULL,
                         vj_audio_beat_thread, &settings->audio_beat);

    if(ret != 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO-BEAT] Failed to start Audio Beat Detector thread.");
        vj_audio_beat_request_stop(&settings->audio_beat);
        settings->audio_beat_thread = 0;
        return;
    }

    while(!atomic_load_int(&settings->audio_beat.running) &&
          atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP)
        usleep_accurate(200, settings);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] Detector thread state: initialized=%d running=%d enabled=%d open=%d audio=%d",
               atomic_load_int(&settings->audio_beat.initialized),
               atomic_load_int(&settings->audio_beat.running),
               atomic_load_int(&settings->audio_beat.enabled),
               atomic_load_int(&settings->audio_beat.open),
               info->audio);
}

static editlist *veejay_audio_beat_current_editlist(veejay_t *info)
{
    editlist *el = NULL;

    if(info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        el = sample_get_editlist(info->uc->sample_id);

    if(!el)
        el = info->current_edit_list;
    if(!el)
        el = info->edit_list;

    return el;
}

static int veejay_audio_beat_prepare_push_source(veejay_t *info,
                                                 video_playback_setup *settings)
{
    editlist *el = veejay_audio_beat_current_editlist(info);
    int channels;
    int frame_bytes;
    int bits;
    int rate;

    if(!el || !settings)
        return 0;

    channels = el->audio_chans;
    frame_bytes = el->audio_bps;
    rate = el->audio_rate;

    if(channels < 1)
        channels = 1;
    else if(channels > 2)
        channels = 2;

    if(frame_bytes <= 0 || rate <= 0)
        return 0;

    if(frame_bytes % channels != 0)
        return 0;

    bits = (frame_bytes / channels) * 8;
    if(bits != 8 && bits != 16)
        bits = 16;

    vj_audio_sync_set_source_push(&settings->audio_sync,
                                  channels,
                                  bits,
                                  rate);
    return 1;
}

static void veejay_audio_beat_prepare_sync_source(veejay_t *info)
{
    video_playback_setup *settings;
    int mode;
    int source;
    int channels;
    int current_channels;
    int record_source;
    int external_mode;
    int use_push_source;

    settings = info->settings;

    if(veejay_audio_sync_thread_disabled(settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-BEAT] Cannot prepare JACK/push analysis source; audio sync/control thread is disabled");
        return;
    }

    if(!atomic_load_int(&settings->audio_sync.initialized))
        vj_audio_sync_init(&settings->audio_sync, 2);

    veejay_audio_sync_thread_startup(info);

    channels = atomic_load_int(&settings->audio_beat.input_channels_request);
    if(channels < 1)
        channels = 2;
    else if(channels > 2)
        channels = 2;

    mode = atomic_load_int(&settings->audio_sync.mode);
    if(mode == VJ_AUDIO_SYNC_MODE_OFF) {
        vj_audio_sync_set_mode(&settings->audio_sync,
                               VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL);
        mode = VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL;
    }

    source = atomic_load_int(&settings->audio_sync.source);
    current_channels = atomic_load_int(&settings->audio_sync.input_channels_request);
    record_source = atomic_load_int(&settings->record_audio_source);

    external_mode = vj_audio_sync_mode_is_audio_sync_family(mode);

    use_push_source = 0;
    if(record_source == VJ_RECORD_AUDIO_SOURCE_ORIGINAL)
        use_push_source = 1;
    else if(record_source == VJ_RECORD_AUDIO_SOURCE_AUTO && !external_mode)
        use_push_source = 1;

    if(source != VJ_AUDIO_SYNC_SOURCE_WAV_FILE) {
        if(use_push_source) {
            if(!veejay_audio_beat_prepare_push_source(info, settings)) {
                veejay_msg(VEEJAY_MSG_WARNING,
                           "[AUDIO-BEAT] Unable to prepare original-media push source; falling back to JACK input");
                if(source == VJ_AUDIO_SYNC_SOURCE_NONE ||
                   source == VJ_AUDIO_SYNC_SOURCE_PUSH ||
                   (source == VJ_AUDIO_SYNC_SOURCE_JACK && current_channels != channels))
                {
                    vj_audio_sync_set_source_jack(&settings->audio_sync, channels);
                }
            }
        }
        else if(source == VJ_AUDIO_SYNC_SOURCE_NONE ||
                source == VJ_AUDIO_SYNC_SOURCE_PUSH ||
                (source == VJ_AUDIO_SYNC_SOURCE_JACK && current_channels != channels))
        {
            vj_audio_sync_set_source_jack(&settings->audio_sync, channels);
        }
    }

    vj_audio_sync_enable(&settings->audio_sync);
}

#endif


int veejay_audio_beat_set_enabled(veejay_t *info, int enabled)
{
#ifdef HAVE_JACK
    video_playback_setup *settings;
    int rc;

    settings = info->settings;
    enabled = enabled ? 1 : 0;

    if(veejay_audio_beat_thread_disabled(settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-BEAT] request ignored; audio beat detector thread is disabled");
        return -1;
    }

    if(!atomic_load_int(&settings->audio_sync.initialized))
        vj_audio_sync_init(&settings->audio_sync, 2);

    if(!atomic_load_int(&settings->audio_beat.initialized))
        vj_audio_beat_init(&settings->audio_beat, 2);

    if(!settings->audio_beat.sync)
        vj_audio_beat_bind_sync(&settings->audio_beat, &settings->audio_sync);

    veejay_audio_beat_thread_startup(info);

    if(enabled)
        veejay_audio_beat_prepare_sync_source(info);


    if(enabled && !vj_audio_beat_auto_build_table()) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-BEAT] auto-fx metadata table is not ready while enabling analysis; detector will run, but auto-FX mapping will have no targets");
    }

    if(!atomic_load_int(&settings->audio_beat.running))
    {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-BEAT] Detector thread is not running; cannot %s analysis",
                   enabled ? "enable" : "disable");
        return -1;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] set_enabled request=%d current_enabled=%d open=%d running=%d action=%d hits=%ld audio=%d",
               enabled,
               atomic_load_int(&settings->audio_beat.enabled),
               atomic_load_int(&settings->audio_beat.open),
               atomic_load_int(&settings->audio_beat.running),
               atomic_load_int(&settings->audio_beat.action_mode),
               __sync_add_and_fetch(&settings->audio_beat.hits, 0),
               info->audio);

    rc = enabled ? vj_audio_beat_enable(&settings->audio_beat)
                 : vj_audio_beat_disable(&settings->audio_beat);

    if(rc <= 0)
        return -1;

    return enabled;
#else
    (void)info;
    (void)enabled;
    return -1;
#endif
}


int veejay_audio_beat_toggle(veejay_t *info)
{
#ifdef HAVE_JACK
    video_playback_setup *settings;
    int enabled;
    int rc;

    settings = info->settings;

    if(veejay_audio_beat_thread_disabled(settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-BEAT] toggle ignored; audio beat detector thread is disabled");
        return -1;
    }

    if(!atomic_load_int(&settings->audio_sync.initialized))
        vj_audio_sync_init(&settings->audio_sync, 2);

    if(!atomic_load_int(&settings->audio_beat.initialized))
        vj_audio_beat_init(&settings->audio_beat, 2);

    if(!settings->audio_beat.sync)
        vj_audio_beat_bind_sync(&settings->audio_beat, &settings->audio_sync);

    veejay_audio_beat_thread_startup(info);


    if(!atomic_load_int(&settings->audio_beat.running))
    {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-BEAT] Detector thread is not running; cannot toggle analysis");
        return -1;
    }

    enabled = atomic_load_int(&settings->audio_beat.enabled) ? 1 : 0;

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] toggle request current_enabled=%d open=%d running=%d action=%d hits=%ld audio=%d",
               enabled,
               atomic_load_int(&settings->audio_beat.open),
               atomic_load_int(&settings->audio_beat.running),
               atomic_load_int(&settings->audio_beat.action_mode),
               __sync_add_and_fetch(&settings->audio_beat.hits, 0),
               info->audio);

    if(enabled)
    {
        rc = vj_audio_beat_disable(&settings->audio_beat);
        return (rc > 0) ? 0 : -1;
    }

    veejay_audio_beat_prepare_sync_source(info);

    if(!vj_audio_beat_auto_build_table()) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-BEAT] auto-fx metadata table is not ready while toggling analysis on; detector will run, but auto-FX mapping will have no targets");
    }

    rc = vj_audio_beat_enable(&settings->audio_beat);
    return (rc > 0) ? 1 : -1;
#else
    (void)info;
    return -1;
#endif
}


int veejay_audio_beat_push_config_ex(veejay_t *info,
                                      int hold_ms,
                                      int cooldown_ms,
                                      int threshold,
                                      int input_channels,
                                      int scratch_sensitivity,
                                      int source_loss_pause)
{
#ifdef HAVE_JACK
    video_playback_setup *settings;

    settings = info->settings;

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] push_config request: hold_ms=%d cooldown_ms=%d threshold=%d input_channels=%d scratch=%d source_loss_pause=%d initialized=%d enabled=%d open=%d running=%d action=%d audio=%d",
               hold_ms,
               cooldown_ms,
               threshold,
               input_channels,
               scratch_sensitivity,
               source_loss_pause,
               atomic_load_int(&settings->audio_beat.initialized),
               atomic_load_int(&settings->audio_beat.enabled),
               atomic_load_int(&settings->audio_beat.open),
               atomic_load_int(&settings->audio_beat.running),
               atomic_load_int(&settings->audio_beat.action_mode),
               info->audio);

    if(!atomic_load_int(&settings->audio_sync.initialized))
        vj_audio_sync_init(&settings->audio_sync, input_channels > 0 ? input_channels : 2);

    if(!atomic_load_int(&settings->audio_beat.initialized))
        vj_audio_beat_init(&settings->audio_beat, input_channels > 0 ? input_channels : 2);

    if(!settings->audio_beat.sync)
        vj_audio_beat_bind_sync(&settings->audio_beat, &settings->audio_sync);


    if(hold_ms >= 0)
        vj_audio_beat_set_freeze_ms(&settings->audio_beat, hold_ms);

    if(cooldown_ms >= 0)
        vj_audio_beat_set_cooldown_ms(&settings->audio_beat, cooldown_ms);

    if(threshold >= 0)
        vj_audio_beat_set_threshold(&settings->audio_beat, threshold);

    if(input_channels > 0)
        vj_audio_beat_set_input_channels(&settings->audio_beat, input_channels);

    if(scratch_sensitivity >= 0)
        vj_audio_beat_set_scratch_sensitivity(&settings->audio_beat, scratch_sensitivity);

    if(source_loss_pause >= 0)
        vj_audio_beat_set_source_loss_pause(&settings->audio_beat, source_loss_pause);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] push_config applied: hold_ms=%d cooldown_ms=%d threshold=%d input_channels=%d scratch=%d source_loss_pause=%d action=%d enabled=%d open=%d running=%d reset_seq=%d",
               atomic_load_int(&settings->audio_beat.freeze_ms),
               atomic_load_int(&settings->audio_beat.cooldown_ms),
               atomic_load_int(&settings->audio_beat.threshold),
               atomic_load_int(&settings->audio_beat.input_channels_request),
               vj_audio_beat_get_scratch_sensitivity(&settings->audio_beat),
               vj_audio_beat_get_source_loss_pause(&settings->audio_beat),
               atomic_load_int(&settings->audio_beat.action_mode),
               atomic_load_int(&settings->audio_beat.enabled),
               atomic_load_int(&settings->audio_beat.open),
               atomic_load_int(&settings->audio_beat.running),
               atomic_load_int(&settings->audio_beat.reset_seq));

    return 1;
#else
    (void)info;
    (void)hold_ms;
    (void)cooldown_ms;
    (void)threshold;
    (void)input_channels;
    (void)scratch_sensitivity;
    (void)source_loss_pause;
    return -1;
#endif
}

int veejay_audio_beat_push_config(veejay_t *info,
                                  int hold_ms,
                                  int cooldown_ms,
                                  int threshold,
                                  int input_channels)
{
    return veejay_audio_beat_push_config_ex(info,
                                            hold_ms,
                                            cooldown_ms,
                                            threshold,
                                            input_channels,
                                            -1,
                                            -1);
}


int veejay_audio_beat_is_enabled(veejay_t *info)
{
#ifdef HAVE_JACK
    return vj_audio_beat_is_enabled(&info->settings->audio_beat);
#else
    (void)info;
    return 0;
#endif
}

int veejay_audio_beat_get_status(veejay_t *info, int *enabled, int *open, long *hits, int *level_q15, int *transient_q8)
{
#ifdef HAVE_JACK
    vj_audio_beat_shared_t *s;

    s = &info->settings->audio_beat;

    if(!atomic_load_int(&s->initialized))
        vj_audio_beat_init(s, 2);

    if(enabled)
        *enabled = atomic_load_int(&s->enabled);
    if(open)
        *open = atomic_load_int(&s->open);
    if(hits)
        *hits = __sync_add_and_fetch(&s->hits, 0);
    if(level_q15)
        *level_q15 = atomic_load_int(&s->level_q15);
    if(transient_q8)
        *transient_q8 = atomic_load_int(&s->transient_q8);

    return 1;
#else
    (void)info;
    (void)enabled;
    (void)open;
    (void)hits;
    (void)level_q15;
    (void)transient_q8;
    return -1;
#endif
}

static void veejay_openmp_warmup(int len)
{
    int n_threads = vje_advise_num_threads(len);
    omp_set_dynamic(0);
#pragma omp parallel num_threads(n_threads)
    {
#pragma omp single
        {
            veejay_msg(VEEJAY_MSG_INFO, "OpenMP warmed with %d threads", omp_get_num_threads());
        }
    }
}

static void *veejay_producer_thread_loop(void *ptr)
{
    veejay_t *info = (veejay_t*) ptr;
    video_playback_setup *settings = info->settings;
    veejay_sample_video_diag_t sample_diag;

    memset(&sample_diag, 0, sizeof(sample_diag));

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &mask, NULL);

    veejay_openmp_warmup(info->effect_frame1->len);

    while (atomic_load_int(&settings->warmup_active) &&
           atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {
        usleep_accurate(100, settings);
    }

    if (atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP)
        pthread_exit(NULL);

    atomic_store_long_long(&settings->current_frame_num, -1);
    atomic_store_int(&settings->audio_mode, AUDIO_MODE_SILENCE_FILL);
	veejay_producer_initialize_playmode(info);

    pthread_mutex_lock(&settings->start_mutex);
    settings->video_out_ready = 2;
    pthread_cond_broadcast(&settings->start_cond);
    pthread_mutex_unlock(&settings->start_mutex);

	if(info->audio) {
#ifdef HAVE_JACK
    	veejay_msg(VEEJAY_MSG_DEBUG, "[PRODUCER] waiting for audio anchor");
    	while (atomic_load_double(&settings->audio_start_offset) <= 0.0 &&
               atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {
        	usleep_accurate(100, settings);
    	}

        if (atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP)
            pthread_exit(NULL);
#endif
	}

    veejay_msg(VEEJAY_MSG_DEBUG, "[PRODUCER] waiting for first audio frame ready");
    while (atomic_load_int(&settings->first_audio_frame_ready) == 0 &&
           atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {
        usleep_accurate(100, settings);
    }

    if (atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP)
        pthread_exit(NULL);

    veejay_msg(VEEJAY_MSG_DEBUG, "[PRODUCER] Wait for playback to reach anchor");

    veejay_set_speed(info, 1, 0);
    {
        const long long mapping_min =
            atomic_load_long_long(&settings->min_frame_num);
        const long long mapping_max =
            atomic_load_long_long(&settings->max_frame_num);
        long long mapping_frame =
            atomic_load_long_long(&settings->current_frame_num);

        if(mapping_frame < mapping_min || mapping_frame > mapping_max)
            mapping_frame = mapping_min;
        veejay_video_mapping_publish(info, mapping_frame);
    }

    atomic_store_int(&settings->audio_mode, AUDIO_MODE_CONTENT);
    {
        int using_audio_clock = 0;
        double start_anchor = vj_runtime_master_clock_now_s(info, &using_audio_clock);
        if(start_anchor <= 0.0)
            start_anchor = monotonic_now_s();
        atomic_store_double(&settings->fps_epoch_s, start_anchor);
        atomic_store_long_long(&settings->fps_epoch_frame, 0);
        atomic_store_long_long(&settings->master_frame_num, 0);
        __atomic_add_fetch(&settings->video_present_epoch, 1,
                           __ATOMIC_RELEASE);
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[PRODUCER] video presentation clock anchored at %.6fs",
                   start_anchor);
#ifdef HAVE_JACK
        if(using_audio_clock) {
            const double jack_clock_s = vj_jack_get_clock_time();
            veejay_msg(VEEJAY_MSG_INFO,
                       "[PLAYBACK-CLOCK] video_master=%s jack_clock=%.6fs client_rate=%d jack_rate=%d jack_period=%d",
                       (jack_clock_s > 0.0) ? "jack-continuous" : "jack-block-fallback",
                       jack_clock_s,
                       vj_jack_get_client_samplerate(),
                       vj_jack_get_rate(),
                       vj_jack_get_period_size());
        }
#endif
    }

#ifdef HAVE_JACK
    long long tempo_bridge_reverse_reanchor_last_ms = 0;
#endif

    long long clocked_source_offset = 0;
    int clocked_mapping_epoch = -1;
    int clocked_source_valid = 0;
    int clocked_source_mode = -1;
    int clocked_source_id = -1;
    double render_lead_s = veejay_video_render_lead_base(settings->spvf);
    double render_estimate_s = 0.0;

    if(veejay_sample_diag_enabled())
        veejay_msg(VEEJAY_MSG_INFO,
                   "[PLAYBACK-DIAG] enabled interval=%dms for PLAIN/SAMPLE; queue order is free/reserved/filled/render",
                   veejay_sample_diag_config_.interval_ms);

    /* master_frame_num was just anchored to zero above.  Establish the initial
     * media mapping from that video tick, independently of however far ahead
     * the audio producer has already filled JACK. */
    if(veejay_video_source_is_clocked(info)) {
        long long mapping_frame = 0;
        clocked_mapping_epoch =
            veejay_video_mapping_snapshot(settings, &mapping_frame);
        clocked_source_offset =
            veejay_clocked_video_source_wrap(info, mapping_frame);
        clocked_source_valid = 1;
        clocked_source_mode = info->uc->playback_mode;
        clocked_source_id = info->uc->sample_id;
    }

	while (atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {

        const uint64_t diag_cycle_start_ns = vj_perf_now_ns();

			veejay_consume_events(info);
        veejay_sync_start_tick(info);

#ifdef HAVE_JACK
        {
            int beat_action = veejay_audio_beat_runtime_action(
                vj_audio_beat_get_action(&settings->audio_beat));

            if(veejay_audio_beat_action_is_breakbeat(beat_action))
                vj_audio_beat_consume(info, &settings->audio_beat);
            else
                vj_audio_beat_resume_if_due(info, &settings->audio_beat);
        }
#endif

		sample_watch_list();
		if (atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP)
        	break;

        info->stats.skipped_frames = 0;

        long long frame = atomic_load_long_long(&settings->master_frame_num);
        double spvf = settings->spvf;
        double skip_tolerance = 1.1 * spvf + 0.002;
        const int producer_early_render =
            veejay_video_source_is_clocked(info);
        double applied_render_lead_s = 0.0;
        double display_ready_lead_s = 0.0;

        if(producer_early_render) {
            const double base_lead = veejay_video_render_lead_base(spvf);
            const double max_lead = spvf * 0.50;
            if(render_lead_s < base_lead)
                render_lead_s = base_lead;
            if(render_lead_s > max_lead)
                render_lead_s = max_lead;
            applied_render_lead_s = render_lead_s;
            display_ready_lead_s =
                atomic_load_double(&settings->video_present_ready_lead_s);
            display_ready_lead_s =
                vj_clampd(display_ready_lead_s, 0.0, spvf * 0.45);
        }

        double audio_now = vj_runtime_master_clock_now_s(info, NULL);
        double pts = vj_runtime_target_time_s(settings, frame);
        double diff = pts - audio_now;

#ifdef HAVE_JACK
        if(audio_now > 0.0) {
            double reanchor_threshold = 0.0;
            long long now_ms = monotonic_now_ms();

            if(vj_tempo_bridge_reverse_should_reanchor(
                   settings,
                   diff,
                   spvf,
                   skip_tolerance,
                   now_ms,
                   tempo_bridge_reverse_reanchor_last_ms,
                   &reanchor_threshold))
            {
                vj_runtime_reanchor_clock(info, frame,
                                          "tempo-bridge-reverse-producer-lead");

                tempo_bridge_reverse_reanchor_last_ms = now_ms;
                audio_now = vj_runtime_master_clock_now_s(info, NULL);
                pts = vj_runtime_target_time_s(settings, frame);
                diff = pts - audio_now;
            }
        }
#endif

        if (atomic_load_int(&info->sync_correction) && diff < -skip_tolerance) {
            long long frames_to_skip = (long long)((-diff / spvf));
            
            if (frames_to_skip > 0) {
                 if(frame > 0)
                    atomic_add_fetch_old_long_long(&settings->audio_osd.prod_video_drop_frames,
                                                   frames_to_skip);
                 atomic_add_fetch_old_long_long(&settings->master_frame_num, frames_to_skip);
                 info->stats.skipped_frames = frames_to_skip;
                 info->stats.total_frames_skipped += frames_to_skip;
                 frame += frames_to_skip;
                 
                 pts = vj_runtime_target_time_s(settings, frame);
                 diff = pts - audio_now;
            }
        }

        const double work_diff =
            diff - display_ready_lead_s - applied_render_lead_s;
        const uint64_t diag_control_end_ns = vj_perf_now_ns();
        vj_perf_record((vj_perf_context*)info->perf,
                       VJ_PERF_STAGE_VIDEO_CONTROL,
                       diag_cycle_start_ns,
                       diag_control_end_ns);

        const uint64_t diag_pace_start_ns = diag_control_end_ns;
        if (work_diff > 0) {
            double sleep_s = (work_diff > spvf) ? spvf : work_diff;
            
            if (sleep_s > 0.0001) {
                usleep_accurate((long long)(sleep_s * 1e6), settings);
                
                audio_now = vj_runtime_master_clock_now_s(info, NULL);
                diff = pts - audio_now;
            }
        }
        const uint64_t diag_pace_end_ns = vj_perf_now_ns();
        vj_perf_record((vj_perf_context*)info->perf,
                       VJ_PERF_STAGE_VIDEO_PACE,
                       diag_pace_start_ns,
                       diag_pace_end_ns);

        const double producer_work_started_s = monotonic_now_s();
        const uint64_t producer_work_started_ns = vj_perf_now_ns();

#ifdef HAVE_JACK

        if (veejay_track_align_is_normal_transport(info) &&
            vj_audio_sync_is_enabled(&settings->audio_sync) &&
            atomic_load_int(&settings->audio_sync.mode) == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN &&
            vj_audio_sync_get_target_mode(&settings->audio_sync) == VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP)
        {
            veejay_track_align_adjustment_t align_adj;
            const double media_fps = veejay_track_align_media_fps(info);

            veejay_track_align_get_adjustment(info, media_fps, &align_adj);
            if (align_adj.snap_frames != 0) {
                long long cur = atomic_load_long_long(&settings->current_frame_num);
                long long dst = cur + (long long)align_adj.snap_frames;

                veejay_set_frame(info, (long)dst);
                if(align_adj.snap_frames <= -2 || align_adj.snap_frames >= 2)
                    vj_audio_sync_track_align_reset_target(&settings->audio_sync);

                {
                    char local_offset_text[32];
                    if(align_adj.locked && align_adj.confidence >= 55)
                        snprintf(local_offset_text, sizeof(local_offset_text), "%+dms", align_adj.offset_ms);
                    else
                        snprintf(local_offset_text, sizeof(local_offset_text), "n/a");

                    veejay_msg(VEEJAY_MSG_INFO,
                               "[TRACK-ALIGN] %s video by %+d frames (side-channel, conf=%d%%, local offset=%s, current=%lld->%lld master_tick=%lld)",
                               (align_adj.snap_frames == 1 || align_adj.snap_frames == -1) ? "nudged" : "snapped",
                               align_adj.snap_frames,
                               align_adj.confidence,
                               local_offset_text,
                               cur,
                               atomic_load_long_long(&settings->current_frame_num),
                               frame);
                }
            }
        }
#endif

        const uint64_t diag_reserve_start_ns = vj_perf_now_ns();
        vj_video_packet_t *packet = veejay_video_queue_reserve_packet(info);
        const uint64_t diag_reserve_end_ns = vj_perf_now_ns();
        vj_perf_record((vj_perf_context*)info->perf,
                       VJ_PERF_STAGE_VIDEO_QUEUE_RESERVE,
                       diag_reserve_start_ns,
                       diag_reserve_end_ns);
        if (!packet) {
            if (atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP) break;
            atomic_add_fetch_old_long_long(&settings->audio_osd.prod_queue_nulls, 1);
            {
                const uint64_t diag_now_ns = vj_perf_now_ns();
                veejay_sample_video_diag_note(
                    info,
                    &sample_diag,
                    diag_now_ns,
                    diag_control_end_ns - diag_cycle_start_ns,
                    diag_pace_end_ns - diag_pace_start_ns,
                    diag_reserve_end_ns - diag_reserve_start_ns,
                    0,
                    diag_now_ns - producer_work_started_ns,
                    1,
                    0,
                    diff - display_ready_lead_s - applied_render_lead_s);
            }
            usleep_accurate(1000, settings);
            continue;
        }

        long long current_frame = atomic_load_long_long(&settings->current_frame_num);
        //const int current_transport_epoch = atomic_load_int(&settings->transport_epoch);
        long long mapping_frame = current_frame;
        const int current_mapping_epoch =
            veejay_video_mapping_snapshot(settings, &mapping_frame);
        long long source_frame = current_frame;
        const int clocked_source = veejay_video_source_is_clocked(info);
        const int source_mode = info->uc ? info->uc->playback_mode : -1;
        const int source_id = info->uc ? info->uc->sample_id : -1;

        if(clocked_source) {
            const int source_changed =
                source_mode != clocked_source_mode ||
                source_id != clocked_source_id;

            if(!clocked_source_valid || source_changed) {
                /* A mapping generation is authoritative for an explicit jump.
                 * Re-entering from trick play without a new generation anchors
                 * to the live transport cursor instead. */
                const long long anchor =
                    source_changed || current_mapping_epoch != clocked_mapping_epoch ?
                    mapping_frame : current_frame;

                source_frame = veejay_clocked_video_source_wrap(info, anchor);
                clocked_source_offset = source_frame - frame;
                clocked_mapping_epoch = current_mapping_epoch;
                clocked_source_valid = 1;
            }

            /* master_frame_num (snapshotted in frame) owns normal video
             * cadence.  The published mapping frame is consulted only when an
             * explicit video mapping generation says the source jumped. */
            if(current_mapping_epoch != clocked_mapping_epoch) {
                source_frame = veejay_clocked_video_source_wrap(info,
                                                                 mapping_frame);
                clocked_source_offset = source_frame - frame;
                clocked_mapping_epoch = current_mapping_epoch;
            }
            else
                source_frame = veejay_clocked_video_source_wrap(
                    info,
                    frame + clocked_source_offset);

            clocked_source_mode = source_mode;
            clocked_source_id = source_id;
        }
        else {
            clocked_source_valid = 0;
            clocked_source_offset = 0;
            clocked_mapping_epoch = current_mapping_epoch;
            clocked_source_mode = source_mode;
            clocked_source_id = source_id;
        }

        VJFrame *vf = packet->frame;
        vf->frame_num = source_frame;
        packet->timeline_frame = frame;
        packet->pts_s = pts;
        packet->duration_s = spvf;
        packet->fps_generation = atomic_load_int(&settings->fps_generation);
        packet->present_epoch =
            atomic_load_int(&settings->video_present_epoch);
        packet->transport_epoch = atomic_load_int(&settings->transport_epoch);
        packet->video_mapping_epoch = current_mapping_epoch;
        if(clocked_source)
            packet->flags |= VJ_VIDEO_PACKET_CLOCKED_SOURCE;

        double t_before = monotonic_now_s();
        const uint64_t producer_start = vj_perf_now_ns();
        int rendered = vj_perform_queue_video_frame(info, vf);
        if(!rendered) {
            veejay_video_queue_return_packet(info, packet);
            atomic_add_fetch_old_long_long(&settings->audio_osd.prod_queue_nulls, 1);
            {
                const uint64_t diag_now_ns = vj_perf_now_ns();
                veejay_sample_video_diag_note(
                    info,
                    &sample_diag,
                    diag_now_ns,
                    diag_control_end_ns - diag_cycle_start_ns,
                    diag_pace_end_ns - diag_pace_start_ns,
                    diag_reserve_end_ns - diag_reserve_start_ns,
                    diag_now_ns - producer_start,
                    diag_now_ns - producer_work_started_ns,
                    0,
                    1,
                    diff - display_ready_lead_s - applied_render_lead_s);
            }
            usleep_accurate(1000, settings);
            continue;
        }

        packet->source_frame = vf->frame_num;
        if(settings->composite)
            packet->flags |= VJ_VIDEO_PACKET_COMPOSITE;
        if(settings->hold_fx)
            packet->flags |= VJ_VIDEO_PACKET_HELD_FRAME;

        const uint64_t producer_end = vj_perf_now_ns();
        vj_perf_record((vj_perf_context*)info->perf, VJ_PERF_STAGE_PRODUCER_TOTAL,
                       producer_start, producer_end);
        double t_after = monotonic_now_s();
        info->stats.render_duration = (t_after - t_before);
        if(info->stats.render_duration > (0.85 * spvf))
            atomic_add_fetch_old_long_long(&settings->audio_osd.prod_slow_renders, 1);
		
        veejay_video_queue_post_packet(info, packet);

        const double packet_ready_master_s =
            vj_runtime_master_clock_now_s(info, NULL);
        const double packet_ready_margin_s =
            (pts - display_ready_lead_s) - packet_ready_master_s;
        const double producer_work_s =
            monotonic_now_s() - producer_work_started_s;

        if(clocked_source) {
            veejay_video_render_lead_update(spvf,
                                            producer_work_s,
                                            packet_ready_margin_s,
                                            &render_estimate_s,
                                            &render_lead_s);
        }

		long long master_frame = atomic_add_fetch_old_long_long(&settings->master_frame_num, 1);

        info->stats.current_frame = atomic_load_long_long(&settings->current_frame_num);
        info->stats.total_frames_produced = master_frame;
        info->stats.last_pts_s = pts;
        info->stats.delta_s =
            diff - display_ready_lead_s - applied_render_lead_s;
		info->stats.xruns = atomic_load_int(&settings->xruns);

        {
            const uint64_t diag_now_ns = vj_perf_now_ns();
            veejay_sample_video_diag_note(
                info,
                &sample_diag,
                diag_now_ns,
                diag_control_end_ns - diag_cycle_start_ns,
                diag_pace_end_ns - diag_pace_start_ns,
                diag_reserve_end_ns - diag_reserve_start_ns,
                producer_end - producer_start,
                diag_now_ns - producer_work_started_ns,
                0,
                0,
                diff - display_ready_lead_s - applied_render_lead_s);
        }
	    }

    pthread_exit(NULL);
    return NULL;
}

static void veejay_playback_close(veejay_t *info)
{
    int i;
    
    if(info->uc->is_server) {
		for(i = 0; i < 4; i ++ )
			if(info->vjs[i]) vj_server_shutdown(info->vjs[i]); 
    }

    if(info->osc) vj_osc_free(info->osc);

    veejay_output_source_free(info);
    veejay_ndi_stop_sender(info);
    if(info->shm) {
        vj_shm_free(info->shm);
        info->shm = NULL;
    }
    if(info->output_graph) {
        vj_output_graph_destroy((vj_output_graph*)info->output_graph);
        info->output_graph = NULL;
    }
    if( info->splitter ) {
        vj_split_free(info->splitter);
    }

    if( info->y4m ) {
	    vj_yuv_stream_stop_write( info->y4m );
	    vj_yuv4mpeg_free(info->y4m );
	    info->y4m = NULL;
	}

	if( info->vloopback ) {
		vj_vloopback_close( info->vloopback );
		info->vloopback = NULL;

	}
	
#ifdef HAVE_SDL
    
    atomic_store_int(&info->settings->sdl_visible, 0);

    if(info->sdl)
        vj_sdl_free(info->sdl);
    vj_sdl_quit();
#endif
#ifdef HAVE_FREETYPE
	vj_font_destroy( info->osd );
    info->osd = NULL;
#endif
    vj_perform_free(info);
    vj_ndi_runtime_shutdown();

}

int vj_server_setup(veejay_t * info)
{
	if (info->uc->port == 0)
		info->uc->port = VJ_PORT;

	size_t recv_len   = (info->edit_list->video_width * info->edit_list->video_height * 3);
	size_t status_len = 4096 * 16;

	info->vjs[VEEJAY_PORT_CMD] = vj_server_alloc(info->uc->port, NULL, V_CMD, recv_len);
	if(!info->vjs[VEEJAY_PORT_CMD]) {
		return 0;
	}

	info->vjs[VEEJAY_PORT_STA] = vj_server_alloc(info->uc->port, NULL, V_STATUS, status_len);
	if(!info->vjs[VEEJAY_PORT_STA])
	{
		vj_server_shutdown(info->vjs[VEEJAY_PORT_CMD]);
		return 0;
	}
	//@ second VIMS control port
	info->vjs[VEEJAY_PORT_DAT] = vj_server_alloc(info->uc->port + 5, NULL, V_CMD, recv_len);
	if(!info->vjs[VEEJAY_PORT_DAT]) {
		vj_server_shutdown(info->vjs[VEEJAY_PORT_CMD]);
		vj_server_shutdown(info->vjs[VEEJAY_PORT_STA]);
		return 0;
	}

	info->vjs[VEEJAY_PORT_MAT] = NULL;
	if( info->settings->use_vims_mcast ) 
	{
		info->vjs[VEEJAY_PORT_MAT] =
			vj_server_alloc(info->uc->port, info->settings->vims_group_name, V_CMD, recv_len );
		if(!info->vjs[VEEJAY_PORT_MAT])
		{
			veejay_msg(VEEJAY_MSG_ERROR, "Unable to initialize multicast sender");
			return 0;
		}
	}
	if(info->settings->use_mcast)
	{
		GoMultiCast( info->settings->group_name );
	}

	info->server_origin = vj_server_find_best_ip();
	veejay_msg(VEEJAY_MSG_DEBUG, "Listening to VIMS on %s", info->server_origin);

	info->osc = (void*) vj_osc_allocate(info->uc->port+4);

	if(!info->osc) 
	{
		veejay_msg(VEEJAY_MSG_ERROR,  "Unable to start OSC server at port %d", info->uc->port + 4 );
		vj_server_shutdown(info->vjs[VEEJAY_PORT_CMD]);
		vj_server_shutdown(info->vjs[VEEJAY_PORT_STA]);
		vj_server_shutdown(info->vjs[VEEJAY_PORT_DAT]);
		return 0;
	}

	if( info->settings->use_mcast )
		veejay_msg(VEEJAY_MSG_INFO, "UDP multicast OSC channel ready at port %d (group '%s')",
			info->uc->port + 4, info->settings->group_name );
	else
		veejay_msg(VEEJAY_MSG_INFO, "UDP unicast OSC channel ready at port %d",
			info->uc->port + 4 );

	if(vj_osc_setup_addr_space(info->osc) == 0)
		veejay_msg(VEEJAY_MSG_DEBUG, "Initialized OSC (http://www.cnmat.berkeley.edu/OpenSoundControl/)");

   	info->uc->is_server = 1;

	return 1;
}

int	prepare_cache_line(int perc, int n_slots)
{
	int total = 0; 
	char line[128];
	FILE *file = fopen( "/proc/meminfo","r");
	if(!file)
	{
		veejay_msg(VEEJAY_MSG_ERROR, "Cant open proc, memory size cannot be determined");
		veejay_msg(VEEJAY_MSG_ERROR, "Cache disabled");
		return 1;
	}

	if(fgets(line, 128, file ) == NULL ) {
		fclose(file);
		return 1;
	}

	sscanf( line, "%*s %i", &total );
	fclose(file);

	double p = (double) perc * 0.01f;
	long max_memory = (p * total);
	long mmap_memory = (long) (0.005f * (float) total);

	char *user_defined_mmap = getenv( "VEEJAY_MMAP_PER_FILE" );
	if( user_defined_mmap ) {
		max_memory = atoi( user_defined_mmap ) * 1024;
		veejay_msg(VEEJAY_MSG_DEBUG, "User-defined %2.2f Kb mmap size per AVI file",(float) (max_memory / 1024.0f));
	} else {
		veejay_msg(VEEJAY_MSG_DEBUG, "You can define mmap size per AVI file with VEEJAY_MMAP_PER_FILE=Kb");
	}

	max_memory -= mmap_memory;

	if( perc > 0 && max_memory <= 0 ) {
		veejay_msg(VEEJAY_MSG_ERROR, "Please enter a larger value for -m");
		return 1;
	}

	if( n_slots <= 0)
		n_slots = 1;

	return 1;
}

static int smp_check(void)
{
	return get_nprocs();
}

veejay_t *veejay_malloc()
{
    
    veejay_t *info = (veejay_t *) vj_calloc(sizeof(veejay_t));
    if (!info)
		return NULL;

    info->perf = vj_perf_create();
    if(!info->perf) {
        free(info);
        return NULL;
    }
    info->instance_role = VJ_INSTANCE_ROLE_STANDALONE;
    snprintf(info->instance_id, sizeof(info->instance_id), "%s", "standalone");
    snprintf(info->output_source_host, sizeof(info->output_source_host), "%s", "127.0.0.1");
    info->ndi_send_name[0] = '\0';
    info->ndi_tally_enabled = 1;

    info->settings = (video_playback_setup *) vj_calloc(sizeof(video_playback_setup));
    if (!(info->settings)) {
        vj_perf_destroy((vj_perf_context*)info->perf);
        free(info);
		return NULL;
    }

    info->recording = (video_recording_setup *) vj_calloc(sizeof(video_recording_setup));
    if (!(info->recording)) {
        return NULL;
    }
	info->settings->fxdepth = 1; //@ default to on (VEEJAY_CLASSIC env turns it off)
	info->settings->color_vibrance = 98;
    info->settings->clear_alpha = 0;
    info->settings->alpha_value = 0;
    info->settings->multitrack_transition_layer = -1;
    info->settings->multitrack_transition_target_layer = -1;
    info->settings->multitrack_program_layer = -1;
    info->settings->multitrack_layer0_entry = 0;
    info->settings->multitrack_layer1_entry = 1;
	atomic_store_long_long(&info->settings->clock_overshoot, 30000);
	atomic_store_double(&info->settings->pause_cost_ns, 10.0);
	
	veejay_memset( &(info->settings->action_scheduler), 0, sizeof(vj_schedule_t));
    veejay_memset( &(info->settings->viewport ), 0, sizeof(VJRectangle)); 

    info->status_what = (char*) vj_calloc(sizeof(char) * VJ_STATUS_BUF_SIZE );

	info->uc = (user_control *) vj_calloc(sizeof(user_control));
	info->uc->drawsize = 4;

	info->global_chain = (global_chain_t*) vj_calloc(sizeof(global_chain_t));
	if(!info->global_chain)
		return NULL;

	for( int i = 0; i < SAMPLE_MAX_EFFECTS ; i ++ ) {
		info->global_chain->fx_chain[i] = (sample_eff_chain*) vj_calloc(sizeof(sample_eff_chain));
		if(!info->global_chain->fx_chain[i])
			return NULL;
		info->global_chain->fx_chain[i]->effect_id = -1;
		info->global_chain->fx_chain[i]->beat_param_mask = SAMPLE_BEAT_PARAM_MASK_ALL;
	}

	info->multitrack_chain = (global_chain_t*) vj_calloc(sizeof(global_chain_t));
	if(!info->multitrack_chain)
		return NULL;

	for( int i = 0; i < SAMPLE_MAX_EFFECTS ; i ++ ) {
		info->multitrack_chain->fx_chain[i] = (sample_eff_chain*) vj_calloc(sizeof(sample_eff_chain));
		if(!info->multitrack_chain->fx_chain[i])
			return NULL;
		info->multitrack_chain->fx_chain[i]->effect_id = -1;
		info->multitrack_chain->fx_chain[i]->beat_param_mask = 0;
	}

	if (!(info->uc)) 
		return NULL;

    info->effect_frame_info = (VJFrameInfo*) vj_calloc(sizeof(VJFrameInfo));
	if(!info->effect_frame_info)
		return NULL;
    info->effect_frame_info2 = (VJFrameInfo*) vj_calloc(sizeof(VJFrameInfo));
	if(!info->effect_frame_info2)
		return NULL;

    info->effect_info = (vjp_kf*) vj_calloc(sizeof(vjp_kf));
	if(!info->effect_info) 
		return NULL;   
    
    info->effect_info2 = (vjp_kf*) vj_calloc(sizeof(vjp_kf));
	if(!info->effect_info2) 
		return NULL;   

	info->dummy = (dummy_t*) vj_calloc(sizeof(dummy_t));
    if(!info->dummy)
		return NULL;
	
	info->seq = (sequencer_t*) vj_calloc(sizeof( sequencer_t) );
    if(info->seq) {
        info->seq->selected_bank_mask = 1;
        info->seq->queued_bank = -1;
        snprintf(info->seq->vims_pattern_format,
                 sizeof(info->seq->vims_pattern_format),
                 "%s",
                 "gvr-vims-pattern-b64-v1");
    }
    if(info->settings)
        info->settings->transition.seq_bank = -1;
    info->audio = AUDIO_PLAY;
    info->continuous = 1;
    info->sync_correction = 1;
    info->sync_ins_frames = 1;
    info->sync_skip_frames = 0;
    info->double_factor = 1;
    info->bezerk = 0;
    info->nstreams = 1;
    info->stream_outformat = -1;
    info->rlinks = (int*) vj_malloc(sizeof(int) * VJ_MAX_CONNECTIONS );
    info->rmodes = (int*) vj_malloc(sizeof(int) * VJ_MAX_CONNECTIONS );
	info->splitted_screens = (int*) vj_malloc( sizeof(int) * VJ_MAX_CONNECTIONS );
   	info->settings->currently_processed_entry = -1;
    info->settings->first_frame = 1;
    info->settings->state = LAVPLAY_STATE_PLAYING;
    info->settings->composite = 1;
    info->uc->playback_mode = VJ_PLAYBACK_MODE_PLAIN;
    info->uc->use_timer = 2;
    info->uc->sample_key = 1;
    info->uc->direction = 1;	/* pause */
    info->uc->sample_start = 0;
    info->uc->sample_end = 0;
	info->uc->ram_chain = 1; /* enable, keep FX chain buffers in memory (reduces the number of malloc/free of frame buffers) */
	info->net = 1;
	info->status_line = (char*) vj_calloc(sizeof(char) * VJ_STATUS_BUF_SIZE );
	info->status_line_len = 0;
    for( int i =0; i < VJ_MAX_CONNECTIONS ; i ++ ) {
		info->rlinks[i] = -1;
		info->rmodes[i] = -1;
		info->splitted_screens[i] = -1;
	}

    veejay_memset(info->action_file[0],0,sizeof(info->action_file[0])); 
    veejay_memset(info->action_file[1],0,sizeof(info->action_file[1])); 
	veejay_memset( info->dummy, 0, sizeof(dummy_t));
	veejay_memset(&(info->settings->sws_templ), 0, sizeof(sws_template));

	info->pixel_format = FMT_422F; //@default 
	info->settings->ncpu = smp_check();

    plug_set_omp_threads_num_lock_state(1);
    omp_set_num_threads( info->settings->ncpu );
    plug_set_omp_threads_num_lock_state(0);
    

	int status = 0;
	int acj    = 0;
	char *interpolate_chroma = getenv("VEEJAY_INTERPOLATE_CHROMA");
	if( interpolate_chroma ) {
		sscanf( interpolate_chroma, "%d", &status );
		}
	else {
		veejay_msg(VEEJAY_MSG_DEBUG, "env VEEJAY_INTERPOLATE_CHROMA=[0|1] not set");
	}

	char *auto_ccir_jpeg = getenv("VEEJAY_AUTO_SCALE_PIXELS");
	if( auto_ccir_jpeg ) {
		sscanf( auto_ccir_jpeg, "%d", &acj );
	}
	else {
		veejay_msg(VEEJAY_MSG_DEBUG, "env VEEJAY_AUTO_SCALE_PIXELS=[0|1] not set");
	}

	char *key_repeat_interval = getenv("VEEJAY_SDL_KEY_REPEAT_INTERVAL");
	char *key_repeat_delay    = getenv("VEEJAY_SDL_KEY_REPEAT_DELAY");
	if(key_repeat_interval) {
		sscanf( key_repeat_interval, "%d", &(info->settings->repeat_interval));
	}
	else {
		veejay_msg(VEEJAY_MSG_DEBUG, "env VEEJAY_SDL_KEY_REPEAT_INTERVAL=[Num] not set");
	}
	if( key_repeat_delay) {
		sscanf( key_repeat_delay, "%d", &(info->settings->repeat_delay));
	}
	else {
		veejay_msg(VEEJAY_MSG_DEBUG, "env VEEJAY_SDL_KEY_REPEAT_DELAY=[Num] not set");
	}

	char *best_performance = getenv( "VEEJAY_PERFORMANCE");
	int default_zoomer = 1;
	if(!best_performance) {
		veejay_msg(VEEJAY_MSG_DEBUG, "env VEEJAY_PERFORMANCE=[fastest|quality] not set");
	}

	char *sdlfs = getenv("VEEJAY_FULLSCREEN");
	if( sdlfs ) {
		int val = 0;
		if( sscanf( sdlfs, "%d", &val ) ) {
			veejay_msg(VEEJAY_MSG_WARNING, "Playing in %s mode",
				(val== 1 ? "fullscreen" : "windowed" ) );
			info->settings->full_screen = val;
		}
	} else {
		veejay_msg(VEEJAY_MSG_DEBUG, "env VEEJAY_FULLSCREEN=[0|1] not set");
	}


	char *audiostats = getenv("VEEJAY_AUDIO_STATS");
	if(audiostats) {
		int val = 0;
		if( sscanf( audiostats, "%d", &val ) ) {
			veejay_msg(VEEJAY_MSG_WARNING, "Outputing audio synchronization statistics is %s", (val == 0 ? "disabled" : "enabled" ));
			info->settings->audiostats = val;
		}
	}

	if( best_performance) {
		if (strncasecmp( best_performance, "quality", 7 ) == 0 ) {
			default_zoomer = 2;
			status = 1;
			veejay_msg(VEEJAY_MSG_WARNING, "Performance set to maximum quality");
		}
		else if( strncasecmp( best_performance, "fastest", 7) == 0 ) {
			veejay_msg(VEEJAY_MSG_WARNING, "Performance set to maximum speed");
			if( acj ) {
				veejay_msg(VEEJAY_MSG_WARNING, "\tdisabling flag VEEJAY_AUTO_SCALE_PIXELS");
				acj = 0;
			}
			if( status ) {
				veejay_msg(VEEJAY_MSG_WARNING, "\tdisabling flag VEEJAY_INTERPOLATE_CHROMA");
				status = 0;
			}
			default_zoomer = 1;
		}
	}

	yuv_init_lib( status ,acj, default_zoomer);

	if(!vj_avcodec_init( info->pixel_format, info->verbose))
	{
		veejay_msg(VEEJAY_MSG_ERROR, "Cannot initialize encoders");
		return 0;
	}

    vj_osc_set_veejay_t(info);
    vj_tag_set_veejay_t(info);

	veejay_set_instance(info);
	
    return info;
}

int veejay_main(veejay_t *info)
{
    video_playback_setup *settings = (video_playback_setup *)info->settings;
    pthread_attr_t attr;
    pthread_attr_t *attrp = NULL;
    cpu_set_t cpuset;
    int attr_inited = 0;
    int err;

    if (smp_check() > 1) {
        CPU_ZERO(&cpuset);
        CPU_SET(1, &cpuset);

        err = pthread_attr_init(&attr);
        if (err != 0) {
            veejay_msg(err == ENOMEM ? VEEJAY_MSG_ERROR : VEEJAY_MSG_WARNING,
                       "[DISPLAY] Unable to initialize thread attributes, code %d", err);
            if (err == ENOMEM)
                return 0;
        } /*else {
            attr_inited = 1;
            attrp = &attr;

            if (pthread_attr_setaffinity_np(&attr, sizeof(cpuset), &cpuset) != 0) {
                veejay_msg(VEEJAY_MSG_WARNING, "[DISPLAY] Unable to pin display/renderer thread to CPU #1.");
            } else {
                veejay_msg(VEEJAY_MSG_INFO, "[DISPLAY] Thread affinity set to CPU #1.");
            }
        }*/
    }

	if(info->load_action_file)
    {
        if(veejay_load_action_file(info, info->action_file[0] ))
        {
            veejay_msg(VEEJAY_MSG_INFO, "Loaded configuration file %s", info->action_file[0] );
        } else {
            veejay_msg(VEEJAY_MSG_WARNING, "File %s is not an action file", info->action_file[0]);
        }
    }

    if(info->load_sample_file ) {
		int initial_sample = info->uc->sample_id;
		int initial_mode = info->uc->playback_mode;
        if(sample_open_and_watch( info->action_file[1],info->composite,info->seq,info->font,info->edit_list,
             &initial_sample, &initial_mode))
        {
			int pw,ph;
            veejay_msg(VEEJAY_MSG_INFO, "Loaded samplelist %s", info->action_file[1]);
			veejay_msg(VEEJAY_MSG_INFO, "Watching for changes (auto-reload enabled)");
			vj_suggest_fit_preview_size( info->video_output_width, info->video_output_height, &pw,&ph);
			veejay_msg(VEEJAY_MSG_INFO, "You can start another veejay for offline editing:");
			veejay_msg(VEEJAY_MSG_INFO, "  veejay -w %d -h %d -l %s [options]", pw, ph, info->action_file[1]);
			info->uc->sample_id = initial_sample;
			info->uc->playback_mode = initial_mode;
        } else {
            veejay_msg(VEEJAY_MSG_WARNING, "Failed to load sample list %s", info->action_file[1]);
        }
    }

    pthread_mutex_lock(&settings->start_mutex);
    settings->video_out_ready = 0;
    pthread_mutex_unlock(&settings->start_mutex);

    veejay_msg(VEEJAY_MSG_DEBUG, "[DISPLAY] Starting Video Renderer Thread (Display)");
    err = pthread_create(&settings->renderer_thread, attrp,
                         veejay_display_renderer_thread, (void *)info);
    if (err != 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "Failed to create Renderer thread, code %d", err);
        if (attr_inited)
            pthread_attr_destroy(&attr);
        return 0;
    }

    if (attr_inited)
        pthread_attr_destroy(&attr);

    pthread_mutex_lock(&settings->start_mutex);
    while(settings->video_out_ready == 0 &&
          atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP)
        pthread_cond_wait(&settings->start_cond, &settings->start_mutex);
    const int video_out_ready = settings->video_out_ready;
    pthread_mutex_unlock(&settings->start_mutex);

    if(video_out_ready < 0 ||
       atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP)
    {
        pthread_join(settings->renderer_thread, NULL);
        settings->renderer_thread = 0;
        return 0;
    }

    if(info->instance_role == VJ_INSTANCE_ROLE_OUTPUT) {
        atomic_store_int(&settings->first_audio_frame_ready, 1);
        Welcome(info);
        return 1;
    }

    veejay_msg(VEEJAY_MSG_DEBUG, "[PRODUCER] Starting Video Producer Thread (Decode/Effects)");
    if (pthread_create(&settings->producer_thread, NULL,
                       veejay_producer_thread_loop, (void *)info) != 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "Failed to create Producer thread");
        veejay_change_state(info, LAVPLAY_STATE_STOP);
        pthread_join(settings->renderer_thread, NULL);
        settings->renderer_thread = 0;
        return 0;
    }


    pthread_mutex_lock(&settings->start_mutex);
    while(settings->video_out_ready < 2 &&
          atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP)
        pthread_cond_wait(&settings->start_cond, &settings->start_mutex);
    const int producer_ready = settings->video_out_ready == 2;
    pthread_mutex_unlock(&settings->start_mutex);

    if(!producer_ready ||
       atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP)
        return 0;

    veejay_producer_thread_audio_startup(info);

    while (atomic_load_int(&settings->first_audio_frame_ready) == 0 &&
           atomic_load_int(&settings->state) != LAVPLAY_STATE_STOP) {
        usleep_accurate(5000, settings);
    }

    if (atomic_load_int(&settings->state) == LAVPLAY_STATE_STOP)
        return 0;

    Welcome(info);

    return 1;
}

static void	veejay_reset_el_buffer( veejay_t *info )
{
    video_playback_setup *settings =
	(video_playback_setup *) info->settings;

    if (settings->save_list)
	free(settings->save_list);

    settings->save_list = NULL;
    settings->save_list_len = 0;
    settings->save_list_source = NULL;
}

static int veejay_edit_range_valid(editlist *el, long start, long end, const char *what)
{
    if(!el || el->is_empty || !el->frame_list || el->video_frames <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "No frames in EDL to %s", what ? what : "edit");
        return 0;
    }

    if(start < 0 || end < start || (uint64_t)end >= (uint64_t)el->video_frames) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Incorrect parameters for %s frames: %ld - %ld, range is 0 - %llu",
                   what ? what : "editing",
                   start,
                   end,
                   (unsigned long long)(el->video_frames > 0 ? el->video_frames - 1 : 0));
        return 0;
    }

    return 1;
}

int veejay_edit_copy(veejay_t * info, editlist *el, long start, long end)
{
    if(!veejay_edit_range_valid(el, start, end, "copy"))
        return 0;

    video_playback_setup *settings =
	(video_playback_setup *) info->settings;

    uint64_t k, i;
    uint64_t n1 = (uint64_t) start;
    uint64_t n2 = (uint64_t) end;
    uint64_t copy_len = n2 - n1 + 1;

    if(copy_len > (uint64_t)SIZE_MAX / sizeof(uint64_t)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Copy range is too large");
        return 0;
    }

    uint64_t *new_save_list =
		(uint64_t *) vj_calloc((size_t)(copy_len * sizeof(uint64_t)));

	if (!new_save_list)
	{
		veejay_change_state_save(info, LAVPLAY_STATE_STOP);
		return 0;
	}

    k = 0;

#pragma omp simd
    for (i = n1; i <= n2; i++) {
	new_save_list[k] = el->frame_list[i];
        k++;
    }

    if (settings->save_list)
		free(settings->save_list);

    settings->save_list = new_save_list;
    settings->save_list_len = copy_len;
    settings->save_list_source = el;

    veejay_msg(VEEJAY_MSG_DEBUG,
               "Copied frames %ld - %ld to buffer (of size %llu)",
               start,
               end,
               (unsigned long long)k );

    return 1;
}
editlist *veejay_edit_copy_to_new(veejay_t *info, editlist *el, long start, long end)
{
    if(!veejay_edit_range_valid(el, start, end, "copy to new EDL"))
        return NULL;

    const uint64_t copy_len = (uint64_t)(end - start) + 1u;

    veejay_msg(VEEJAY_MSG_DEBUG,
               "New EDL %ld - %ld (%llu frames)",
               start,
               end,
               (unsigned long long)copy_len);

    editlist *new_el = vj_el_soft_clone_range(el, start, end);
    if(!new_el) {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot soft clone EDL");
        return NULL;
    }

    return new_el;
}

int veejay_edit_delete(veejay_t *info, editlist *el, long start, long end)
{
    if(!veejay_edit_range_valid(el, start, end, "delete"))
        return 0;

    video_playback_setup *settings = (video_playback_setup *)info->settings;

    if (info->dummy->active) {
        veejay_msg(VEEJAY_MSG_ERROR, "Playing dummy video");
        return 0;
    }

    uint64_t i;
    uint64_t n1 = (uint64_t)start;
    uint64_t n2 = (uint64_t)end;
    uint64_t removed = n2 - n1 + 1;
    uint64_t old_count = (uint64_t)el->video_frames;
    uint64_t new_count = old_count - removed;

    for (i = n2 + 1; i < old_count; i++) {
        el->frame_list[i - removed] = el->frame_list[i];
	}

	long long min_fn = atomic_load_long_long(&settings->min_frame_num);
	long long max_fn = atomic_load_long_long(&settings->max_frame_num);
    long long cur = atomic_load_long_long(&settings->current_frame_num);
    long long s_n1 = (long long)n1;
    long long s_n2 = (long long)n2;
    long long s_removed = (long long)removed;

    if (s_n1 - 1 < min_fn) {
        if (s_n2 < min_fn)
            min_fn -= s_removed;
        else
            min_fn = s_n1;
    }

    if (s_n1 - 1 < max_fn) {
        if (s_n2 <= max_fn)
            max_fn -= s_removed;
        else
            max_fn = s_n1 - 1;
    }

    if (s_n1 <= cur) {
        if (cur <= s_n2)
            cur = s_n1;
        else
            cur -= s_removed;
    }

    el->video_frames = (long)new_count;
    el->total_frames = new_count > 0 ? (new_count - 1) : 0;
    el->is_empty = new_count == 0 ? 1 : 0;

    long long new_max = new_count > 0 ? (long long)(new_count - 1) : 0;

    if(min_fn < 0) {
        min_fn = 0;
    }
    
    if(min_fn > new_max) {
        min_fn = new_max;
    }

    if(max_fn < 0) {
        max_fn = 0;
    }
    if(max_fn > new_max) {
        max_fn = new_max;
    }

    if(cur < min_fn) {
        cur = min_fn;
    }
    if(cur > max_fn) {
        cur = max_fn;
    }

	atomic_store_long_long(&settings->min_frame_num, min_fn);
	atomic_store_long_long(&settings->max_frame_num, max_fn);
    veejay_video_mapping_publish(info, cur);
    atomic_store_long_long(&settings->current_frame_num, cur);

    return 1;
}

int veejay_edit_cut(veejay_t * info, editlist *el, long start, long end)
{
	if( el->is_empty )
	{
		veejay_msg(VEEJAY_MSG_ERROR, "Nothing to cut in EDL");
		return 0;
	}
    if (!veejay_edit_copy(info, el,start, end))
	return 0;
    if (!veejay_edit_delete(info, el,start, end))
	return 0;

    return 1;
}

int veejay_edit_paste(veejay_t * info, editlist *el, long destination)
{
	video_playback_setup *settings =
		(video_playback_setup *) info->settings;
	uint64_t i;

	if (!settings->save_list_len || !settings->save_list)
	{
		veejay_msg(VEEJAY_MSG_ERROR, 
			    "No frames in the buffer to paste");
		return 0;
	 }

	if(!el) {
		veejay_msg(VEEJAY_MSG_ERROR, "No Edit List to paste into");
		return 0;
	}

    if(settings->save_list_source != el) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "The EDL clipboard belongs to a different Edit List");
        return 0;
    }

    uint64_t old_count = el->is_empty ? 0 : (uint64_t)el->video_frames;

    if(el->is_empty)
        destination = 0;

    if(destination < 0 || (uint64_t)destination > old_count)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Paste destination %ld is outside insertion range 0 - %llu",
                   destination,
                   (unsigned long long)old_count);
        return 0;
    }
    uint64_t add_count = settings->save_list_len;
    uint64_t new_count = old_count + add_count;

    if(new_count < old_count ||
       new_count > (uint64_t)LONG_MAX ||
       new_count > (uint64_t)SIZE_MAX / sizeof(uint64_t))
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Paste would make the Edit List too large");
        return 0;
    }

    /* build the new list aside and publish it: the audio and render threads
       keep reading the current one meanwhile */
    uint64_t *new_frame_list = (uint64_t*) vj_malloc((size_t)(new_count * sizeof(uint64_t)));

	if (!new_frame_list)
	{
		veejay_msg(VEEJAY_MSG_ERROR, "Insufficient memory to paste into the Edit List");
		return 0;
   	}

    uint64_t dst = (uint64_t)destination;
    if (dst > 0)
        veejay_memcpy(new_frame_list, el->frame_list, (size_t)(dst * sizeof(uint64_t)));
	for (i = 0; i < add_count; i++)
		new_frame_list[dst + i] = settings->save_list[i];
    if (old_count > dst)
        veejay_memcpy(new_frame_list + dst + add_count, el->frame_list + dst,
                      (size_t)((old_count - dst) * sizeof(uint64_t)));

    vj_el_publish_frame_list(el, new_frame_list, new_count);

    long long min_fn = atomic_load_long_long(&settings->min_frame_num);
    if( destination < min_fn ) {
        atomic_store_long_long(&settings->min_frame_num, destination);
    }
	el->video_frames = (long)new_count;
	el->total_frames = new_count - 1;
	el->is_empty = 0;

    atomic_store_long_long(&settings->max_frame_num, (long long)el->total_frames);
    veejay_video_mapping_publish(info, destination);
    atomic_store_long_long(&settings->current_frame_num, destination);

	veejay_msg(VEEJAY_MSG_DEBUG,
		"Pasted %llu frames from buffer into position %ld in movie",
			(unsigned long long)settings->save_list_len, destination );
	return 1;
}

int veejay_edit_move(veejay_t *info, editlist *el, long start, long end,
                     long destination)
{
    video_playback_setup *settings;
    uint64_t *block;
    uint64_t length;
    uint64_t old_count;
    long final_start;

    if(!veejay_edit_range_valid(el, start, end, "move"))
        return 0;

    old_count = (uint64_t)el->video_frames;
    if(destination < 0 || (uint64_t)destination > old_count) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Move destination %ld is outside insertion range 0-%llu",
                   destination,
                   (unsigned long long)old_count);
        return 0;
    }

    if(destination >= start && destination <= end + 1)
        return 1;

    length = (uint64_t)(end - start + 1);
    if(length > (uint64_t)SIZE_MAX / sizeof(uint64_t)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Move range is too large");
        return 0;
    }

    block = (uint64_t*)vj_malloc((size_t)(length * sizeof(uint64_t)));
    if(!block) {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to allocate temporary EDL move buffer");
        return 0;
    }

    veejay_memcpy(block,
                  el->frame_list + start,
                  (size_t)(length * sizeof(uint64_t)));

    if(destination < start) {
        uint64_t shifted = (uint64_t)(start - destination);
        memmove(el->frame_list + destination + length,
                el->frame_list + destination,
                (size_t)(shifted * sizeof(uint64_t)));
        veejay_memcpy(el->frame_list + destination,
                      block,
                      (size_t)(length * sizeof(uint64_t)));
        final_start = destination;
    }
    else {
        uint64_t shifted = (uint64_t)destination - (uint64_t)(end + 1);
        final_start = destination - (long)length;
        memmove(el->frame_list + start,
                el->frame_list + end + 1,
                (size_t)(shifted * sizeof(uint64_t)));
        veejay_memcpy(el->frame_list + final_start,
                      block,
                      (size_t)(length * sizeof(uint64_t)));
    }

    free(block);

    settings = (video_playback_setup*)info->settings;
    veejay_video_mapping_publish(info, final_start);
    atomic_store_long_long(&settings->current_frame_num, final_start);

    veejay_msg(VEEJAY_MSG_DEBUG,
               "Moved inclusive EDL range %ld-%ld to insertion boundary %ld (new start %ld)",
               start, end, destination, final_start);
    return 1;
}

int veejay_edit_addmovie_sample(veejay_t * info, char *movie, int id )
{
	char *files[1];

	files[0] = strdup(movie);
	sample_info *sample = NULL;
	editlist *sample_edl = NULL;
	// if sample exists, get it for update
	if(sample_exists(id) )
		sample = sample_get(id);

	// if sample exists, it could have a edit list */
	if( sample )
	{
		if( !sample_usable_edl( id ) )
		{
			veejay_msg(VEEJAY_MSG_DEBUG, "Sample %d is a picture", id );
			if(files[0])
				free(files[0]);
			return -1;
		}

		sample_edl = sample_get_editlist( id );
	}

	// if both, append it to sample's edit list
	if(sample_edl && sample)
	{
		int real_start = 0;
		int real_end = 0;

		if(sample_get_el_position(id, &real_start, &real_end) != 1)
		{
			veejay_msg(VEEJAY_MSG_ERROR, "Unable to read real sample range for sample %d", id);
			if(files[0])
				free(files[0]);
			return -1;
		}

		veejay_msg(VEEJAY_MSG_DEBUG, "Adding video file to existing sample %d", id );
		long endpos = real_end;
		
		int res = veejay_edit_addmovie( info, sample_edl, movie, endpos );

		if(files[0]) 
			free(files[0]);

		if( res > 0 ) {
			sample_set_endframe( id, sample_edl->total_frames );
			veejay_msg(VEEJAY_MSG_DEBUG, "Sample %d new ending position is %ld",id, sample_edl->video_frames );
			return id;
		}
		return -1;
	}

	// create initial edit list for sample (is currently playing)
	if(!sample_edl) 
		sample_edl = vj_el_init_with_args( files,1,info->preserve_pathnames,info->auto_deinterlace,0,
				info->edit_list->video_norm , info->pixel_format, info->video_output_width, info->video_output_height);
	// if that fails, bye
	if(!sample_edl)
	{
		veejay_msg(0, "Error while creating EDL");
		if(files[0]) free(files[0]);

		return -1;
	}

	vj_cache_print_status();

	// check audio properties 
	if( info->edit_list->has_audio && info->audio == AUDIO_PLAY ) {
		if(sample_edl->has_audio)
			vj_el_retarget_audio(sample_edl,
				info->edit_list->audio_rate,
				info->edit_list->audio_chans,
				info->edit_list->audio_bits);

		if( sample_edl->audio_rate != info->edit_list->audio_rate ||
		    sample_edl->audio_chans != info->edit_list->audio_chans ||
		    sample_edl->audio_bits != info->edit_list->audio_bits ||
		    sample_edl->audio_bps != info->edit_list->audio_bps ) {

			veejay_msg(VEEJAY_MSG_WARNING, "Silencing this sample (mismatching audio properties)" );
			sample_edl->has_audio = 0;
			sample_edl->audio_chans = 0;
			sample_edl->audio_rate = 0;
			sample_edl->audio_bps = 0;
			sample_edl->audio_bits = 0;
		}
	}


	// the sample is not there yet,create it
	if(!sample)
	{
		sample = sample_skeleton_new( 0, sample_edl->total_frames );
		if(sample)
		{
			sample->edit_list = sample_edl;
			sample_store(sample,0);
		//	sample->speed = info->settings->current_playback_speed;
			veejay_msg(VEEJAY_MSG_INFO,"Created new sample %d from file %s",sample->sample_id,	files[0]);
		}
		else {
			veejay_msg(VEEJAY_MSG_ERROR,"Failed to create new sample from file '%s'", files[0]);
			if(files[0])
				free(files[0]);
			return -1;
		}
	}

  char* sample_name;
  if(!vj_get_sample_display_name(&sample_name, files[0])){
    veejay_msg(VEEJAY_MSG_ERROR,"Failed to create new sample filename for '%s'", files[0]);
  } else {
    sample_set_description(sample->sample_id, sample_name);
    free (sample_name);
  }

	// free temporary values
   	if(files[0]) free(files[0]);

    return sample->sample_id;
}

int veejay_edit_addmovie(veejay_t * info, editlist *el, char *movie, long start )
{
	video_playback_setup *settings =
		(video_playback_setup *) info->settings;
	uint64_t i;
	long n;
	uint64_t c = el->video_frames;
	if( el->is_empty )
		c = (c >= 2) ? c - 2 : 0;

	n = open_video_file(movie, el, info->preserve_pathnames, info->auto_deinterlace,1,
		info->edit_list->video_norm, get_ffmpeg_pixfmt(info->pixel_format), info->video_output_width, info->video_output_height );

	if (n < 0)
	{
		veejay_msg(VEEJAY_MSG_ERROR,"Error adding file '%s' to EDL", movie );
		return 0;
	}

	/* build the new list aside and publish it: the audio and render threads
	   keep reading the current one meanwhile */
	uint64_t *frame_list = (uint64_t *) vj_malloc((c + el->num_frames[n])*sizeof(uint64_t));
	if (frame_list==NULL)
	{
		/* the editlist is in use: keep it as it is */
		veejay_msg(VEEJAY_MSG_ERROR, "Insufficient memory to allocate frame_list");
		return 0;
	}
	if (c > 0 && el->frame_list)
		veejay_memcpy(frame_list, el->frame_list, (size_t)(c * sizeof(uint64_t)));

	for (i = 0; i < (uint64_t) el->num_frames[n]; i++)
	{
		frame_list[c ++] = EL_ENTRY(n, i);
	}

	vj_el_publish_frame_list(el, frame_list, c);
	atomic_store_long_long(&settings->min_frame_num, 0);
	atomic_store_long_long(&settings->max_frame_num, (long long) el->total_frames);

	return 1;
}

int veejay_toggle_audio(veejay_t * info, int audio)
{
    video_playback_setup *settings =
	(video_playback_setup *) info->settings;
    editlist *el = info->current_edit_list;
    int old_mute;
    int new_mute;
    int dir;

    (void) audio;

    (void)el;

    old_mute = atomic_load_int(&settings->audio_mute) ? 1 : 0;
    new_mute = old_mute ? 0 : 1;

    atomic_store_int(&settings->audio_mute, new_mute);

    dir = playback_dir(atomic_load_int(&settings->current_playback_speed));
    atomic_store_int(&settings->audio_slice, 0);
    atomic_store_int(&settings->audio_slice_len, settings->sfd > 0 ? settings->sfd : 1);
    settings->audio_last_stretched_samples = 0;

#ifdef HAVE_JACK

    vj_perform_audio_source_transition_guard_ex(2,
                                                new_mute ? "mute-on" : "mute-off",
                                                atomic_load_int(&settings->record_audio_source),
                                                atomic_load_int(&settings->record_audio_source),
                                                atomic_load_int(&settings->audio_sync.mode),
                                                new_mute);

    if(new_mute)
        vj_jack_set_input_passthrough(0);
#endif

    vj_perform_initiate_edge_change(
        info,
        new_mute ? AUDIO_EDGE_SILENCE : AUDIO_EDGE_JUMP,
        new_mute ? dir : 0,
        new_mute ? 0 : dir
    );

    veejay_msg(VEEJAY_MSG_DEBUG,
               "Audio playback was %s; edge=%s",
               new_mute ? "muted" : "unmuted",
               new_mute ? "silence" : "jump");
 
    return 1;
}


#ifdef HAVE_JACK
static int veejay_audio_sync_wav_plain_limit_ms(veejay_t *info);
static int veejay_audio_sync_validate_wav_path(const char *path, struct stat *st)
{
    struct stat local_st;

    if(!path || !path[0]) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] rejected request: empty path");
        return 0;
    }

    if(!st)
        st = &local_st;

    if(stat(path, st) != 0) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] path validation failed: '%s': %s",
                   path,
                   strerror(errno));
        return 0;
    }

    if(!S_ISREG(st->st_mode)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] path validation failed: '%s' is not a regular file",
                   path);
        return 0;
    }

    if(access(path, R_OK) != 0) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] path validation failed: '%s' is not readable: %s",
                   path,
                   strerror(errno));
        return 0;
    }

    if(st->st_size < 44) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] path validation failed: '%s' is too small to be a PCM WAV (%lld bytes)",
                   path,
                   (long long)st->st_size);
        return 0;
    }

    return 1;
}


/*
 * Header of each stored slot, as VIMS_AUDIO_SYNC_WAV_SLOT_INFO reports it.
 * Filled when a slot is stored, dropped when it is cleared or replaced.
 * A query checks the file again at most once per second per slot (one
 * stat, plus a header parse only when size or modification time changed),
 * so polling the slot table costs no file I/O on the VIMS thread.
 * Only used from the VIMS thread.
 */
#define VEEJAY_WAV_SLOT_RECHECK_MS 1000

typedef struct {
    int valid;
    int exists;
    int playable;
    long long size;
    long long mtime_ns;
    long long checked_ms;
    vj_audio_wav_info_t wav;
    char path[sizeof(((vj_audio_sync_wav_profile_t*)0)->path)];
} veejay_wav_slot_cache_t;

static veejay_wav_slot_cache_t veejay_wav_slot_cache_[VJ_AUDIO_SYNC_WAV_PROFILES];

static void veejay_wav_slot_cache_forget(int profile)
{
    if(profile >= 1 && profile <= VJ_AUDIO_SYNC_WAV_PROFILES)
        veejay_wav_slot_cache_[profile - 1].valid = 0;
}

static void veejay_wav_slot_cache_store(int profile,
                                        const char *path,
                                        const struct stat *st,
                                        const vj_audio_wav_info_t *wav,
                                        int playable)
{
    veejay_wav_slot_cache_t *c;

    if(profile < 1 || profile > VJ_AUDIO_SYNC_WAV_PROFILES)
        return;

    c = &veejay_wav_slot_cache_[profile - 1];
    c->valid = 1;
    c->exists = st ? 1 : 0;
    c->playable = playable;
    c->size = st ? (long long)st->st_size : 0;
    c->mtime_ns = st ? ((long long)st->st_mtim.tv_sec * 1000000000LL + (long long)st->st_mtim.tv_nsec) : 0;
    c->checked_ms = monotonic_now_ms();
    c->wav = *wav;
    snprintf(c->path, sizeof(c->path), "%s", path);
}

static const veejay_wav_slot_cache_t *veejay_wav_slot_cache_get(int profile, const char *path)
{
    veejay_wav_slot_cache_t *c = &veejay_wav_slot_cache_[profile - 1];
    long long now = monotonic_now_ms();
    struct stat st;

    if(c->valid && strcmp(c->path, path) == 0 &&
       now - c->checked_ms < VEEJAY_WAV_SLOT_RECHECK_MS)
        return c;

    if(stat(path, &st) != 0) {
        if(!c->valid || strcmp(c->path, path) != 0) {
            vj_audio_wav_info_t none;
            memset(&none, 0, sizeof(none));
            veejay_wav_slot_cache_store(profile, path, NULL, &none, 0);
        }
        c->exists = 0;
        c->playable = 0;
        c->checked_ms = now;
        return c;
    }

    if(c->valid && c->exists && strcmp(c->path, path) == 0 &&
       c->size == (long long)st.st_size &&
       c->mtime_ns == ((long long)st.st_mtim.tv_sec * 1000000000LL + (long long)st.st_mtim.tv_nsec)) {
        c->checked_ms = now;
        return c;
    }

    {
        vj_audio_wav_info_t wav;
        int playable = vj_audio_wav_probe(path, &wav);
        veejay_wav_slot_cache_store(profile, path, &st, &wav, playable);
    }
    return c;
}

/*
 * Parses the WAV header and logs why a file cannot be played.
 * Returns 1 when the sync provider can play the file.
 */
static int veejay_audio_sync_check_wav_format(const char *path,
                                              vj_audio_wav_info_t *info,
                                              const char *what)
{
    if(vj_audio_wav_probe(path, info))
        return 1;

    veejay_msg(VEEJAY_MSG_ERROR,
               "[AUDIO-SYNC][%s] '%s' cannot be played: %s",
               what,
               path,
               info->reason[0] ? info->reason : "not a supported WAV file");
    return 0;
}

static int veejay_audio_sync_sanitize_profile(int profile)
{
    if(profile < 1)
        return 0;
    if(profile > VJ_AUDIO_SYNC_WAV_PROFILES)
        return 0;
    return profile;
}

int veejay_audio_sync_wav_profile_set(veejay_t *info, int profile, const char *path, int loop)
{
    video_playback_setup *settings;
    vj_audio_sync_wav_profile_t *p;
    vj_audio_wav_info_t wav;
    struct stat st;
    char format_name[64];
    int requested = profile;
    int length_ms;

    profile = veejay_audio_sync_sanitize_profile(profile);
    if(profile <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC][PROFILE] invalid WAV profile slot %d (use 1-%d)",
                   requested,
                   VJ_AUDIO_SYNC_WAV_PROFILES);
        return -1;
    }

    if(!veejay_audio_sync_validate_wav_path(path, &st))
        return -1;

    if(!veejay_audio_sync_check_wav_format(path, &wav, "PROFILE"))
        return -1;

    length_ms = wav.length_ms > 2147483647LL ? 2147483647 : (int)wav.length_ms;

    settings = info->settings;
    p = &settings->audio_sync_wav_profiles[profile - 1];

    {
        const veejay_wav_slot_cache_t *c = &veejay_wav_slot_cache_[profile - 1];
        long long mtime_ns = (long long)st.st_mtim.tv_sec * 1000000000LL + (long long)st.st_mtim.tv_nsec;

        /* the peaks of a slot stay cached while it holds the same file */
        if(!p->used || strcmp(p->path, path) != 0 || !c->valid || !c->exists ||
           strcmp(c->path, path) != 0 || c->size != (long long)st.st_size ||
           c->mtime_ns != mtime_ns)
            vj_audio_peaks_slot_forget(profile);
    }
    veejay_wav_slot_cache_store(profile, path, &st, &wav, 1);

    p->used = 1;
    p->loop = loop ? 1 : 0;
    p->length_ms = length_ms;
    snprintf(p->path, sizeof(p->path), "%s", path);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC][PROFILE] slot %d = %s loop=%d length=%dms size=%lld path='%s'",
               profile,
               vj_audio_wav_format_name(&wav, format_name, sizeof(format_name)),
               p->loop,
               length_ms,
               (long long)st.st_size,
               path);
    return 1;
}

int veejay_audio_sync_wav_profile_clear(veejay_t *info, int profile)
{
    video_playback_setup *settings;

    profile = veejay_audio_sync_sanitize_profile(profile);
    if(profile <= 0)
        return -1;

    settings = info->settings;
    settings->audio_sync_wav_profiles[profile - 1].used = 0;
    settings->audio_sync_wav_profiles[profile - 1].loop = 0;
    settings->audio_sync_wav_profiles[profile - 1].length_ms = 0;
    settings->audio_sync_wav_profiles[profile - 1].path[0] = '\0';

    veejay_wav_slot_cache_forget(profile);
    vj_audio_peaks_slot_forget(profile);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC][PROFILE] cleared slot %d",
               profile);
    return 1;
}

/* copies slot `profile`; returns 1 when the slot holds a file */
int veejay_audio_sync_wav_profile_get(veejay_t *info, int profile, int *loop, char *path, size_t path_len)
{
    const vj_audio_sync_wav_profile_t *p;

    if(path && path_len > 0)
        path[0] = '\0';
    if(loop)
        *loop = 0;

    profile = veejay_audio_sync_sanitize_profile(profile);
    if(profile <= 0 || !info || !info->settings)
        return 0;

    p = &info->settings->audio_sync_wav_profiles[profile - 1];
    if(!p->used || !p->path[0])
        return 0;

    if(loop)
        *loop = p->loop;
    if(path && path_len > 0)
        snprintf(path, path_len, "%s", p->path);
    return 1;
}

int veejay_audio_sync_wav_slot_mask(veejay_t *info)
{
    int mask = 0;

    if(!info || !info->settings)
        return 0;

    for(int i = 0; i < VJ_AUDIO_SYNC_WAV_PROFILES; i++) {
        if(info->settings->audio_sync_wav_profiles[i].used &&
           info->settings->audio_sync_wav_profiles[i].path[0])
            mask |= (1 << i);
    }
    return mask;
}

/*
 * VIMS_AUDIO_SYNC_WAV_SLOT_INFO payload, one line per slot 1..4:
 *   <slot> <used> <length_ms> <rate> <channels> <bits> <playable> <path_len> <path>
 * The header comes from the slot cache, which notices a file that was
 * replaced or removed after it was stored within a second.
 */
char *veejay_audio_sync_wav_slot_info(veejay_t *info)
{
    size_t cap = 64;
    size_t len = 0;
    char *buf;

    for(int i = 0; i < VJ_AUDIO_SYNC_WAV_PROFILES; i++)
        cap += 96 + strlen(info->settings->audio_sync_wav_profiles[i].path);

    buf = (char*)vj_calloc(cap);
    if(!buf)
        return NULL;

    for(int i = 0; i < VJ_AUDIO_SYNC_WAV_PROFILES; i++) {
        const vj_audio_sync_wav_profile_t *p = &info->settings->audio_sync_wav_profiles[i];
        int n;

        if(p->used && p->path[0]) {
            const veejay_wav_slot_cache_t *c = veejay_wav_slot_cache_get(i + 1, p->path);
            const vj_audio_wav_info_t *wav = &c->wav;
            long long length_ms = wav->is_wav ? wav->length_ms : (long long)p->length_ms;

            n = snprintf(buf + len, cap - len, "%s%d 1 %lld %d %d %d %d %zu %s",
                         i > 0 ? "\n" : "",
                         i + 1,
                         length_ms,
                         wav->is_wav ? wav->sample_rate : 0,
                         wav->is_wav ? wav->channels : 0,
                         wav->is_wav ? wav->bits : 0,
                         (c->exists && c->playable) ? 1 : 0,
                         strlen(p->path),
                         p->path);
        }
        else {
            n = snprintf(buf + len, cap - len, "%s%d 0 0 0 0 0 0 0 ",
                         i > 0 ? "\n" : "",
                         i + 1);
        }

        if(n < 0 || (size_t)n >= cap - len) {
            free(buf);
            return NULL;
        }
        len += (size_t)n;
    }

    return buf;
}

void veejay_audio_sync_wav_slot_peaks(veejay_t *info,
                                      int profile,
                                      long long from_ms,
                                      long long to_ms,
                                      int buckets,
                                      vj_audio_peaks_result_t *res)
{
    char path[sizeof(((vj_audio_sync_wav_profile_t*)0)->path)];

    profile = veejay_audio_sync_sanitize_profile(profile);
    if(profile <= 0 || !veejay_audio_sync_wav_profile_get(info, profile, NULL, path, sizeof(path)))
        path[0] = '\0';

    vj_audio_peaks_slot_query(profile, path, from_ms, to_ms, buckets, res);
}

static int veejay_audio_sync_wav_profile_arm(veejay_t *info,
                                             int profile,
                                             int mode,
                                             long start_ms)
{
    video_playback_setup *settings;
    vj_audio_sync_wav_profile_t *p;
    int limit_ms;
    int enable_rc;

    profile = veejay_audio_sync_sanitize_profile(profile);
    if(profile <= 0)
        return -1;

    settings = info->settings;
    p = &settings->audio_sync_wav_profiles[profile - 1];
    if(!p->used || !p->path[0]) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][PROFILE] slot %d is empty",
                   profile);
        return -1;
    }

    if(veejay_audio_sync_thread_disabled(settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][PROFILE] request ignored; audio sync/control thread is disabled");
        return -1;
    }

    if(mode <= VJ_AUDIO_SYNC_MODE_OFF || mode > VJ_AUDIO_SYNC_MODE_MAX)
        mode = VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY;

    if(start_ms < 0)
        start_ms = 0;

    limit_ms = p->loop ? 0 : veejay_audio_sync_wav_plain_limit_ms(info);

    /* from here on the engine is the route's */
    veejay_audio_sync_route_borrow(info);
    veejay_audio_sync_thread_startup(info);
    vj_audio_sync_set_mode(&settings->audio_sync, mode);
    if(mode == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN)
        vj_audio_sync_set_target_mode(&settings->audio_sync,
                                      VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP);

    if(!vj_audio_sync_set_source_wav_limited_at(&settings->audio_sync,
                                                p->path,
                                                p->loop,
                                                limit_ms,
                                                start_ms))
    {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][PROFILE] failed to arm slot=%d mode=%d start=%ldms path='%s'",
                   profile,
                   mode,
                   start_ms,
                   p->path);
        return -1;
    }

    /* the renderer starts the stream at start_ms once its first audio is
       read, counting on the time that took */
    vj_audio_sync_wav_seek(&settings->audio_sync, start_ms, VJ_AUDIO_SYNC_SEEK_FRESH);
    atomic_add_fetch_old_int(&settings->audio_wav_arm_seq, 1);

    enable_rc = vj_audio_sync_enable(&settings->audio_sync);
    if(enable_rc <= 0)
        return -1;

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC][PROFILE] armed slot=%d mode=%d loop=%d start=%ldms path='%s'",
               profile,
               mode,
               p->loop,
               start_ms,
               p->path);
    return 1;
}

/*
 * The global default: the audio sync engine as the global audio commands
 * (VIMS_AUDIO_SYNC_STATUS, _MODE, _JACK, _WAV) left it. A sample route
 * borrows the engine while its sample plays; when the route stops applying
 * the default comes back. A WAV default resumes where it would be had it
 * played on (looping WAVs wrap). No default (the engine was never set up,
 * or was switched off): the engine is switched off and each sample plays
 * its own audio.
 */
static void veejay_audio_sync_default_capture(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    vj_audio_sync_shared_t *s = &settings->audio_sync;
    vj_audio_sync_default_t *d = &settings->audio_sync_default;
    int pos;

    veejay_audio_route_lock();

    d->enabled = vj_audio_sync_is_enabled(s);
    d->mode = atomic_load_int(&s->mode);
    d->source = atomic_load_int(&s->source);
    d->target_mode = vj_audio_sync_get_target_mode(s);
    d->channels = atomic_load_int(&s->input_channels_request);
    d->loop = atomic_load_int(&s->wav_loop);
    strncpy(d->path, s->wav_path, sizeof(d->path) - 1);
    d->path[sizeof(d->path) - 1] = '\0';

    pos = vj_audio_sync_wav_audible_ms(s, 250);
    if(pos < 0)
        pos = atomic_load_int(&s->wav_start_ms);
    d->wav_ms = pos;
    d->stamp_ms = veejay_audio_route_now_ms();
    d->valid = 1;

    veejay_audio_route_unlock();
}

static void veejay_audio_sync_default_restore(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    vj_audio_sync_shared_t *s = &settings->audio_sync;
    const vj_audio_sync_default_t *d = &settings->audio_sync_default;

    settings->audio_sync_route_borrowed = 0;

    if(!d->valid || !d->enabled || d->mode == VJ_AUDIO_SYNC_MODE_OFF ||
       (d->source == VJ_AUDIO_SYNC_SOURCE_WAV_FILE && !d->path[0]) ||
       (d->source != VJ_AUDIO_SYNC_SOURCE_WAV_FILE && d->source != VJ_AUDIO_SYNC_SOURCE_JACK))
    {
        veejay_audio_sync_leave_external_playback(info);
        veejay_msg(VEEJAY_MSG_DEBUG, "[AUDIO-ROUTE] released; global default: engine off");
        return;
    }

    if(veejay_audio_sync_mode_is_playback(atomic_load_int(&s->mode)) &&
       vj_audio_sync_is_enabled(s) &&
       vj_perform_audio_source_transition_guard_pending() <= 0)
        vj_perform_audio_source_transition_guard_ex(4,
                                                    "route-release",
                                                    atomic_load_int(&settings->record_audio_source),
                                                    atomic_load_int(&settings->record_audio_source),
                                                    atomic_load_int(&s->mode),
                                                    atomic_load_int(&settings->audio_mute));

    vj_audio_sync_set_mode(s, d->mode);
    vj_audio_sync_set_target_mode(s, d->target_mode);

    if(d->source == VJ_AUDIO_SYNC_SOURCE_WAV_FILE) {
        long ms = d->wav_ms;
        int limit_ms = d->loop ? 0 : veejay_audio_sync_wav_plain_limit_ms(info);

        if(veejay_audio_sync_mode_is_playback(d->mode))
            ms += veejay_audio_route_now_ms() - d->stamp_ms;
        if(ms < 0)
            ms = 0;

        vj_jack_set_input_passthrough(0);
        vj_audio_sync_set_source_wav_limited_at(s, d->path, d->loop, limit_ms, ms);
        vj_audio_sync_wav_seek(s, ms, VJ_AUDIO_SYNC_SEEK_FRESH);
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[AUDIO-ROUTE] released; global default: WAV mode=%d at %ldms '%s'",
                   d->mode, ms, d->path);
    }
    else {
        vj_audio_sync_set_source_jack(s, d->channels);
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[AUDIO-ROUTE] released; global default: JACK mode=%d", d->mode);
    }

    vj_audio_sync_enable(s);
}

/*
 * Ends the sample route that borrowed the engine: sample_id 0 ends any,
 * otherwise only the route of that sample. Returns 1 when a route ended.
 */
static int veejay_audio_sync_sample_release_external(veejay_t *info, int sample_id)
{
    video_playback_setup *settings;
    int was_bound;

    settings = info->settings;

    veejay_audio_route_lock();

    if(sample_id <= 0 || settings->audio_sync_sample_bound_id == sample_id) {
        was_bound = (settings->audio_sync_sample_bound_id != 0 ||
                     settings->audio_sync_route_borrowed);

        settings->audio_sync_sample_bound_id = 0;
        settings->audio_sync_sample_bound_source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
        settings->audio_sync_sample_bound_profile = 0;
        settings->audio_sync_sample_bound_mode = SAMPLE_AUDIO_SYNC_OFF;
        atomic_store_int(&settings->audio_wav_route_audible, 0);

        if(was_bound)
            veejay_audio_sync_default_restore(info);

        veejay_audio_route_unlock();
        return 1;
    }

    veejay_audio_route_unlock();
    return 0;
}

/* a route is about to borrow the engine: remember what it borrows from.
   Only the first borrow captures: after an arm that failed the engine is
   half way to the route and no longer the default, and while one route
   hands over to the next the engine is the route's. */
static void veejay_audio_sync_route_borrow(veejay_t *info)
{
    video_playback_setup *settings = info->settings;

    if(settings->audio_sync_sample_bound_id == 0 && !settings->audio_sync_route_borrowed)
        veejay_audio_sync_default_capture(info);
    settings->audio_sync_route_borrowed = 1;
}

static int veejay_audio_sync_jack_profile_arm(veejay_t *info, int mode)
{
    if(veejay_audio_sync_thread_disabled(info->settings))
        return -1;
    veejay_audio_sync_route_borrow(info);
    return veejay_audio_sync_set_external_jack(info,
                                               veejay_sample_audio_sync_mode_to_vj_mode(mode),
                                               2);
}

static long veejay_audio_sync_sample_start_ms(veejay_t *info,
                                              long current_frame,
                                              long video_anchor,
                                              long wav_anchor_ms,
                                              int delta_frames,
                                              int use_delta)
{
    double fps = veejay_track_align_media_fps(info);
    double frame_delta;
    long start_ms;

    if(fps <= 0.0)
        fps = 25.0;

    frame_delta = (double)(current_frame - video_anchor);
    start_ms = wav_anchor_ms + (long)((frame_delta * 1000.0 / fps) + (frame_delta >= 0.0 ? 0.5 : -0.5));

    if(use_delta && delta_frames != 0)
        start_ms -= (long)(((double)delta_frames * 1000.0 / fps) + (delta_frames >= 0 ? 0.5 : -0.5));

    if(start_ms < 0)
        start_ms = 0;

    return start_ms;
}

static long veejay_audio_sync_sample_start_frame(veejay_t *info,
                                                 long video_anchor,
                                                 long wav_anchor_ms,
                                                 int delta_frames,
                                                 int use_delta)
{
    (void)info;
    (void)wav_anchor_ms;
    (void)delta_frames;
    (void)use_delta;

    return video_anchor;
}

static int veejay_audio_sync_activate_sample_profile_locked(veejay_t *info,
                                                            int sample_id,
                                                            long current_frame,
                                                            int force);

static int veejay_audio_sync_activate_sample_profile(veejay_t *info,
                                                     int sample_id,
                                                     long current_frame,
                                                     int force)
{
    int rc;
    veejay_audio_route_lock();
    rc = veejay_audio_sync_activate_sample_profile_locked(info, sample_id, current_frame, force);
    veejay_audio_route_unlock();
    return rc;
}

static int veejay_audio_sync_activate_sample_profile_locked(veejay_t *info,
                                                            int sample_id,
                                                            long current_frame,
                                                            int force)
{
    int source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int profile = 0;
    int mode = SAMPLE_AUDIO_SYNC_OFF;
    long video_anchor = 0;
    long wav_anchor_ms = 0;
    int delta_frames = 0;
    int confidence = 0;
    int sync_mode;
    long start_ms;
    int rc;

    (void)force;

    if(sample_id <= 0)
        return 0;

    if(!sample_get_audio_sync_profile(sample_id,
                                      &source,
                                      &profile,
                                      &mode,
                                      &video_anchor,
                                      &wav_anchor_ms,
                                      &delta_frames,
                                      &confidence))
        return 0;

    if(!force &&
       (source == SAMPLE_AUDIO_SYNC_SOURCE_WAV || source == SAMPLE_AUDIO_SYNC_SOURCE_JACK) &&
       mode != SAMPLE_AUDIO_SYNC_OFF &&
       info->settings->audio_sync_sample_bound_id == sample_id &&
       info->settings->audio_sync_sample_bound_source == source &&
       info->settings->audio_sync_sample_bound_profile == profile &&
       info->settings->audio_sync_sample_bound_mode == mode &&
       vj_audio_sync_is_enabled(&info->settings->audio_sync) &&
       atomic_load_int(&info->settings->audio_sync.source) ==
            (source == SAMPLE_AUDIO_SYNC_SOURCE_WAV ? VJ_AUDIO_SYNC_SOURCE_WAV_FILE : VJ_AUDIO_SYNC_SOURCE_JACK))
    {
        int live_mode = atomic_load_int(&info->settings->audio_sync.mode);
        int want_mode = veejay_sample_audio_sync_mode_to_vj_mode(mode);

        if(live_mode == want_mode ||
           (want_mode == VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY && live_mode == VJ_AUDIO_SYNC_MODE_MONITOR))
            return 0;
    }

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL || mode == SAMPLE_AUDIO_SYNC_OFF)
        return veejay_audio_sync_sample_release_external(info, sample_id);

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_SILENCE)
        return veejay_audio_sync_sample_release_external(info, sample_id);

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_JACK) {
        rc = veejay_audio_sync_jack_profile_arm(info, mode);
        if(rc > 0) {
            info->settings->audio_sync_sample_bound_id = sample_id;
            info->settings->audio_sync_sample_bound_source = source;
            info->settings->audio_sync_sample_bound_profile = 0;
            info->settings->audio_sync_sample_bound_mode = mode;
        }
        return rc;
    }

    if(source != SAMPLE_AUDIO_SYNC_SOURCE_WAV || profile <= 0)
        return 0;

    sync_mode = veejay_sample_audio_sync_mode_to_vj_mode(mode);

    {
        int use_delta = (veejay_sample_audio_sync_mode_is_track_align(mode) && confidence > 0);
        long start_frame = veejay_audio_sync_sample_start_frame(info,
                                                               video_anchor,
                                                               wav_anchor_ms,
                                                               delta_frames,
                                                               use_delta);

        /* before the switch frame the sample plays its own audio; the WAV
           is armed at the switch frame's position and waits there */
        if((current_frame + VJ_SAMPLE_AUDIO_SYNC_START_HARDCUT_PREROLL_FRAMES) < start_frame) {
            veejay_msg(VEEJAY_MSG_DEBUG,
                       "[AUDIO-SYNC][SAMPLE] WAV sample=%d profile=%d mode=%d frame=%ld waits for start-frame=%ld",
                       sample_id,
                       profile,
                       mode,
                       current_frame,
                       start_frame);
            current_frame = start_frame;
        }

        start_ms = veejay_audio_sync_sample_start_ms(info,
                                                    current_frame,
                                                    video_anchor,
                                                    wav_anchor_ms,
                                                    delta_frames,
                                                    use_delta);
    }

    rc = veejay_audio_sync_wav_profile_arm(info, profile, sync_mode, start_ms);
    if(rc > 0) {
        info->settings->audio_sync_sample_bound_id = sample_id;
        info->settings->audio_sync_sample_bound_source = source;
        info->settings->audio_sync_sample_bound_profile = profile;
        info->settings->audio_sync_sample_bound_mode = mode;
    }
    return rc;
}

static int veejay_audio_sync_current_sample_profile_mode(veejay_t *info, int *sample_id, int *source, int *profile)
{
    int src = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int p = 0;
    int mode = SAMPLE_AUDIO_SYNC_OFF;
    long video_anchor = 0;
    long wav_anchor_ms = 0;
    int delta = 0;
    int conf = 0;
    int id;

    if(sample_id)
        *sample_id = 0;
    if(source)
        *source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    if(profile)
        *profile = 0;

    if(!info->uc || info->uc->playback_mode != VJ_PLAYBACK_MODE_SAMPLE)
        return SAMPLE_AUDIO_SYNC_OFF;

    id = info->uc->sample_id;
    if(id <= 0)
        return SAMPLE_AUDIO_SYNC_OFF;

    if(!sample_get_audio_sync_profile(id, &src, &p, &mode, &video_anchor, &wav_anchor_ms, &delta, &conf))
        return SAMPLE_AUDIO_SYNC_OFF;

    if(src == SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL || mode == SAMPLE_AUDIO_SYNC_OFF)
        return SAMPLE_AUDIO_SYNC_OFF;

    if(sample_id)
        *sample_id = id;
    if(source)
        *source = src;
    if(profile)
        *profile = p;

    return mode;
}

/* 1 when the engine plays the WAV of slot `profile` in the mode a route
   with sample mode `mode` wants */
static int veejay_audio_sync_engine_has_wav_route(veejay_t *info, int profile, int mode)
{
    video_playback_setup *settings = info->settings;
    const vj_audio_sync_wav_profile_t *p;
    int live_mode;
    int want_mode;

    if(profile <= 0 || profile > VJ_AUDIO_SYNC_WAV_PROFILES)
        return 0;
    p = &settings->audio_sync_wav_profiles[profile - 1];

    if(!vj_audio_sync_is_enabled(&settings->audio_sync) ||
       atomic_load_int(&settings->audio_sync.source) != VJ_AUDIO_SYNC_SOURCE_WAV_FILE ||
       atomic_load_int(&settings->audio_sync.wav_loop) != (p->loop ? 1 : 0) ||
       strncmp(settings->audio_sync.wav_path, p->path, sizeof(settings->audio_sync.wav_path)) != 0)
        return 0;

    live_mode = atomic_load_int(&settings->audio_sync.mode);
    want_mode = veejay_sample_audio_sync_mode_to_vj_mode(mode);
    return live_mode == want_mode;
}

static int veejay_audio_sync_sample_seek_rearm_locked(veejay_t *info, int sample_id, long target_frame, const char *reason);

/*
 * The sample transport jumped (seek, sample start, edit of the route) or a
 * route must be (re)armed. A WAV route that is bound and playing is
 * re-seated without reopening: the next output block starts at the WAV
 * position the anchor pair gives for the frame (see
 * veejay_audio_sync_route_tick). Otherwise the route is armed there.
 */
int vj_perform_audio_sync_sample_seek_rearm(veejay_t *info, int sample_id, long target_frame, const char *reason)
{
    int rc;
    veejay_audio_route_lock();
    rc = veejay_audio_sync_sample_seek_rearm_locked(info, sample_id, target_frame, reason);
    veejay_audio_route_unlock();
    return rc;
}

/* the audio producer: as above, but without waiting for the route lock.
   Returns -2 when another thread holds it; the caller tries again with its
   next block. */
int vj_perform_audio_sync_sample_seek_rearm_try(veejay_t *info, int sample_id, long target_frame, const char *reason)
{
    int rc;
    if(!veejay_audio_route_trylock())
        return -2;
    rc = veejay_audio_sync_sample_seek_rearm_locked(info, sample_id, target_frame, reason);
    veejay_audio_route_unlock();
    return rc;
}

static int veejay_audio_sync_sample_seek_rearm_locked(veejay_t *info, int sample_id, long target_frame, const char *reason)
{
    int source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int profile = 0;
    int mode = SAMPLE_AUDIO_SYNC_OFF;
    long video_anchor = 0;
    long wav_anchor_ms = 0;
    int delta_frames = 0;
    int confidence = 0;
    long start_ms;
    int sync_mode;
    int rc;

    if(sample_id == 0 && info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        sample_id = info->uc->sample_id;

    if(sample_id <= 0 || !sample_exists(sample_id))
        return -1;

    /* audio sync was switched off while this sample plays */
    if(veejay_audio_sync_route_suspended(info, sample_id))
        return 0;

    if(!sample_get_audio_sync_profile(sample_id,
                                      &source,
                                      &profile,
                                      &mode,
                                      &video_anchor,
                                      &wav_anchor_ms,
                                      &delta_frames,
                                      &confidence))
        return -1;

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL || mode == SAMPLE_AUDIO_SYNC_OFF) {
        if(info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE && info->uc->sample_id == sample_id)
            veejay_audio_sync_sample_release_external(info, sample_id);
        return 0;
    }

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_SILENCE) {
        if(info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE && info->uc->sample_id == sample_id)
            veejay_audio_sync_sample_release_external(info, sample_id);
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[AUDIO-SYNC][SAMPLE-SEEK] sample=%d source=silence mode=%d reason=%s frame=%ld",
                   sample_id,
                   mode,
                   reason ? reason : "seek",
                   target_frame);
        return 0;
    }

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_JACK) {
        if(info->settings->audio_sync_sample_bound_id != sample_id ||
           info->settings->audio_sync_sample_bound_source != source ||
           info->settings->audio_sync_sample_bound_mode != mode)
            return veejay_audio_sync_activate_sample_profile(info, sample_id, target_frame, 1);

        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[AUDIO-SYNC][SAMPLE-SEEK] sample=%d source=jack mode=%d reason=%s frame=%ld live-forward-only",
                   sample_id,
                   mode,
                   reason ? reason : "seek",
                   target_frame);
        return 0;
    }

    if(source != SAMPLE_AUDIO_SYNC_SOURCE_WAV || profile <= 0)
        return -1;

    /* the engine already streams this WAV in this mode (the same route, or
       another sample's route on the same slot): re-seat it */
    if(veejay_audio_sync_engine_has_wav_route(info, profile, mode)) {
        veejay_audio_sync_route_borrow(info);
        info->settings->audio_sync_sample_bound_id = sample_id;
        info->settings->audio_sync_sample_bound_source = source;
        info->settings->audio_sync_sample_bound_profile = profile;
        info->settings->audio_sync_sample_bound_mode = mode;
        atomic_add_fetch_old_int(&info->settings->audio_wav_reseat_seq, 1);
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "[AUDIO-SYNC][SAMPLE-SEEK] sample=%d source=wav profile=%d mode=%d reason=%s frame=%ld re-seat",
                   sample_id,
                   profile,
                   mode,
                   reason ? reason : "seek",
                   target_frame);
        return 1;
    }

    sync_mode = veejay_sample_audio_sync_mode_to_vj_mode(mode);

    {
        int use_delta = (veejay_sample_audio_sync_mode_is_track_align(mode) && confidence > 0);
        long start_frame = veejay_audio_sync_sample_start_frame(info,
                                                               video_anchor,
                                                               wav_anchor_ms,
                                                               delta_frames,
                                                               use_delta);

        /* before the switch frame the sample plays its own audio; the WAV
           is armed at the switch frame's position and waits there */
        if((target_frame + VJ_SAMPLE_AUDIO_SYNC_START_HARDCUT_PREROLL_FRAMES) < start_frame)
            target_frame = start_frame;

        start_ms = veejay_audio_sync_sample_start_ms(info,
                                                     target_frame,
                                                     video_anchor,
                                                     wav_anchor_ms,
                                                     delta_frames,
                                                     use_delta);
    }

    rc = veejay_audio_sync_wav_profile_arm(info, profile, sync_mode, start_ms);
    if(rc > 0) {
        info->settings->audio_sync_sample_bound_id = sample_id;
        info->settings->audio_sync_sample_bound_source = source;
        info->settings->audio_sync_sample_bound_profile = profile;
        info->settings->audio_sync_sample_bound_mode = mode;
        veejay_msg(VEEJAY_MSG_INFO,
                   "[AUDIO-SYNC][SAMPLE-SEEK] sample=%d source=wav profile=%d mode=%d reason=%s frame=%ld wav=%ldms",
                   sample_id,
                   profile,
                   mode,
                   reason ? reason : "seek",
                   target_frame,
                   start_ms);
    }

    return rc;
}


/*
 * WAV routes and the sample loop.
 *
 * A WAV route maps the sample onto the WAV through its anchor pair: frame
 * F plays WAV position E(F) = wav_anchor + (F - video_anchor) / fps (minus
 * the learned correction in Track Align). The WAV streams forward at its
 * own rate from where it was put; it is put back on the map, re-seated,
 * whenever the sample transport jumps:
 *
 *  - every loop edge of the sample: a normal loop wrapping in either
 *    direction, a marker loop, a ping-pong bounce (re-seated at the frame it
 *    turns on), a random loop jump; the frame repeat counter does not move
 *    the frame and re-seats nothing;
 *  - every seek: set frame, skip, go to start/end, sample (re)start,
 *    editing the route or its anchors.
 *
 * The output block for the landing frame starts at E(landing). In between
 * edges the WAV runs at 1x: at speed 1 it stays on the map, at other
 * speeds, in reverse, or with frame repeat, Clean Monitor (and Track
 * Align) let it run on at 1x and it drifts until the next edge, while
 * Trick-play reshapes the stream with the transport. Track Align snaps
 * that move the picture do not re-seat. Before the switch frame
 * (video_anchor) the sample plays its own audio and the WAV waits at
 * E(video_anchor); from the switch frame on it plays.
 *
 * A re-seat is served from audio already read, else from a cue the sync
 * thread pre-reads at the position the next edge will land on (the loop
 * start, or its end in reverse), so a loop wraps on the sample. The old
 * position fades out over 8 ms while the new one fades in. A jump the
 * cue did not predict (a random loop, a seek) waits for the disk and is
 * silent for that time, then starts where it would have been.
 *
 * The route is in force only while its sample plays: on leaving the
 * sample (another sample, a stream, plain mode, the route edited away) the
 * engine returns to the global default (veejay_audio_sync_default_restore).
 *
 * Audio producer thread, once per output block before it is rendered.
 */
static void veejay_audio_sync_route_tick(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    vj_audio_sync_route_state_t *rs = &settings->audio_sync_route;
    vj_audio_sync_shared_t *s = &settings->audio_sync;
    int sid = 0;
    int source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int profile = 0;
    int mode = SAMPLE_AUDIO_SYNC_OFF;
    long video_anchor = 0;
    long wav_anchor_ms = 0;
    int delta_frames = 0;
    int confidence = 0;
    int has_route = 0;
    int has_wav = 0;
    int bound = 0;
    int audible = 0;
    int reseat_seq;
    int arm_seq;
    long long frame;
    long cue_ms = -1;

    if(!veejay_audio_route_trylock())
        return;

    reseat_seq = atomic_load_int(&settings->audio_wav_reseat_seq);
    arm_seq = atomic_load_int(&settings->audio_wav_arm_seq);
    frame = atomic_load_long_long(&settings->current_frame_num);

    if(info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        sid = info->uc->sample_id;

    if(sid > 0 &&
       sample_get_audio_sync_profile(sid,
                                     &source,
                                     &profile,
                                     &mode,
                                     &video_anchor,
                                     &wav_anchor_ms,
                                     &delta_frames,
                                     &confidence) &&
       mode != SAMPLE_AUDIO_SYNC_OFF)
    {
        if(source == SAMPLE_AUDIO_SYNC_SOURCE_WAV && profile > 0)
            has_route = has_wav = 1;
        else if(source == SAMPLE_AUDIO_SYNC_SOURCE_JACK)
            has_route = 1;
    }

    /* audio sync switched off while a routed sample plays lasts until the
       sample is left */
    {
        const int suspended = atomic_load_int(&settings->audio_sync_route_suspended_id);
        if(suspended != 0 && suspended != sid)
            atomic_store_int(&settings->audio_sync_route_suspended_id, 0);
        else if(suspended != 0)
            has_route = has_wav = 0;
    }

    /* the route of a sample that no longer plays: hand the engine to the
       route of the sample that does, or back to the global default */
    if(settings->audio_sync_sample_bound_id != 0 &&
       (!has_route || settings->audio_sync_sample_bound_id != sid))
    {
        if(!has_route ||
           vj_perform_audio_sync_sample_seek_rearm(info, sid, (long)frame, "route-follow") < 0 ||
           settings->audio_sync_sample_bound_id != sid)
            veejay_audio_sync_sample_release_external(info, 0);
    }
    /* an arm that failed left the engine borrowed but unbound */
    else if(settings->audio_sync_route_borrowed &&
            settings->audio_sync_sample_bound_id == 0 &&
            !has_route)
        veejay_audio_sync_sample_release_external(info, 0);

    /* a global audio command took the engine while the route's sample
       plays: the route takes it back */
    if(has_wav &&
       settings->audio_sync_sample_bound_id == sid &&
       !veejay_audio_sync_engine_has_wav_route(info, profile, mode))
    {
        const long now_ms = veejay_audio_route_now_ms();
        if(now_ms - rs->reclaim_ms >= 500 || now_ms < rs->reclaim_ms) {
            rs->reclaim_ms = now_ms;
            vj_perform_audio_sync_sample_seek_rearm(info, sid, (long)frame, "route-reclaim");
        }
    }

    bound = has_wav &&
            settings->audio_sync_sample_bound_id == sid &&
            settings->audio_sync_sample_bound_source == source &&
            settings->audio_sync_sample_bound_profile == profile &&
            settings->audio_sync_sample_bound_mode == mode &&
            veejay_audio_sync_engine_has_wav_route(info, profile, mode);

    if(bound) {
        const int use_delta = (veejay_sample_audio_sync_mode_is_track_align(mode) && confidence > 0);
        int start = 0;
        int end = 0;
        int looptype = 0;
        int sample_speed = 0;
        long long landing = -1;
        const int speed = atomic_load_int(&settings->current_playback_speed);

        audible = (frame >= (long long)video_anchor);

        if(audible) {
            const int armed = (arm_seq != rs->arm_seq);

            if(!armed &&
               (!rs->audible || rs->sample_id != sid || reseat_seq != rs->reseat_seq))
            {
                long ms = veejay_audio_sync_sample_start_ms(info,
                                                            (long)frame,
                                                            video_anchor,
                                                            wav_anchor_ms,
                                                            delta_frames,
                                                            use_delta);
                vj_audio_sync_wav_seek(s, ms, 0);
                vj_perform_wav_note_seat(ms);
            }
        }

        /* where the next edge lands */
        if(sample_get_short_info(sid, &start, &end, &looptype, &sample_speed) == 0) {
            if(looptype == 1)
                landing = (speed < 0) ? end : start;
            else if(looptype == 2)
                landing = start;
        }
        if(!audible)
            landing = video_anchor;
        if(landing >= 0) {
            if(landing < (long long)video_anchor)
                landing = video_anchor;
            cue_ms = veejay_audio_sync_sample_start_ms(info,
                                                       (long)landing,
                                                       video_anchor,
                                                       wav_anchor_ms,
                                                       delta_frames,
                                                       use_delta);
        }
    }

    if(atomic_load_int(&s->source) == VJ_AUDIO_SYNC_SOURCE_WAV_FILE)
        vj_audio_sync_wav_cue(s, cue_ms);

    /* the WAV time of the frame this block is for: reverse reads the WAV
       from there */
    if(bound && audible && atomic_load_int(&s->source) == VJ_AUDIO_SYNC_SOURCE_WAV_FILE) {
        const int use_delta = (veejay_sample_audio_sync_mode_is_track_align(mode) && confidence > 0);
        vj_perform_wav_note_target(veejay_audio_sync_sample_start_ms(info, (long)frame, video_anchor,
                                                                     wav_anchor_ms, delta_frames, use_delta),
                                   s->wav_path, atomic_load_int(&s->wav_loop));
    }
    else
        vj_perform_wav_note_target(-1, NULL, 0);

    rs->sample_id = sid;
    rs->audible = audible;
    rs->reseat_seq = reseat_seq;
    rs->arm_seq = arm_seq;
    atomic_store_long_long(&settings->audio_wav_route_frame, frame);
    atomic_store_int(&settings->audio_wav_route_audible, audible);

    veejay_audio_route_unlock();
}

int veejay_audio_sync_sample_profile_set(veejay_t *info,
                                         int sample_id,
                                         int source,
                                         int profile,
                                         int mode,
                                         long video_anchor,
                                         long wav_anchor_ms)
{
    long current_frame;

    if(sample_id == 0 && info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        sample_id = info->uc->sample_id;

    if(sample_id <= 0 || !sample_exists(sample_id))
        return -1;

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_JACK)
        profile = 0;

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_WAV && profile <= 0)
        return -1;

    veejay_audio_route_lock();
    if(!sample_set_audio_sync_profile(sample_id, source, profile, mode, video_anchor, wav_anchor_ms)) {
        veejay_audio_route_unlock();
        return -1;
    }

    current_frame = (long)atomic_load_long_long(&info->settings->current_frame_num);
    veejay_audio_sync_route_resume(info, sample_id);
    if(info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE && info->uc->sample_id == sample_id)
        vj_perform_audio_sync_sample_seek_rearm(info, sample_id, current_frame, "sample-bind");
    veejay_audio_route_unlock();

    return 1;
}

int veejay_audio_sync_sample_profile_clear(veejay_t *info, int sample_id)
{
    if(sample_id == 0 && info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        sample_id = info->uc->sample_id;

    if(sample_id <= 0 || !sample_exists(sample_id))
        return -1;

    veejay_audio_route_lock();
    if(!sample_clear_audio_sync_profile(sample_id)) {
        veejay_audio_route_unlock();
        return -1;
    }

    veejay_audio_sync_route_resume(info, sample_id);
    veejay_audio_sync_sample_release_external(info, sample_id);
    veejay_audio_route_unlock();

    return 1;
}

static int veejay_audio_sync_sample_is_playing(veejay_t *info, int sample_id)
{
    return info->uc &&
           info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE &&
           info->uc->sample_id == sample_id;
}

/*
 * Returns 1 when the WAV/JACK route was armed, 0 when there was nothing to
 * arm (no route, original audio, silence, JACK already bound, playback
 * before the switch frame, or the sample is not playing) and -1 on failure.
 */
int veejay_audio_sync_sample_profile_rearm(veejay_t *info, int sample_id)
{
    long current_frame;
    int rc;

    if(sample_id == 0 && info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        sample_id = info->uc->sample_id;

    if(sample_id <= 0 || !sample_exists(sample_id))
        return -1;

    if(!veejay_audio_sync_sample_is_playing(info, sample_id))
        return 0;

    current_frame = (long)atomic_load_long_long(&info->settings->current_frame_num);
    veejay_audio_route_lock();
    veejay_audio_sync_route_resume(info, sample_id);
    rc = vj_perform_audio_sync_sample_seek_rearm(info, sample_id, current_frame, "manual-rearm");
    veejay_audio_route_unlock();
    if(rc < 0)
        return -1;
    return rc > 0 ? 1 : 0;
}

static double veejay_audio_sync_sample_fps(veejay_t *info, int sample_id)
{
    editlist *el = sample_get_editlist(sample_id);

    if(el && el->video_fps > 0.0f)
        return (double)el->video_fps;
    return veejay_track_align_media_fps(info);
}

static long veejay_audio_sync_frames_to_ms(long frames, double fps)
{
    double ms = (double)frames * 1000.0 / fps;
    return (long)(ms + (ms >= 0.0 ? 0.5 : -0.5));
}

/*
 * Folds the stored Track Align correction of a WAV route into its anchor
 * pair and clears the correction. Only in Track Align mode with confidence
 * above 0, the only case in which the engine applies the correction: in
 * any other mode a stored correction is not audible, and folding it would
 * move the audio.
 *
 * When Track Align applies a stored correction it arms the WAV at
 *     wav_anchor_ms + ms(frame - video_anchor) - ms(lock_delta_frames)
 * (veejay_audio_sync_sample_start_ms), so a positive delta means the WAV
 * is read earlier than the anchor pair says. Folding subtracts the same
 * ms(lock_delta_frames) from wav_anchor_ms: every frame then maps to the
 * WAV position the servo had settled on, now from the anchors alone, in
 * any sample audio mode. If that would put the WAV anchor before the start
 * of the file, the video anchor (switch frame) moves later by the frames
 * needed instead, keeping the same mapping from the new switch frame on.
 *
 * Returns 1 when applied (and re-armed once if the sample plays), 0 when
 * there is nothing to apply, -1 on error.
 */
int veejay_audio_sync_sample_apply_lock(veejay_t *info, int sample_id)
{
    int source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int profile = 0;
    int mode = SAMPLE_AUDIO_SYNC_OFF;
    long video_anchor = 0;
    long wav_anchor_ms = 0;
    int delta_frames = 0;
    int confidence = 0;
    long new_video_anchor;
    long new_wav_anchor_ms;
    double fps;

    if(sample_id == 0 && info->uc && info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        sample_id = info->uc->sample_id;

    if(sample_id <= 0 || !sample_exists(sample_id)) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC][SAMPLE] apply lock: sample %d does not exist",
                   sample_id);
        return -1;
    }

    if(!sample_get_audio_sync_profile(sample_id,
                                      &source,
                                      &profile,
                                      &mode,
                                      &video_anchor,
                                      &wav_anchor_ms,
                                      &delta_frames,
                                      &confidence))
        return -1;

    if(source != SAMPLE_AUDIO_SYNC_SOURCE_WAV || profile <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC][SAMPLE] apply lock: sample %d has no WAV route",
                   sample_id);
        return -1;
    }

    if(!veejay_sample_audio_sync_mode_is_track_align(mode) || confidence <= 0) {
        veejay_msg(VEEJAY_MSG_INFO,
                   "[AUDIO-SYNC][SAMPLE] apply lock: sample %d is not in Track Align mode with a confident correction (mode %d, %+dfr, conf %d%%); nothing changed",
                   sample_id,
                   mode,
                   delta_frames,
                   confidence);
        return 0;
    }

    if(delta_frames == 0) {
        sample_set_audio_sync_lock(sample_id, 0, 0);
        veejay_msg(VEEJAY_MSG_INFO,
                   "[AUDIO-SYNC][SAMPLE] apply lock: sample %d has no stored Track Align correction",
                   sample_id);
        return 0;
    }

    fps = veejay_audio_sync_sample_fps(info, sample_id);
    if(fps <= 0.0)
        fps = 25.0;

    new_video_anchor = video_anchor;
    new_wav_anchor_ms = wav_anchor_ms - veejay_audio_sync_frames_to_ms(delta_frames, fps);

    if(new_wav_anchor_ms < 0) {
        long shift = (long)ceil(((double)(-new_wav_anchor_ms) * fps / 1000.0) - 1e-9);
        new_video_anchor += shift;
        new_wav_anchor_ms += veejay_audio_sync_frames_to_ms(shift, fps);
        if(new_wav_anchor_ms < 0)
            new_wav_anchor_ms = 0;
    }

    if(!sample_set_audio_sync_profile(sample_id,
                                      source,
                                      profile,
                                      mode,
                                      new_video_anchor,
                                      new_wav_anchor_ms))
        return -1;

    sample_set_audio_sync_lock(sample_id, 0, 0);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC][SAMPLE] applied Track Align correction %+dfr (conf %d%%) to sample %d: switch frame %ld -> %ld, WAV anchor %ldms -> %ldms",
               delta_frames,
               confidence,
               sample_id,
               video_anchor,
               new_video_anchor,
               wav_anchor_ms,
               new_wav_anchor_ms);

    if(veejay_audio_sync_sample_is_playing(info, sample_id)) {
        long current_frame = (long)atomic_load_long_long(&info->settings->current_frame_num);
        veejay_audio_route_lock();
        veejay_audio_sync_route_resume(info, sample_id);
        vj_perform_audio_sync_sample_seek_rearm(info, sample_id, current_frame, "apply-lock");
        veejay_audio_route_unlock();
    }

    return 1;
}

/*
 * WAV playhead for VJ_STATUS_AUDIO_WAV_POSITION_MS and
 * VJ_STATUS_AUDIO_WAV_DRIFT_MS.
 *
 * Position: the WAV position (ms from the start of the file) of the first
 * frame the monitor/bridge renderer put into the most recent output block.
 * -1 when the provider is not a WAV or does not play (analysis and tempo
 * follow modes, playback before the switch frame, a route that is not
 * rendered, the end of a WAV that does not loop). The global mute does not
 * change it. In transport-driven modes speed, frame repeat and reverse are
 * rendered from recent history around this read head, so it is where the
 * WAV continues once the transport is neutral.
 *
 * Drift: position minus the position the sample's anchor pair assigns to
 * the video frame of that output block:
 *     expected = wav_anchor_ms + ms(frame - video_anchor)
 *                [- ms(lock_delta_frames) when Track Align applies its
 *                 stored correction, as veejay_audio_sync_sample_start_ms]
 * with ms(n) = n * 1000 / fps of the sample. The mapping is positional:
 * at speed 2 the expected position advances 2 frames per output frame and
 * in reverse it decreases, so the drift grows when the stream does not
 * follow. Loop edges and seeks re-seat the WAV on the mapping
 * (veejay_audio_sync_route_tick), so at speed 1 the drift stays at its
 * steady value (0 up to a frame) across wraps. For a looping WAV,
 * expected is taken modulo the WAV length and the drift is wrapped into
 * (-length/2, length/2]. Positive drift: the WAV is ahead of the picture
 * (audio early); negative: behind (audio late). 0 when no anchor applies:
 * no position, a global WAV without a sample route, or the frame is before
 * the switch frame.
 */
static int veejay_audio_sync_wav_position_status(veejay_t *info, int *drift_out)
{
    video_playback_setup *settings = info->settings;
    int position;
    int sync_mode;
    int sample_id;
    int source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int profile = 0;
    int mode = SAMPLE_AUDIO_SYNC_OFF;
    long video_anchor = 0;
    long wav_anchor_ms = 0;
    int delta_frames = 0;
    int confidence = 0;
    long long frame;
    long long expected;
    long long drift;
    long long length_ms;
    double fps;
    int loop;

    *drift_out = 0;

    /* a bound sample route that is not playing yet (before its switch
       frame) or was left */
    if(settings->audio_sync_sample_bound_id != 0 &&
       !atomic_load_int(&settings->audio_wav_route_audible))
        return -1;

    position = vj_audio_sync_wav_audible_ms(&settings->audio_sync, 250);
    if(position < 0)
        return -1;

    sync_mode = atomic_load_int(&settings->audio_sync.mode);
    if(!vj_audio_sync_mode_uses_external_playback(sync_mode))
        return -1;

    if(!info->uc || info->uc->playback_mode != VJ_PLAYBACK_MODE_SAMPLE)
        return position;

    sample_id = info->uc->sample_id;
    if(sample_id <= 0 ||
       settings->audio_sync_sample_bound_id != sample_id ||
       settings->audio_sync_sample_bound_source != SAMPLE_AUDIO_SYNC_SOURCE_WAV)
        return position;

    if(!sample_get_audio_sync_profile(sample_id,
                                      &source,
                                      &profile,
                                      &mode,
                                      &video_anchor,
                                      &wav_anchor_ms,
                                      &delta_frames,
                                      &confidence) ||
       source != SAMPLE_AUDIO_SYNC_SOURCE_WAV ||
       profile <= 0 || profile > VJ_AUDIO_SYNC_WAV_PROFILES)
        return position;

    /* the frame of the block the position was rendered for: the transport
       moves on to the next frame before that block is heard */
    frame = atomic_load_long_long(&settings->audio_wav_route_frame);
    if(frame < (long long)video_anchor)
        return position;

    fps = veejay_audio_sync_sample_fps(info, sample_id);
    if(fps <= 0.0)
        fps = 25.0;

    expected = (long long)wav_anchor_ms +
               (long long)veejay_audio_sync_frames_to_ms((long)(frame - (long long)video_anchor), fps);
    if(veejay_sample_audio_sync_mode_is_track_align(mode) && confidence > 0)
        expected -= (long long)veejay_audio_sync_frames_to_ms(delta_frames, fps);

    length_ms = settings->audio_sync_wav_profiles[profile - 1].length_ms;
    loop = settings->audio_sync_wav_profiles[profile - 1].loop;

    if(loop && length_ms > 0) {
        expected %= length_ms;
        if(expected < 0)
            expected += length_ms;
    }

    drift = (long long)position - expected;

    if(loop && length_ms > 0) {
        drift %= length_ms;
        if(2 * drift > length_ms)
            drift -= length_ms;
        else if(2 * drift <= -length_ms)
            drift += length_ms;
    }

    if(drift > 2147483647LL)
        drift = 2147483647LL;
    else if(drift < -2147483647LL)
        drift = -2147483647LL;

    *drift_out = (int)drift;
    return position;
}

int veejay_audio_sync_set_external_jack(veejay_t *info, int mode, int channels)
{
    video_playback_setup *settings;

    settings = info->settings;

    if(veejay_audio_sync_thread_disabled(settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC] external JACK request ignored; audio sync/control thread is disabled");
        return -1;
    }

    veejay_audio_sync_thread_startup(info);
    vj_audio_sync_set_mode(&settings->audio_sync, mode);
    if(mode == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN ||
       mode == VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW)
        vj_audio_sync_set_target_mode(&settings->audio_sync,
                                      VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP);
    vj_audio_sync_set_source_jack(&settings->audio_sync, channels);

    return vj_audio_sync_enable(&settings->audio_sync) > 0 ? 1 : -1;
}
static int veejay_audio_sync_wav_plain_limit_ms(veejay_t *info)
{
    editlist *el;
    double fps;
    long long frames;

    if(!info->uc)
        return 0;

    if(info->uc->playback_mode != VJ_PLAYBACK_MODE_PLAIN)
        return 0;

    el = info->edit_list;
    if(!el)
        return 0;

    fps = el->video_fps;
    if(fps <= 0.0 && info->settings->output_fps > 0.0f)
        fps = (double)info->settings->output_fps;
    if(fps <= 0.0)
        fps = 25.0;

    frames = (long long)el->video_frames;
    if(frames <= 0)
        frames = (long long)el->total_frames + 1LL;
    if(frames <= 0)
        return 0;

    return (int)(((double)frames * 1000.0 / fps) + 0.5);
}

/* checks a WAV for the global WAV source (file access and format) and
   puts *mode in range; no locks are held for this */
static int veejay_audio_sync_external_wav_check(const char *path, int *mode)
{
    struct stat st;

    if(!path || !path[0]) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] rejected request: empty path");
        return -1;
    }

    if(*mode < VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL ||
       *mode > VJ_AUDIO_SYNC_MODE_MAX)
    {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] invalid mode=%d, forcing clean monitor(%d)",
                   *mode,
                   VJ_AUDIO_SYNC_MODE_MONITOR);
        *mode = VJ_AUDIO_SYNC_MODE_MONITOR;
    }

    if(!vj_audio_sync_mode_supports_wav_master(*mode)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] mode=%d does not support a WAV master, forcing clean monitor(%d)",
                   *mode,
                   VJ_AUDIO_SYNC_MODE_MONITOR);
        *mode = VJ_AUDIO_SYNC_MODE_MONITOR;
    }

    if(stat(path, &st) != 0) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] path validation failed: '%s': %s",
                   path,
                   strerror(errno));
        return -1;
    }

    if(!S_ISREG(st.st_mode)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] path validation failed: '%s' is not a regular file",
                   path);
        return -1;
    }

    if(access(path, R_OK) != 0) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] path validation failed: '%s' is not readable: %s",
                   path,
                   strerror(errno));
        return -1;
    }

    if(st.st_size < 44) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] path validation failed: '%s' is too small to be a PCM WAV (%lld bytes)",
                   path,
                   (long long)st.st_size);
        return -1;
    }

    {
        vj_audio_wav_info_t wav;
        if(!veejay_audio_sync_check_wav_format(path, &wav, "WAV"))
            return -1;
    }

    return 0;
}

/* the global WAV source onto the engine, after veejay_audio_sync_external_wav_check */
static int veejay_audio_sync_external_wav_apply(veejay_t *info, const char *path, int loop, int mode)
{
    video_playback_setup *settings = info->settings;
    int limit_ms;
    int enable_rc;

    if(veejay_audio_sync_thread_disabled(settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] request ignored; audio sync/control thread is disabled");
        return -1;
    }

    loop = loop ? 1 : 0;
    limit_ms = loop ? 0 : veejay_audio_sync_wav_plain_limit_ms(info);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC][WAV] request mode=%d loop=%d limit=%dms path='%s'",
               mode,
               loop,
               limit_ms,
               path);

    veejay_audio_sync_thread_startup(info);

    vj_audio_sync_set_mode(&settings->audio_sync, mode);

    if(mode == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN ||
       mode == VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW)
        vj_audio_sync_set_target_mode(&settings->audio_sync,
                                      VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP);

    if(!vj_audio_sync_set_source_wav_limited_at(&settings->audio_sync, path, loop, limit_ms, 0)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] failed to select WAV source mode=%d loop=%d limit=%dms path='%s'",
                   mode,
                   loop,
                   limit_ms,
                   path);
        return -1;
    }

    enable_rc = vj_audio_sync_enable(&settings->audio_sync);
    if(enable_rc <= 0) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] failed to enable sync engine mode=%d loop=%d path='%s'",
                   mode,
                   loop,
                   path);
        return -1;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC][WAV] armed mode=%d loop=%d limit=%dms path='%s'",
               mode,
               loop,
               limit_ms,
               path);

    return 1;
}

int veejay_audio_sync_set_external_wav(veejay_t *info, const char *path, int loop, int mode)
{
    if(veejay_audio_sync_external_wav_check(path, &mode) < 0)
        return -1;
    return veejay_audio_sync_external_wav_apply(info, path, loop, mode);
}

/*
 * The global audio commands: VIMS_AUDIO_SYNC_STATUS, _MODE, _JACK, _WAV.
 *
 * They set the global default (veejay_audio_sync_default_capture). While
 * no sample route applies to what plays, the engine is the default and
 * the command acts on it. While the playing sample has a WAV or JACK route
 * the route stays in force: the command changes only what it names in the
 * default the route borrowed the engine from, and that default comes back
 * when the sample is left.
 *
 * Switching audio sync off (STATUS 0, MODE OFF) is the exception: it also
 * switches the route of the playing sample off, and the sample plays its
 * own audio. That lasts until the sample is left or started again, until
 * its route is armed again (route edited, re-armed, correction applied),
 * or until a global command switches audio sync on again, which hands the
 * engine back to the route.
 */

/* the sample whose WAV or JACK route applies to what plays now, else 0 */
static int veejay_audio_sync_current_route_sample(veejay_t *info)
{
    int sid = 0;
    int source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int profile = 0;
    const int mode = veejay_audio_sync_current_sample_profile_mode(info, &sid, &source, &profile);

    if(mode == SAMPLE_AUDIO_SYNC_OFF || sid <= 0)
        return 0;
    if(source == SAMPLE_AUDIO_SYNC_SOURCE_JACK)
        return sid;
    /* a route to an empty slot never takes the engine */
    if(source == SAMPLE_AUDIO_SYNC_SOURCE_WAV &&
       profile > 0 && profile <= VJ_AUDIO_SYNC_WAV_PROFILES &&
       info->settings->audio_sync_wav_profiles[profile - 1].used &&
       info->settings->audio_sync_wav_profiles[profile - 1].path[0])
        return sid;
    return 0;
}

static void veejay_audio_sync_route_resume(veejay_t *info, int sample_id)
{
    const int cur = atomic_load_int(&info->settings->audio_sync_route_suspended_id);

    if(cur != 0 && (sample_id <= 0 || cur == sample_id))
        atomic_store_int(&info->settings->audio_sync_route_suspended_id, 0);
}

int veejay_audio_sync_route_suspended(veejay_t *info, int sample_id)
{
    return sample_id > 0 &&
           atomic_load_int(&info->settings->audio_sync_route_suspended_id) == sample_id;
}

/* the route of the playing sample lets go of the engine; caller holds the
   route lock and has switched the default off */
static void veejay_audio_sync_route_suspend(veejay_t *info, int sample_id)
{
    atomic_store_int(&info->settings->audio_sync_route_suspended_id, sample_id);
    veejay_audio_sync_sample_release_external(info, 0);
    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-ROUTE] audio sync off: sample %d plays its own audio until it is left",
               sample_id);
}

/* the default a route borrowed from, made ready for a command to change:
   a WAV that plays is brought up to now */
static vj_audio_sync_default_t *veejay_audio_sync_default_edit(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    vj_audio_sync_default_t *d = &settings->audio_sync_default;
    const long now_ms = veejay_audio_route_now_ms();

    if(!d->valid && settings->audio_sync_sample_bound_id == 0 && !settings->audio_sync_route_borrowed)
        veejay_audio_sync_default_capture(info);

    if(!d->valid) {
        d->enabled = 0;
        d->mode = VJ_AUDIO_SYNC_MODE_OFF;
        d->source = VJ_AUDIO_SYNC_SOURCE_NONE;
        d->target_mode = vj_audio_sync_get_target_mode(&settings->audio_sync);
        d->channels = 2;
        d->loop = 0;
        d->wav_ms = 0;
        d->path[0] = '\0';
        d->valid = 1;
    }
    else if(d->enabled &&
            d->source == VJ_AUDIO_SYNC_SOURCE_WAV_FILE &&
            veejay_audio_sync_mode_is_playback(d->mode))
        d->wav_ms += now_ms - d->stamp_ms;

    d->stamp_ms = now_ms;
    return d;
}

/* a default with nothing to play (fresh, or switched off) takes JACK input */
static void veejay_audio_sync_default_need_source(vj_audio_sync_default_t *d)
{
    if(d->source == VJ_AUDIO_SYNC_SOURCE_WAV_FILE && d->path[0])
        return;
    if(d->source == VJ_AUDIO_SYNC_SOURCE_JACK)
        return;
    d->source = VJ_AUDIO_SYNC_SOURCE_JACK;
    if(d->channels < 1 || d->channels > 2)
        d->channels = 2;
}

/* no route applies: one left over from a sample that no longer plays, or
   an arm that failed, gives the engine back first */
static void veejay_audio_sync_global_release(veejay_t *info)
{
    if(info->settings->audio_sync_sample_bound_id != 0 ||
       info->settings->audio_sync_route_borrowed)
        veejay_audio_sync_sample_release_external(info, 0);
}

/* switching on with no route: the engine takes the default's source again
   when a route left its own behind (the default was off when it came back) */
static void veejay_audio_sync_default_source_resume(veejay_t *info)
{
    video_playback_setup *settings = info->settings;
    vj_audio_sync_shared_t *s = &settings->audio_sync;
    const vj_audio_sync_default_t *d = &settings->audio_sync_default;
    const int source = atomic_load_int(&s->source);

    if(!d->valid)
        return;

    if(d->source == VJ_AUDIO_SYNC_SOURCE_WAV_FILE && d->path[0]) {
        if(source != VJ_AUDIO_SYNC_SOURCE_WAV_FILE ||
           atomic_load_int(&s->wav_loop) != (d->loop ? 1 : 0) ||
           strncmp(s->wav_path, d->path, sizeof(s->wav_path)) != 0)
        {
            const int limit_ms = d->loop ? 0 : veejay_audio_sync_wav_plain_limit_ms(info);
            vj_audio_sync_set_source_wav_limited_at(s, d->path, d->loop, limit_ms, d->wav_ms);
            vj_audio_sync_wav_seek(s, d->wav_ms, VJ_AUDIO_SYNC_SEEK_FRESH);
        }
    }
    else if(source == VJ_AUDIO_SYNC_SOURCE_WAV_FILE) {
        vj_audio_sync_set_source_jack(s, (d->channels >= 1 && d->channels <= 2) ? d->channels : 2);
    }
}

static void veejay_audio_sync_global_kept_msg(int sample_id)
{
    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-ROUTE] sample %d keeps its route; the global default applies when it is left",
               sample_id);
}

static int veejay_audio_sync_global_target_mode(int mode, int with_bridge)
{
    return mode == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN ||
           mode == VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW ||
           (with_bridge && mode == VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE);
}

int veejay_audio_sync_global_status(veejay_t *info, int enabled)
{
    int sid;
    int rc;

    if(veejay_audio_sync_thread_disabled(info->settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC] request ignored; audio sync/control thread is disabled");
        return -1;
    }

    veejay_audio_route_lock();
    sid = veejay_audio_sync_current_route_sample(info);
    if(sid > 0) {
        vj_audio_sync_default_t *d = veejay_audio_sync_default_edit(info);
        if(!enabled) {
            d->enabled = 0;
            veejay_audio_sync_route_suspend(info, sid);
            rc = veejay_audio_sync_set_enabled(info, 0);
        }
        else {
            d->enabled = 1;
            if(d->mode == VJ_AUDIO_SYNC_MODE_OFF)
                d->mode = VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL;
            veejay_audio_sync_default_need_source(d);
            veejay_audio_sync_route_resume(info, sid);
            veejay_audio_sync_global_kept_msg(sid);
            rc = 1;
        }
    }
    else {
        veejay_audio_sync_global_release(info);
        if(enabled)
            veejay_audio_sync_default_source_resume(info);
        rc = veejay_audio_sync_set_enabled(info, enabled);
        if(rc >= 0)
            veejay_audio_sync_default_capture(info);
    }
    veejay_audio_route_unlock();
    return rc;
}

int veejay_audio_sync_global_mode(veejay_t *info, int mode)
{
    int sid;
    int rc;

    if(mode < VJ_AUDIO_SYNC_MODE_OFF)
        mode = VJ_AUDIO_SYNC_MODE_OFF;
    else if(mode > VJ_AUDIO_SYNC_MODE_MAX)
        mode = VJ_AUDIO_SYNC_MODE_MAX;

    if(veejay_audio_sync_thread_disabled(info->settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC] mode request ignored; audio sync/control thread is disabled");
        return -1;
    }

    veejay_audio_route_lock();
    sid = veejay_audio_sync_current_route_sample(info);
    if(sid > 0) {
        vj_audio_sync_default_t *d = veejay_audio_sync_default_edit(info);
        if(mode == VJ_AUDIO_SYNC_MODE_OFF) {
            d->mode = VJ_AUDIO_SYNC_MODE_OFF;
            d->enabled = 0;
            veejay_audio_sync_route_suspend(info, sid);
            rc = veejay_audio_sync_set_mode_control(info, VJ_AUDIO_SYNC_MODE_OFF);
        }
        else {
            d->mode = mode;
            d->enabled = 1;
            veejay_audio_sync_default_need_source(d);
            if(veejay_audio_sync_global_target_mode(mode, 1))
                d->target_mode = VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP;
            veejay_audio_sync_route_resume(info, sid);
            veejay_audio_sync_global_kept_msg(sid);
            rc = mode;
        }
    }
    else {
        veejay_audio_sync_global_release(info);
        if(mode != VJ_AUDIO_SYNC_MODE_OFF)
            veejay_audio_sync_default_source_resume(info);
        rc = veejay_audio_sync_set_mode_control(info, mode);
        if(rc >= 0)
            veejay_audio_sync_default_capture(info);
    }
    veejay_audio_route_unlock();
    return rc;
}

int veejay_audio_sync_global_jack(veejay_t *info, int mode, int channels)
{
    int sid;
    int rc;

    if(veejay_audio_sync_thread_disabled(info->settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC] external JACK request ignored; audio sync/control thread is disabled");
        return -1;
    }

    veejay_audio_route_lock();
    sid = veejay_audio_sync_current_route_sample(info);
    if(sid > 0) {
        vj_audio_sync_default_t *d = veejay_audio_sync_default_edit(info);
        d->enabled = 1;
        d->mode = mode;
        d->source = VJ_AUDIO_SYNC_SOURCE_JACK;
        d->channels = channels;
        if(veejay_audio_sync_global_target_mode(mode, 0))
            d->target_mode = VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP;
        veejay_audio_sync_route_resume(info, sid);
        veejay_audio_sync_global_kept_msg(sid);
        rc = 1;
    }
    else {
        veejay_audio_sync_global_release(info);
        rc = veejay_audio_sync_set_external_jack(info, mode, channels);
        if(rc >= 0)
            veejay_audio_sync_default_capture(info);
    }
    veejay_audio_route_unlock();
    return rc;
}

int veejay_audio_sync_global_wav(veejay_t *info, const char *path, int loop, int mode)
{
    int sid;
    int rc;

    /* file access without the route lock: the audio producer tries that
       lock every block */
    if(veejay_audio_sync_external_wav_check(path, &mode) < 0)
        return -1;

    if(veejay_audio_sync_thread_disabled(info->settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC][WAV] request ignored; audio sync/control thread is disabled");
        return -1;
    }

    veejay_audio_route_lock();
    sid = veejay_audio_sync_current_route_sample(info);
    if(sid > 0) {
        vj_audio_sync_default_t *d = veejay_audio_sync_default_edit(info);
        d->enabled = 1;
        d->mode = mode;
        d->source = VJ_AUDIO_SYNC_SOURCE_WAV_FILE;
        d->loop = loop ? 1 : 0;
        strncpy(d->path, path, sizeof(d->path) - 1);
        d->path[sizeof(d->path) - 1] = '\0';
        d->wav_ms = 0;
        if(veejay_audio_sync_global_target_mode(mode, 0))
            d->target_mode = VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP;
        veejay_audio_sync_route_resume(info, sid);
        veejay_audio_sync_global_kept_msg(sid);
        rc = 1;
    }
    else {
        veejay_audio_sync_global_release(info);
        rc = veejay_audio_sync_external_wav_apply(info, path, loop, mode);
        if(rc >= 0)
            veejay_audio_sync_default_capture(info);
    }
    veejay_audio_route_unlock();
    return rc;
}

int veejay_audio_sync_set_target_clock(veejay_t *info, int bpm_x10, int phase_pct, int confidence_pct)
{
    if(veejay_audio_sync_thread_disabled(info->settings)) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-SYNC] target clock request ignored; audio sync/control thread is disabled");
        return -1;
    }

    if(!atomic_load_int(&info->settings->audio_sync.initialized))
        vj_audio_sync_init(&info->settings->audio_sync, 2);

    if(bpm_x10 < 0) {
        vj_audio_sync_set_target_mode(&info->settings->audio_sync,
                                      VJ_AUDIO_SYNC_TARGET_CURRENT_CLIP);
        return 2;
    }

    if(phase_pct < 0) phase_pct = 0;
    if(phase_pct > 100) phase_pct = 100;
    if(confidence_pct < 0) confidence_pct = 0;
    if(confidence_pct > 100) confidence_pct = 100;

    vj_audio_sync_set_target_clock(
        &info->settings->audio_sync,
        (float)bpm_x10 * 0.1f,
        (float)phase_pct * 0.01f,
        (float)confidence_pct * 0.01f
    );

    return 1;
}

#endif

int veejay_set_record_audio_source(veejay_t *info, int source)
{
    video_playback_setup *settings;
    int old;

    if(source < VJ_RECORD_AUDIO_SOURCE_AUTO)
        source = VJ_RECORD_AUDIO_SOURCE_AUTO;
    else if(source > VJ_RECORD_AUDIO_SOURCE_SILENCE)
        source = VJ_RECORD_AUDIO_SOURCE_SILENCE;

    settings = info->settings;
    old = atomic_load_int(&settings->record_audio_source);
    atomic_store_int(&settings->record_audio_source, source);

#ifdef HAVE_JACK
    vj_perform_record_audio_source_reset(info);
#endif

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-REC] recording audio policy changed %d -> %d; recorder taps reset",
               old,
               source);

    return source;
}


int veejay_save_all(veejay_t * info, char *filename, long n1, long n2)
{
	editlist *e = info->edit_list;
	if(info->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE ) {
		e = info->current_edit_list;
	}

	if( e == NULL ) 
		return 0;

	if( e->num_video_files <= 0 )
		return 0;
		
	if(n1 < 0)
		n1 = 0;
	if(n2 < 0)
		n2 = e->total_frames;

	if( vj_el_write_editlist( filename, n1,n2, e ) )
		veejay_msg(VEEJAY_MSG_INFO, "Saved EDL to file %s", filename);
	else
	{
		veejay_msg(VEEJAY_MSG_ERROR, "Error while saving EDL to %s", filename);
		return 0;
	}	

	return 1;
}

static int	veejay_open_video_files(veejay_t *info, char **files, int num_files, int force , char override_norm)
{
	if( info->dummy->active )
	{
		info->plain_editlist = vj_el_dummy( 0, 
				info->auto_deinterlace,
				info->dummy->chroma,
				info->dummy->norm,
				info->dummy->width,
				info->dummy->height,
				info->dummy->fps,
				info->pixel_format 
				);

		if( info->dummy->arate )
		{
			editlist *el = info->plain_editlist;
			el->has_audio = 1;
			el->audio_rate = info->dummy->arate;
			el->audio_chans = info->dummy->achans;
			el->audio_bits = info->dummy->abits;
			el->audio_bps = info->dummy->abps;
			veejay_msg(VEEJAY_MSG_DEBUG, "Dummy Audio: %f KHz, %d channels, %d bps, %d bit audio",
				(float)el->audio_rate/1000.0,el->audio_chans,el->audio_bps,el->audio_bits);
		}
		
		veejay_msg(VEEJAY_MSG_DEBUG,"Dummy Video: %dx%d, chroma %x, framerate %2.2f, norm %s",
					info->dummy->width,info->dummy->height, info->dummy->chroma,info->dummy->fps,
					(info->dummy->norm == 'n' ? "NTSC" :"PAL"));
	}
	else
	{
		int tmp_wid = info->video_output_width;
		int tmp_hei = info->video_output_height;

	    info->plain_editlist = 
			vj_el_init_with_args(
					files,
					num_files,
					info->preserve_pathnames,
					info->auto_deinterlace,
				    force,
					override_norm,
					info->pixel_format, tmp_wid, tmp_hei);
		if(!info->plain_editlist ) 
			return 0;
	}	
	info->edit_list = info->plain_editlist;
	info->current_edit_list = info->edit_list;

	info->effect_frame_info->width = info->video_output_width;
	info->effect_frame_info->height= info->video_output_height;

	info->effect_frame_info2->width = info->video_output_width;
	info->effect_frame_info2->height= info->video_output_height;

	return 1;
}


static int configure_dummy_defaults(veejay_t *info, char override_norm, float fps, char **files, int n_files)
{
	int default_dw = 720;
	int default_dh = (override_norm == 'n' ? 480 : 576);
	int default_norm = (override_norm == '\0' ? VIDEO_MODE_PAL : veejay_get_norm(override_norm));
	float default_fps = vj_el_get_default_framerate(default_norm);

	if(has_env_setting("VEEJAY_RUN_MODE", "CLASSIC")) {
		default_dw = (default_norm == VIDEO_MODE_PAL || default_norm == VIDEO_MODE_SECAM ? 352 : 360);
		default_dh = (default_norm == VIDEO_MODE_PAL || default_norm == VIDEO_MODE_SECAM ? 288 : 240);
		info->settings->fxdepth = 0;
	}

	int dw = default_dw;
	int dh = default_dh;

	float dfps = (fps <= 0.0f ? default_fps : fps);
	float tmp_fps = 0.0f;
	long tmp_arate = 0;

	if(n_files > 0) {
		int in_w = 0;
		int in_h = 0;

		vj_el_scan_video_file(files[0], &in_w, &in_h, &tmp_fps, &tmp_arate);

		if(in_w <= 0 || in_h <= 0) {
			veejay_msg(VEEJAY_MSG_WARNING, "Unable to determine video properties");
			return 0;
		}

		if(info->video_output_width <= 0)
			dw = in_w;
		if(info->video_output_height <= 0)
			dh = in_h;

		if(tmp_fps > 0.0f && fps == 0.0f)
			dfps = tmp_fps;

		if(dw == default_dw && in_w > 0)
			dw = in_w;
		if(dh == default_dh && in_h > 0)
			dh = in_h;

		default_norm = (override_norm == '\0' ? veejay_get_norm(vj_el_get_default_norm(tmp_fps)) :
			veejay_get_norm(override_norm));

		veejay_msg(VEEJAY_MSG_DEBUG, "Video input source is: %dx%d %2.2f fps norm %d",
			in_w, in_h, tmp_fps, default_norm);
	}

	if(info->video_output_width <= 0) {
		if(info->dummy->width > 0)
			info->video_output_width = info->dummy->width;
		else
			info->video_output_width = dw;
	} else {
		dw = info->video_output_width;
	}

	if(info->video_output_height <= 0) {
		if(info->dummy->height > 0)
			info->video_output_height = info->dummy->height;
		else
			info->video_output_height = dh;
	} else {
		dh = info->video_output_height;
	}

	dw = info->video_output_width;
	dh = info->video_output_height;

	if(info->dummy->norm == '\0') {
		if(override_norm != '\0')
			info->dummy->norm = override_norm;
		else
			info->dummy->norm = vj_el_get_default_norm(dfps);
	}

	if(info->dummy->width <= 0)
		info->dummy->width = dw;

	if(info->dummy->height <= 0)
		info->dummy->height = dh;

	if(info->dummy->fps <= 0.0f)
		info->dummy->fps = dfps;

	dfps = info->dummy->fps;

	lav_set_project(dw, dh, dfps, info->pixel_format);

	info->dummy->chroma = get_chroma_from_pixfmt(vj_to_pixfmt(info->pixel_format));
	info->settings->output_fps = dfps;

	if(info->audio) {
		if(tmp_arate > 0 && info->audio == AUDIO_PLAY && fps > 0.0f) {
			veejay_msg(VEEJAY_MSG_WARNING,"Going to run with user specified FPS. This will affect audio playback");
			veejay_msg(VEEJAY_MSG_WARNING,"Specify -a0 to start without audio playback");
		}

		if(info->dummy->arate <= 0) {
			if(tmp_arate > 0) {
				info->dummy->arate = tmp_arate;
			} else {
				info->dummy->arate = 48000;
				veejay_msg(VEEJAY_MSG_WARNING, "Defaulting to 48Khz audio");
			}
		}

		if(info->dummy->achans <= 0)
			info->dummy->achans = 2;

		if(info->dummy->abits <= 0)
			info->dummy->abits = 16;

		if(info->dummy->abps <= 0) {
			if((info->dummy->abits % 8) != 0) {
				veejay_msg(VEEJAY_MSG_ERROR,"Audio bits must be byte-aligned, got %d",
					info->dummy->abits);
				return 0;
			}

			info->dummy->abps = info->dummy->achans * (info->dummy->abits / 8);
		}
	}

	if(n_files <= 0) {
		veejay_msg(VEEJAY_MSG_DEBUG,
			"Dummy source is: %dx%d %2.2f fps norm %d",
			info->dummy->width,
			info->dummy->height,
			info->dummy->fps,
			info->dummy->norm);
	}

	if(info->audio) {
		veejay_msg(VEEJAY_MSG_DEBUG,
			"Dummy audio is: %ld Hz, %d channels, %d bits, %d bytes/sample-frame",
			info->dummy->arate,
			info->dummy->achans,
			info->dummy->abits,
			info->dummy->abps);
	}

	veejay_msg(VEEJAY_MSG_DEBUG,
		"Video output is %dx%d pixels, %2.2f fps",
		info->video_output_width,
		info->video_output_height,
		dfps);

	return 1;
}

int veejay_open_files(veejay_t * info, char **files, int num_files, float ofps, int force,int force_pix_fmt, char override_norm, int switch_jpeg)
{
	int ret = 0;
	switch( force_pix_fmt ) {
			case 1: info->pixel_format = FMT_422;break;
			case 2: info->pixel_format = FMT_422F;break;
			default:
				break;
	}

	char text[24];
	switch(info->pixel_format) {
        case FMT_422:
            snprintf(text, sizeof(text), "4:2:2 [16-235][16-240]");
            break;
        case FMT_422F:
            snprintf(text, sizeof(text), "4:2:2 [0-255]");
            break;
		default:
			veejay_msg(VEEJAY_MSG_ERROR, "Unsupported pixel format selected"); 
			return 0;
	}

	if(force_pix_fmt > 0 ) {
	  	veejay_msg(VEEJAY_MSG_WARNING , "Output pixel format set to %s by user", text );
	}
	else
		veejay_msg(VEEJAY_MSG_DEBUG, "Processing set to YUV %s", text );

	if(!configure_dummy_defaults(info,override_norm, ofps,files,num_files)) {
		veejay_msg(VEEJAY_MSG_ERROR, "Failed to setup video dimensions (did we load any video file ?)");
		return 0;
	}

	vj_el_init( info->pixel_format, switch_jpeg, info->video_output_width,info->video_output_height, info->dummy->fps );
#ifdef USE_GDK_PIXBUF	
    vj_picture_init( &(info->settings->sws_templ));
#endif

	info->effect_frame1 = yuv_yuv_template( NULL,NULL,NULL, info->video_output_width, info->video_output_height, yuv_to_alpha_fmt(vj_to_pixfmt(info->pixel_format)) );
	info->effect_frame1->fps = info->settings->output_fps;
	info->effect_frame2 = yuv_yuv_template( NULL,NULL,NULL, info->video_output_width, info->video_output_height, yuv_to_alpha_fmt(vj_to_pixfmt(info->pixel_format)) );
	info->effect_frame2->fps = info->settings->output_fps;
	info->effect_frame3 = yuv_yuv_template( NULL,NULL,NULL, info->video_output_width, info->video_output_height, yuv_to_alpha_fmt(vj_to_pixfmt(info->pixel_format)) );
	info->effect_frame3->fps = info->settings->output_fps;
	info->effect_frame4 = yuv_yuv_template( NULL,NULL,NULL, info->video_output_width, info->video_output_height, yuv_to_alpha_fmt(vj_to_pixfmt(info->pixel_format)) );
	info->effect_frame4->fps = info->settings->output_fps;

	veejay_msg(VEEJAY_MSG_DEBUG,"Performer is working in %s (%d)", yuv_get_pixfmt_description(info->effect_frame1->format), info->effect_frame1->format);

	if(num_files == 0)
	{
		if(!info->dummy->active)
			info->dummy->active = 1;
		ret = veejay_open_video_files( info, NULL, 0 , force, override_norm );
	}
	else
	{
		ret = veejay_open_video_files( info, files, num_files, force, override_norm );
	}

	return ret;
}
