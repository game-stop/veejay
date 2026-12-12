/*
 * Copyright 2003-2004 Chris Morgan <cmorgan@alum.wpi.edu>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

 /*
   2026: Refactored for veejay
   
 */

#include <config.h>
#ifdef HAVE_JACK
#include <stdio.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <fcntl.h>
#include <math.h>
#include <unistd.h>
#include <inttypes.h>
#include <time.h>
#include <jack/jack.h>
#include <jack/ringbuffer.h>
#include <pthread.h>
#include <sys/time.h>
#include <veejaycore/vjmem.h>
#include <veejaycore/atomic.h>
#include <veejaycore/vj-msg.h>
#include <libswresample/swresample.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
#include <libavutil/version.h>
#include "bio2jack.h"

#define RESERVE_PERIODS 1

#ifndef VJ_JACK_PLAYBACK_RING_VIDEO_FRAMES
#define VJ_JACK_PLAYBACK_RING_VIDEO_FRAMES 1
#endif

#ifndef VJ_JACK_PLAYBACK_RING_MIN_PERIODS
#define VJ_JACK_PLAYBACK_RING_MIN_PERIODS 3
#endif

#ifndef VJ_JACK_CAPTURE_RING_VIDEO_FRAMES
#define VJ_JACK_CAPTURE_RING_VIDEO_FRAMES 2
#endif

#ifndef VJ_JACK_CAPTURE_RING_MIN_PERIODS
#define VJ_JACK_CAPTURE_RING_MIN_PERIODS 4
#endif

#ifndef VJ_JACK_RESAMPLE_SLACK_FRAMES
#define VJ_JACK_RESAMPLE_SLACK_FRAMES 64
#endif

#define WARN(format, args...) veejay_msg(1, "[AUDIO] " format, ##args);

#define ERR(format, args...) veejay_msg(0, "[AUDIO] " format, ##args);

#define min(a, b) ({      \
  __typeof__(a) _a = (a); \
  __typeof__(b) _b = (b); \
  _a < _b ? _a : _b;      \
})

#define max(a, b) ({      \
  __typeof__(a) _a = (a); \
  __typeof__(b) _b = (b); \
  _a > _b ? _a : _b;      \
})

#define MAX_OUTPUT_PORTS 2
#define MAX_INPUT_PORTS 2

#define DEFAULT_VOLUME 100

#define JACK_RECONNECT_INITIAL_DELAY_NS 250000000L
#define JACK_RECONNECT_MAX_DELAY_NS     8000000000L
#define JACK_RECONNECT_MAX_ATTEMPTS     6
#define JACK_MAX_RETIRED_RINGBUFFERS     32

/*
 * Threading model
 *
 *  - JACK process thread (JACK_callback): lock free. Never locks, allocates,
 *    frees or logs. Loads each ringbuffer pointer once per cycle, and only
 *    touches rings / ports while rt_enabled is set. rt_seq is odd while the
 *    callback is running, so retired ringbuffers can be freed once the cycle
 *    that may still reference them has finished.
 *
 *  - JACK notification thread (JACK_bufsize, JACK_srate, JACK_xrun_callback,
 *    JACK_shutdown): only stores flags / values. Ring resizes, resampler
 *    rebuilds and the close of a dead client are deferred to a client thread.
 *
 *  - Client threads (JACK_Write, JACK_Read, open/close/flush/reset): the
 *    lifetime of client, resamplers, resample buffers and ringbuffers is
 *    serialised on drv->mutex. Write/Read never wait behind a lifecycle
 *    operation (open/close/reconnect): those raise lifecycle_busy before they
 *    take drv->mutex, and an I/O path that sees it raised gives up.
 *
 *  - Observers (byte counts, positions, latency, clock): hold handle_mutex
 *    briefly while dereferencing client / ringbuffer pointers. Pointers are
 *    only swapped or detached while handle_mutex is held.
 */
typedef struct jack_retired_ringbuffer_s
{
  jack_ringbuffer_t *rb;
  unsigned long rt_seq;
} jack_retired_ringbuffer_t;

typedef struct jack_driver_s
{
  int allocated;
  int deviceID;
  int clientCtr;
  int in_use;
  int cb_active;

  volatile int rt_enabled;
  volatile unsigned long rt_seq;
  volatile int lifecycle_busy; /* number of open/close/reconnect paths in progress */
  volatile int shutdown_pending;
  volatile int play_reset_pending; /* JACK_ResetBuffer deferred to JACK_ServiceLocked */
  volatile int rec_reset_pending;  /* JACK_ResetInputBuffer deferred likewise */

  volatile int resize_pending;
  volatile int srate_pending;
  volatile long pending_jack_sample_rate;

  volatile unsigned int play_flush_req;
  volatile unsigned int play_flush_ack;

  volatile int input_passthrough;

  jack_client_t *volatile client;
  jack_port_t *output_port[MAX_OUTPUT_PORTS];
  jack_port_t *input_port[MAX_INPUT_PORTS];

  char **jack_port_name;
  unsigned int jack_port_name_count;
  unsigned long jack_output_port_flags;
  unsigned long jack_input_port_flags;

  long jack_sample_rate;
  long client_sample_rate;

  double SPVF;

  volatile double output_sample_rate_ratio;
  volatile double input_sample_rate_ratio;

  unsigned long bits_per_channel;
  unsigned long num_input_channels;
  unsigned long num_output_channels;

  unsigned long bytes_per_output_frame;
  unsigned long bytes_per_input_frame;
  unsigned long bytes_per_jack_output_frame;
  unsigned long bytes_per_jack_input_frame;

  volatile int xrun_flag;

  volatile unsigned long last_hw_frame_count;
  volatile long underrun_count;
  volatile long input_overrun_count;
  volatile unsigned long captured_client_bytes;

  jack_ringbuffer_t *volatile pPlayPtr;
  size_t volatile pPlayPtr_size;

  jack_ringbuffer_t *volatile pRecPtr;
  size_t volatile pRecPtr_size;

  jack_retired_ringbuffer_t retired_ringbuffers[JACK_MAX_RETIRED_RINGBUFFERS];
  unsigned int retired_ringbuffer_count;
  int retired_full_warned;

  volatile unsigned long client_bytes;
  volatile unsigned long written_client_bytes;
  volatile unsigned long played_client_bytes;
  volatile long position_byte_offset;

  volatile long jack_buffer_size;
  volatile jack_nframes_t last_callback_frame;

  struct timespec previousTime;
  double prefill_duration;

  volatile int state;
  volatile int jackd_died;
  struct timespec last_reconnect_attempt;
  unsigned int reconnect_attempts;
  long reconnect_delay_ns;
  volatile int reconnect_failed;
  volatile int reconnect_final_warned;
  volatile int pwjack_hint_emitted;

  volatile unsigned int volume[MAX_OUTPUT_PORTS];
  volatile int volumeEffectType;

  float leftover_frames;
  pthread_mutex_t mutex;
  pthread_mutex_t handle_mutex;

  struct SwrContext *swr_ctx;
  struct SwrContext *swr_in_ctx;

  float *resample_buf;
  long resample_buf_frames;

  float *input_resample_buf;
  long input_resample_buf_frames;

} jack_driver_t;

static char *client_name = NULL;
/* client_name may be replaced while a reconnect builds a client name */
static pthread_mutex_t client_name_mutex = PTHREAD_MUTEX_INITIALIZER;

static int init_done = 0;

static enum JACK_PORT_CONNECTION_MODE port_connection_mode = CONNECT_ALL;

#define JACK_CLOSE_HACK 1

typedef jack_default_audio_sample_t sample_t;
typedef jack_nframes_t nframes_t;

#define MAX_OUTDEVICES 4
static jack_driver_t outDev[MAX_OUTDEVICES];

static pthread_mutex_t device_mutex = PTHREAD_MUTEX_INITIALIZER;

#if JACK_CLOSE_HACK
static void JACK_CloseDevice(jack_driver_t *drv, bool close_client);
#else
static void JACK_CloseDevice(jack_driver_t *drv);
#endif

static int JACK_OpenDevice(jack_driver_t *drv);
static int JACK_OpenDeviceRaw(jack_driver_t *drv);
static unsigned long JACK_GetBytesFreeSpaceFromDriver(jack_driver_t *drv);
static void JACK_ResetFromDriver(jack_driver_t *drv);
static unsigned long JACK_GetPositionFromDriver(jack_driver_t *drv, int position, int type);
static long JACK_rescale_client_to_jack_frames_ceil(jack_driver_t *drv, long client_frames);
static unsigned long JACK_RescaleJackFramesToClientFramesFloor(jack_driver_t *drv, unsigned long jack_frames);
static unsigned long JACK_RescaleJackFramesToClientFramesRound(jack_driver_t *drv, unsigned long jack_frames);
static long JACK_get_required_free_frames(jack_driver_t *drv, int client_frames);
static void JACK_CleanupDriver(jack_driver_t *drv);
static int JACK_BuildOutputResampler(jack_driver_t *drv);
static int JACK_BuildInputResampler(jack_driver_t *drv);
static void JACK_FlushPlaybackLocked(jack_driver_t *drv);
static void JACK_FlushCaptureLocked(jack_driver_t *drv);

static int JACK_PortIsOwnClient(jack_driver_t *drv, const char *port_name)
{
  const char *own;
  size_t n;

  if (!drv || !drv->client || !port_name)
    return 0;

  own = jack_get_client_name(drv->client);
  if (!own || !own[0])
    return 0;

  n = strlen(own);
  return strncmp(port_name, own, n) == 0 && port_name[n] == ':';
}

static int JACK_PortHasFlags(jack_driver_t *drv, const char *port_name, unsigned long required_flags)
{
  jack_port_t *p;
  unsigned long flags;

  if (!drv || !drv->client || !port_name)
    return 0;

  p = jack_port_by_name(drv->client, port_name);
  if (!p)
    return 0;

  flags = jack_port_flags(p);
  return ((flags & required_flags) == required_flags);
}

static int JACK_PortNameStartsWith(const char *s, const char *prefix)
{
  if (!s || !prefix)
    return 0;

  return strncmp(s, prefix, strlen(prefix)) == 0;
}

static int JACK_PortNameContains(const char *s, const char *needle)
{
  if (!s || !needle)
    return 0;

  return strstr(s, needle) != NULL;
}

static int JACK_PortLooksLikePlaybackTarget(const char *port_name)
{
  return (JACK_PortNameStartsWith(port_name, "system:playback_") ||
          JACK_PortNameContains(port_name, ":playback_") ||
          JACK_PortNameContains(port_name, "playback") ||
          JACK_PortNameContains(port_name, "Playback"));
}

static int JACK_PortLooksLikeNonPlaybackTarget(const char *port_name)
{
  return (!port_name ||
          JACK_PortNameContains(port_name, "monitor") ||
          JACK_PortNameContains(port_name, "Monitor") ||
          JACK_PortNameContains(port_name, "capture") ||
          JACK_PortNameContains(port_name, "Capture") ||
          JACK_PortNameContains(port_name, ":input") ||
          JACK_PortNameContains(port_name, ":Input") ||
          JACK_PortNameContains(port_name, ":in_"));
}

static const char **JACK_GetPortsAudioOrAny(jack_driver_t *drv,
                                             const char *pattern,
                                             unsigned long flags)
{
  const char **ports;

  if (!drv || !drv->client)
    return NULL;

  ports = jack_get_ports(drv->client, pattern, JACK_DEFAULT_AUDIO_TYPE, flags);
  return ports ? ports : jack_get_ports(drv->client, pattern, NULL, flags);
}

static const char **JACK_GetPreferredPlaybackPorts(jack_driver_t *drv)
{
  const char **ports = NULL;

  if (!drv || !drv->client)
    return NULL;

  ports = JACK_GetPortsAudioOrAny(drv,
                                  "^system:playback_[0-9]+$",
                                  JackPortIsInput);
  if (ports)
    return ports;

  ports = JACK_GetPortsAudioOrAny(drv,
                                  "^system:playback_.*$",
                                  JackPortIsInput);
  if (ports)
    return ports;

  ports = JACK_GetPortsAudioOrAny(drv,
                                  ".*:playback_[Ff][Ll]$",
                                  JackPortIsInput);
  if (ports)
    return ports;

  ports = JACK_GetPortsAudioOrAny(drv,
                                  ".*playback.*",
                                  JackPortIsInput);
  if (ports)
    return ports;

  ports = JACK_GetPortsAudioOrAny(drv,
                                  ".*Playback.*",
                                  JackPortIsInput);
  if (ports)
    return ports;

  ports = JACK_GetPortsAudioOrAny(drv,
                                  NULL,
                                  JackPortIsPhysical | JackPortIsInput);
  if (ports)
    return ports;

  return JACK_GetPortsAudioOrAny(drv, NULL, JackPortIsInput);
}

static int JACK_PortIsUsable(jack_driver_t *drv, const char *port_name, unsigned long required_flags)
{
  if (!port_name)
    return 0;

  if (JACK_PortIsOwnClient(drv, port_name))
    return 0;

  return JACK_PortHasFlags(drv, port_name, required_flags);
}

static const char *JACK_StereoSuffix(unsigned int channel)
{
  return (channel == 0) ? "FL" : ((channel == 1) ? "FR" : NULL);
}

static void JACK_FormatPortName(char *dst, size_t dst_size,
                                const char *prefix, unsigned int channel)
{
  const char *suffix = JACK_StereoSuffix(channel);

  if (suffix)
    snprintf(dst, dst_size, "%s_%s", prefix, suffix);
  else
    snprintf(dst, dst_size, "%s_%u", prefix, channel);
}

static void
JACK_RecalculateRatios(jack_driver_t *drv)
{
  if (!drv)
    return;

  long jack_rate = drv->jack_sample_rate;
  long client_rate = drv->client_sample_rate;

  const int resample = (client_rate != jack_rate && client_rate > 0 && jack_rate > 0);
  const double new_output_ratio = resample ? ((double)jack_rate / (double)client_rate) : 1.0;
  const double new_input_ratio = resample ? ((double)client_rate / (double)jack_rate) : 1.0;

  atomic_exchange_double(&drv->output_sample_rate_ratio, new_output_ratio);
  atomic_exchange_double(&drv->input_sample_rate_ratio, new_input_ratio);

  atomic_synchronize();
}

static size_t
JACK_CalcRingbufferBytes(jack_driver_t *drv,
                         double SPVF,
                         unsigned long jack_frame_bytes,
                         uint32_t video_frames,
                         uint32_t min_periods)
{
  if (!drv || drv->jack_sample_rate == 0 || jack_frame_bytes == 0)
    return 0;

  const uint32_t sr = drv->jack_sample_rate;
  const uint32_t jack_period = drv->jack_buffer_size > 0 ? drv->jack_buffer_size : 1024;
  const uint32_t frames_per_vframe = (uint32_t)(SPVF * sr + 0.5);

  uint32_t min_frames = jack_period * min_periods;
  uint32_t required_frames = (video_frames * frames_per_vframe) + jack_period;

  if (min_frames < jack_period * 2)
    min_frames = jack_period * 2;

  required_frames = (required_frames < min_frames) ? min_frames : required_frames;

  return (size_t)required_frames * jack_frame_bytes;
}

/* RT side: load a ringbuffer pointer once, ordered after the rt_seq update */
static inline jack_ringbuffer_t *JACK_LoadRing(jack_ringbuffer_t *volatile *p)
{
  return (jack_ringbuffer_t *)__atomic_load_n(p, __ATOMIC_SEQ_CST);
}

/*
 * Retired ringbuffers may still be referenced by a process cycle that loaded
 * the pointer before it was swapped. Each entry records rt_seq at retire time;
 * rt_seq is odd while the process callback runs. Once rt_seq has moved on,
 * that cycle has finished and the buffer can be freed.
 * Called with drv->mutex held.
 */
static void JACK_ReclaimRetiredRingbuffers(jack_driver_t *drv, int force)
{
  unsigned int i, n = 0;
  const unsigned long seq = atomic_load_ulong(&drv->rt_seq);

  for (i = 0; i < drv->retired_ringbuffer_count; i++)
  {
    jack_retired_ringbuffer_t *r = &drv->retired_ringbuffers[i];

    if (force || r->rt_seq != seq)
    {
      jack_ringbuffer_free(r->rb);
      r->rb = NULL;
      continue;
    }

    drv->retired_ringbuffers[n++] = *r;
  }

  for (i = n; i < drv->retired_ringbuffer_count; i++)
    drv->retired_ringbuffers[i].rb = NULL;

  drv->retired_ringbuffer_count = n;
}

/* Called with drv->mutex held, after rb was swapped out of the driver */
static void JACK_RetireRingbuffer(jack_driver_t *drv, jack_ringbuffer_t *rb)
{
  if (!drv || !rb)
    return;

  /* order the preceding pointer swap before reading rt_seq */
  atomic_synchronize();

  const unsigned long seq = atomic_load_ulong(&drv->rt_seq);

  if (!drv->client || (seq & 1UL) == 0)
  {
    /* no process cycle in flight: nobody can hold the old pointer */
    jack_ringbuffer_free(rb);
    return;
  }

  JACK_ReclaimRetiredRingbuffers(drv, 0);

  /* JACK_ResizeSingleRingbuffer guarantees a free slot */
  drv->retired_ringbuffers[drv->retired_ringbuffer_count].rb = rb;
  drv->retired_ringbuffers[drv->retired_ringbuffer_count].rt_seq = seq;
  drv->retired_ringbuffer_count++;
}

/* Called with drv->mutex held, from a non-RT client thread */
static void
JACK_ResizeSingleRingbuffer(jack_driver_t *drv,
                            jack_ringbuffer_t *volatile *target,
                            size_t volatile *target_size,
                            size_t new_size_bytes,
                            const char *label,
                            long jack_sample_rate,
                            unsigned long jack_frame_bytes)
{
  if (new_size_bytes == 0 || jack_frame_bytes == 0)
    return;

  jack_ringbuffer_t *current = (jack_ringbuffer_t *)*target;
  if (current && *target_size >= new_size_bytes)
    return;

  if (current)
  {
    JACK_ReclaimRetiredRingbuffers(drv, 0);

    if (drv->retired_ringbuffer_count >= JACK_MAX_RETIRED_RINGBUFFERS)
    {
      /* keep using the current ring rather than leaking the old one */
      if (!drv->retired_full_warned)
      {
        drv->retired_full_warned = TRUE;
        WARN("Jack %s ringbuffer resize postponed: %u retired ringbuffers still in use by the process thread",
             label, drv->retired_ringbuffer_count);
      }
      atomic_store_int(&drv->resize_pending, TRUE);
      return;
    }
  }

  jack_ringbuffer_t *rb = jack_ringbuffer_create(new_size_bytes);
  if (!rb)
    return;

  jack_ringbuffer_mlock(rb);

  pthread_mutex_lock(&drv->handle_mutex);
  jack_ringbuffer_t *old = (jack_ringbuffer_t *)atomic_exchange_ptr((uintptr_t *)target, (uintptr_t)rb);
  *target_size = new_size_bytes;
  pthread_mutex_unlock(&drv->handle_mutex);

  if (old)
    JACK_RetireRingbuffer(drv, old);

  const unsigned long requested_frames = (unsigned long)(new_size_bytes / jack_frame_bytes);
  const unsigned long capacity_frames = (unsigned long)(rb->size / jack_frame_bytes);

  veejay_msg(
      VEEJAY_MSG_INFO,
      "[AUDIO]: Jack %s ringbuffer requested %lu frames, capacity %lu frames (%.2f ms) [%ld Hz]",
      label,
      requested_frames,
      capacity_frames,
      (double)capacity_frames * 1000.0 / (double)jack_sample_rate,
      jack_sample_rate);
}

static void JACK_ResizeRingBuffers(jack_driver_t *drv, double SPVF)
{
  if (!drv || drv->jack_sample_rate == 0)
    return;

  if (drv->num_output_channels > 0 && drv->bytes_per_jack_output_frame > 0)
  {
    const size_t play_bytes =
        JACK_CalcRingbufferBytes(drv,
                                 SPVF,
                                 drv->bytes_per_jack_output_frame,
                                 VJ_JACK_PLAYBACK_RING_VIDEO_FRAMES,
                                 VJ_JACK_PLAYBACK_RING_MIN_PERIODS);

    JACK_ResizeSingleRingbuffer(
        drv,
        &drv->pPlayPtr,
        &drv->pPlayPtr_size,
        play_bytes,
        "playback",
        drv->jack_sample_rate,
        drv->bytes_per_jack_output_frame);
  }

  if (drv->num_input_channels > 0 && drv->bytes_per_jack_input_frame > 0)
  {
    const size_t rec_bytes =
        JACK_CalcRingbufferBytes(drv,
                                 SPVF,
                                 drv->bytes_per_jack_input_frame,
                                 VJ_JACK_CAPTURE_RING_VIDEO_FRAMES,
                                 VJ_JACK_CAPTURE_RING_MIN_PERIODS);

    JACK_ResizeSingleRingbuffer(
        drv,
        &drv->pRecPtr,
        &drv->pRecPtr_size,
        rec_bytes,
        "capture",
        drv->jack_sample_rate,
        drv->bytes_per_jack_input_frame);
  }
}

long TimeValDifference(struct timespec *start, struct timespec *end)
{
  return ((end->tv_sec * 1000000000) + end->tv_nsec) -
         ((start->tv_sec * 1000000000) + start->tv_nsec);
}

static long JACK_ReconnectDelayNs(unsigned int failures)
{
  long delay = JACK_RECONNECT_INITIAL_DELAY_NS;

  if (failures == 0)
    return 0;

  for (unsigned int i = 1; i < failures; i++)
  {
    if (delay >= (JACK_RECONNECT_MAX_DELAY_NS / 2))
      return JACK_RECONNECT_MAX_DELAY_NS;

    delay *= 2;
  }

  return (delay > JACK_RECONNECT_MAX_DELAY_NS)
             ? JACK_RECONNECT_MAX_DELAY_NS
             : delay;
}

static void JACK_ResetReconnectPolicy(jack_driver_t *drv)
{
  if (!drv)
    return;

  drv->reconnect_attempts = 0;
  drv->reconnect_delay_ns = JACK_RECONNECT_INITIAL_DELAY_NS;
  drv->reconnect_failed = FALSE;
  drv->reconnect_final_warned = FALSE;
  drv->pwjack_hint_emitted = FALSE;

  clock_gettime(CLOCK_MONOTONIC, &drv->last_reconnect_attempt);
}

static int JACK_ReconnectAllowed(jack_driver_t *drv)
{
  if (!drv)
    return 0;

  if (atomic_load_int(&drv->reconnect_failed))
  {
    if (!atomic_exchange_int(&drv->reconnect_final_warned, TRUE))
    {
      WARN("Jack reconnect disabled after %u failed attempts. Audio will stay offline until JACK is restarted or veejay is restarted.",
           drv->reconnect_attempts);
    }
    return 0;
  }

  if (drv->reconnect_attempts == 0)
  {
    clock_gettime(CLOCK_MONOTONIC, &drv->last_reconnect_attempt);
    return 1;
  }

  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);

  if (TimeValDifference(&drv->last_reconnect_attempt, &now) < drv->reconnect_delay_ns)
    return 0;

  drv->last_reconnect_attempt = now;
  return 1;
}

static void JACK_MaybeWarnPwJack(jack_driver_t *drv)
{
  if (!drv)
    return;

  if (atomic_exchange_int(&drv->pwjack_hint_emitted, TRUE))
    return;

  WARN("No JACK server connection is available. On a PipeWire JACK system, start veejay through pw-jack, e.g. `pw-jack veejay ...`; otherwise start jackd.");
}

static void JACK_RecordOpenFailure(jack_driver_t *drv, int retval)
{
  if (!drv)
    return;

  pthread_mutex_lock(&drv->handle_mutex);
  drv->client = NULL;
  pthread_mutex_unlock(&drv->handle_mutex);
  atomic_store_int(&drv->jackd_died, TRUE);

  drv->reconnect_attempts++;

  JACK_MaybeWarnPwJack(drv);

  if (drv->reconnect_attempts >= JACK_RECONNECT_MAX_ATTEMPTS)
  {
    drv->reconnect_failed = TRUE;
    drv->reconnect_delay_ns = JACK_RECONNECT_MAX_DELAY_NS;
    atomic_exchange_int(&drv->state, CLOSED);

    if (!atomic_exchange_int(&drv->reconnect_final_warned, TRUE))
    {
      WARN("Giving up on JACK after %u failed connection attempts (last error %d). Audio reconnect is now disabled for this device.",
           drv->reconnect_attempts, retval);
    }
    return;
  }

  drv->reconnect_delay_ns = JACK_ReconnectDelayNs(drv->reconnect_attempts);

  WARN("JACK unavailable; reconnect attempt %u/%u failed (error %d). Next retry in %.2f seconds.",
       drv->reconnect_attempts,
       JACK_RECONNECT_MAX_ATTEMPTS,
       retval,
       (double)drv->reconnect_delay_ns / 1000000000.0);
}

static inline jack_driver_t *JACK_GetDriverRaw(int deviceID)
{
  if (deviceID < 0 || deviceID >= MAX_OUTDEVICES)
    return NULL;

  return &outDev[deviceID];
}

#define JACK_LOCKIO_POLL_NS 250000L

static void JACK_LifecycleEnter(jack_driver_t *drv)
{
  atomic_add_fetch_old_int(&drv->lifecycle_busy, 1);
}

static void JACK_LifecycleLeave(jack_driver_t *drv)
{
  atomic_add_fetch_old_int(&drv->lifecycle_busy, -1);
}

/*
 * Lock drv->mutex for an I/O path (JACK_Write, JACK_Read, buffer resets).
 * Waits behind another I/O path, but gives up as soon as an open/close/
 * reconnect is in progress (it may be waiting for the lock or holding it),
 * so the caller treats it as back-pressure / no data. The wait is done in
 * short slices so a lifecycle operation that starts while this thread is
 * waiting is noticed.
 */
static int JACK_LockIO(jack_driver_t *drv)
{
  for (;;)
  {
    if (atomic_load_int(&drv->lifecycle_busy) > 0)
      return 0;

    if (pthread_mutex_trylock(&drv->mutex) == 0)
    {
      if (atomic_load_int(&drv->lifecycle_busy) > 0)
      {
        pthread_mutex_unlock(&drv->mutex);
        return 0;
      }
      return 1;
    }

    struct timespec ts = {0, JACK_LOCKIO_POLL_NS};
    nanosleep(&ts, NULL);
  }
}

/*
 * Close the JACK client and release everything the process thread could use.
 * Called with drv->mutex held, never from a JACK callback. Port names are
 * kept so a reconnect can reuse them.
 */
static void JACK_TeardownLocked(jack_driver_t *drv)
{
  jack_client_t *client;

  atomic_store_int(&drv->rt_enabled, FALSE);

  pthread_mutex_lock(&drv->handle_mutex);
  client = drv->client;
  __atomic_store_n(&drv->client, NULL, __ATOMIC_RELEASE);
  pthread_mutex_unlock(&drv->handle_mutex);

  if (client)
  {
    /* after this returns the process callback no longer runs */
    int errorCode = jack_client_close(client);
    if (errorCode)
      ERR("jack_client_close() failed returning an error code of %d", errorCode);
  }

  JACK_CleanupDriver(drv);
}

/*
 * Apply what JACK's notification thread requested (sample rate change,
 * buffer size change) and free retired ringbuffers. Called with drv->mutex
 * held from a client thread.
 */
static void JACK_ApplyPendingLocked(jack_driver_t *drv)
{
  int resize = atomic_exchange_int(&drv->resize_pending, FALSE);

  if (atomic_exchange_int(&drv->srate_pending, FALSE))
  {
    const long rate = atomic_load_long(&drv->pending_jack_sample_rate);

    if (rate > 0 && rate != drv->jack_sample_rate)
    {
      veejay_msg(VEEJAY_MSG_WARNING,
                 "[AUDIO] Jack sample rate changed from %ld to %ld Hz, rebuilding resamplers",
                 drv->jack_sample_rate, rate);

      drv->jack_sample_rate = rate;
      JACK_RecalculateRatios(drv);

      int failed = 0;

      if (drv->num_output_channels > 0 && JACK_BuildOutputResampler(drv) != 0)
      {
        ERR("Failed to rebuild output resampler for %ld Hz", rate);
        failed = 1;
      }

      if (drv->num_input_channels > 0 && JACK_BuildInputResampler(drv) != 0)
      {
        ERR("Failed to rebuild input resampler for %ld Hz", rate);
        failed = 1;
      }

      if (failed)
      {
        /* without a resampler the device can not be used: let
           JACK_ServiceLocked reconnect it under the backoff policy */
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO] Reconnecting to JACK to recover the resampler");
        atomic_store_int(&drv->jackd_died, TRUE);
        return;
      }

      resize = TRUE;
    }
  }

  if (resize)
    JACK_ResizeRingBuffers(drv, drv->SPVF);

  if (atomic_exchange_int(&drv->play_reset_pending, FALSE))
    JACK_FlushPlaybackLocked(drv);

  if (atomic_exchange_int(&drv->rec_reset_pending, FALSE))
    JACK_FlushCaptureLocked(drv);

  if (drv->retired_ringbuffer_count > 0)
    JACK_ReclaimRetiredRingbuffers(drv, 0);
}

/*
 * Called with drv->mutex held at the start of JACK_Write / JACK_Read.
 * Performs the deferred close of a client that JACK shut down, retries the
 * connection according to the backoff policy and applies pending requests.
 * Returns 1 when the device is usable.
 */
static int JACK_ServiceLocked(jack_driver_t *drv)
{
  if (!drv->allocated)
    return 0;

  if (atomic_load_int(&drv->jackd_died))
  {
    /* drv->mutex is already held: other I/O paths waiting for it give up */
    JACK_LifecycleEnter(drv);

    if (atomic_exchange_int(&drv->shutdown_pending, FALSE))
      veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO] Jack has shutdown. Audio reconnect will use the JACK backoff policy.");

    if (drv->client)
      JACK_TeardownLocked(drv);

    if (JACK_OpenDevice(drv) == ERR_SUCCESS)
      veejay_msg(VEEJAY_MSG_INFO, "[AUDIO] Reconnected to JACK");

    JACK_LifecycleLeave(drv);

    if (atomic_load_int(&drv->jackd_died) || !drv->client)
      return 0;
  }

  JACK_ApplyPendingLocked(drv);

  return atomic_load_int(&drv->jackd_died) ? 0 : 1;
}

#define SAMPLE_MAX_16BIT 32767.0f
#define SAMPLE_MAX_8BIT 255.0f

static const float BIT16_MULT = 1.0f / SAMPLE_MAX_16BIT;
static const float BIT8_MULT = 1.0f / SAMPLE_MAX_8BIT;

static inline void
mux(sample_t *dst, sample_t *src, unsigned long nsamples,
    unsigned long dst_skip)
{
  for (int i = 0; i < nsamples; i++)
  {
    *dst = *src;
    dst += dst_skip;
    src++;
  }
}
static inline void
sample_move_short_float(sample_t *dst, short *src, unsigned long nsamples)
{
  unsigned long i;
  for (i = 0; i < nsamples; i++)
    dst[i] = (sample_t)(src[i] * BIT16_MULT);
}

static inline void
sample_move_float_short(short *dst, sample_t *src, unsigned long nsamples)
{
  unsigned long i;
  for (i = 0; i < nsamples; i++)
    dst[i] = (short)((src[i]) * SAMPLE_MAX_16BIT);
}

static inline void
sample_move_char_float(sample_t *dst, unsigned char *src, unsigned long nsamples)
{
  unsigned long i;
  for (i = 0; i < nsamples; i++)
    dst[i] = (sample_t)(src[i] * BIT8_MULT);
}

static inline void
sample_move_float_char(unsigned char *dst, sample_t *src, unsigned long nsamples)
{
  unsigned long i;
  for (i = 0; i < nsamples; i++)
    dst[i] = (char)((src[i]) * SAMPLE_MAX_8BIT);
}

static inline void
sample_silence_float(sample_t *dst, unsigned long nsamples)
{
  while (nsamples--)
  {
    *dst = 0;
    dst++;
  }
}

/*
 * JACK notification thread. The xrun callback is server wide (it also fires
 * for xruns of other clients), so playback is not flushed here: that would
 * add an audible gap on every xrun. xrun_flag is consumed by the application
 * (JACK_XRUNHandled).
 */
static int
JACK_xrun_callback(void *arg)
{
  jack_driver_t *drv = (jack_driver_t *)arg;

  atomic_store_int(&drv->xrun_flag, 1);

  atomic_store_uint(&drv->last_callback_frame, 0);

  return 0;
}

#define STARVATION_PERIOD_THRESHOLD 1.5f
static int JACK_isStarving(jack_driver_t *drv)
{
  int starving = 0;

  if (!drv)
    return 0;

  pthread_mutex_lock(&drv->handle_mutex);

  jack_ringbuffer_t *play = (jack_ringbuffer_t *)drv->pPlayPtr;
  const unsigned long requiredFrames = (unsigned long)atomic_load_long(&drv->jack_buffer_size);

  if (play != NULL && drv->bytes_per_jack_output_frame != 0 && requiredFrames != 0)
  {
    size_t inputBytesAvailable = jack_ringbuffer_read_space(play);

    unsigned long inputFramesAvailable;
    inputFramesAvailable = inputBytesAvailable / drv->bytes_per_jack_output_frame;

    const unsigned long starvationThresholdFrames =
        (unsigned long)((float)requiredFrames * STARVATION_PERIOD_THRESHOLD);

    starving = (inputFramesAvailable < starvationThresholdFrames) ? 1 : 0;
  }

  pthread_mutex_unlock(&drv->handle_mutex);

  return starving;
}

/*
 * JACK notification thread: only record the new period size; the ringbuffers
 * are resized by the next JACK_Write / JACK_Read (JACK_ApplyPendingLocked).
 */
static int
JACK_bufsize(nframes_t nframes, void *arg)
{
  jack_driver_t *drv = (jack_driver_t *)arg;

  atomic_store_long(&drv->jack_buffer_size, (long)nframes);
  atomic_store_int(&drv->resize_pending, TRUE);

  return 0;
}

static void JACK_ResetSwrContext(struct SwrContext *ctx)
{
  if (!ctx)
    return;

  swr_close(ctx);

  if (swr_init(ctx) < 0)
  {
    veejay_msg(VEEJAY_MSG_WARNING, "[AUDIO] Failed to reset resampler context");
  }
}

/*
 * The process thread owns the read side of the playback ring, so a flush is
 * requested here and performed by JACK_callback_playback. JACK_Write holds
 * back new data until the request is acknowledged.
 * Called with drv->mutex held.
 */
static void JACK_FlushPlaybackLocked(jack_driver_t *drv)
{
  JACK_ResetSwrContext(drv->swr_ctx);
  drv->leftover_frames = 0;
  atomic_add_fetch_uint(&drv->play_flush_req, 1);
}

/*
 * Client threads holding drv->mutex are the only consumers of the capture
 * ring, so it is drained directly by advancing the read pointer.
 * Called with drv->mutex held.
 */
static void JACK_FlushCaptureLocked(jack_driver_t *drv)
{
  jack_ringbuffer_t *rec = (jack_ringbuffer_t *)drv->pRecPtr;

  if (rec)
  {
    const size_t avail = jack_ringbuffer_read_space(rec);
    if (avail > 0)
      jack_ringbuffer_read_advance(rec, avail);
  }

  JACK_ResetSwrContext(drv->swr_in_ctx);
  atomic_exchange_ulong(&drv->captured_client_bytes, 0);
}

static void JACK_flush(jack_driver_t *drv)
{
  if (!drv || !JACK_LockIO(drv))
    return;

  if (drv->allocated)
  {
    JACK_FlushPlaybackLocked(drv);
    JACK_FlushCaptureLocked(drv);
  }

  pthread_mutex_unlock(&drv->mutex);
}

static void JACK_silence_outputs(float **jack_out, int chs, jack_nframes_t nframes)
{
  const size_t bytes = (size_t)nframes * sizeof(float);

  for (int ch = 0; ch < chs; ch++)
    memset(jack_out[ch], 0, bytes);
}

static void JACK_apply_output_volume(jack_driver_t *drv, float **jack_out, int chs, jack_nframes_t nframes)
{
  if (!drv || !jack_out || chs <= 0 || nframes == 0)
    return;

  for (int ch = 0; ch < chs; ch++)
  {
    unsigned int volume = atomic_load_uint(&drv->volume[ch]);

    if (volume >= 100)
      continue;

    float gain = (volume == 0) ? 0.0f : ((float)volume * 0.01f);
    float *dst = jack_out[ch];

    for (jack_nframes_t f = 0; f < nframes; f++)
      dst[f] *= gain;
  }
}


static inline void JACK_deinterleave_stereo(float *dst0,
                                            float *dst1,
                                            const float *src,
                                            long frames)
{
  long f = 0;
  const long limit = frames & ~3L;

  for (; f < limit; f += 4)
  {
    const long s = f << 1;
    dst0[f]     = src[s];
    dst1[f]     = src[s + 1];
    dst0[f + 1] = src[s + 2];
    dst1[f + 1] = src[s + 3];
    dst0[f + 2] = src[s + 4];
    dst1[f + 2] = src[s + 5];
    dst0[f + 3] = src[s + 6];
    dst1[f + 3] = src[s + 7];
  }

  for (; f < frames; f++)
  {
    const long s = f << 1;
    dst0[f] = src[s];
    dst1[f] = src[s + 1];
  }
}

static inline void JACK_interleave_stereo(float *dst,
                                          const float *src0,
                                          const float *src1,
                                          long frames)
{
  long f = 0;
  const long limit = frames & ~3L;

  for (; f < limit; f += 4)
  {
    const long d = f << 1;
    dst[d]     = src0[f];
    dst[d + 1] = src1[f];
    dst[d + 2] = src0[f + 1];
    dst[d + 3] = src1[f + 1];
    dst[d + 4] = src0[f + 2];
    dst[d + 5] = src1[f + 2];
    dst[d + 6] = src0[f + 3];
    dst[d + 7] = src1[f + 3];
  }

  for (; f < frames; f++)
  {
    const long d = f << 1;
    dst[d] = src0[f];
    dst[d + 1] = src1[f];
  }
}

static inline void JACK_mix_stereo_to_mono(float *dst,
                                           const float *src0,
                                           const float *src1,
                                           long frames)
{
  long f = 0;
  const long limit = frames & ~3L;

  for (; f < limit; f += 4)
  {
    dst[f]     = (src0[f]     + src1[f])     * 0.5f;
    dst[f + 1] = (src0[f + 1] + src1[f + 1]) * 0.5f;
    dst[f + 2] = (src0[f + 2] + src1[f + 2]) * 0.5f;
    dst[f + 3] = (src0[f + 3] + src1[f + 3]) * 0.5f;
  }

  for (; f < frames; f++)
    dst[f] = (src0[f] + src1[f]) * 0.5f;
}

static void JACK_drain_playback_ring(jack_driver_t *drv, jack_ringbuffer_t *play)
{
  if (!drv || !play || drv->bytes_per_jack_output_frame == 0)
    return;

  const size_t frame_bytes = drv->bytes_per_jack_output_frame;
  size_t avail = jack_ringbuffer_read_space(play);
  avail -= avail % frame_bytes;

  if (avail > 0)
    jack_ringbuffer_read_advance(play, avail);
}

static void JACK_update_played_position(jack_driver_t *drv)
{
  if (!drv)
    return;

  /* load once: a teardown may clear drv->client while this cycle runs */
  jack_client_t *client = __atomic_load_n(&drv->client, __ATOMIC_ACQUIRE);

  if (!client || drv->num_output_channels == 0 ||
      drv->bytes_per_output_frame == 0 ||
      drv->jack_sample_rate <= 0 ||
      drv->client_sample_rate <= 0)
    return;

  jack_nframes_t current = jack_last_frame_time(client);
  jack_nframes_t previous =
      atomic_exchange_uint(&drv->last_callback_frame, current);

  if (previous == 0 || current <= previous)
    return;

  unsigned long client_frames =
      JACK_RescaleJackFramesToClientFramesRound(
          drv,
          (unsigned long)(current - previous));

  if (client_frames > 0)
    atomic_add_fetch_ulong(
        &drv->played_client_bytes,
        client_frames * drv->bytes_per_output_frame);
}

static void
JACK_callback_playback(jack_driver_t *drv, jack_nframes_t nframes)
{
  if (!drv)
    return;

  jack_ringbuffer_t *play = JACK_LoadRing(&drv->pPlayPtr);

  const unsigned int flush_req = atomic_load_uint(&drv->play_flush_req);
  if (flush_req != atomic_load_uint(&drv->play_flush_ack))
  {
    JACK_drain_playback_ring(drv, play);
    atomic_store_uint(&drv->play_flush_ack, flush_req);
  }

  if (drv->num_output_channels == 0)
    return;

  if (drv->num_output_channels > MAX_OUTPUT_PORTS)
    return;

  const int chs = (int)drv->num_output_channels;
  const size_t frame_bytes = drv->bytes_per_jack_output_frame;
  const long nframes_long = (long)nframes;
  const size_t sample_bytes = (size_t)nframes * sizeof(float);

  float *jack_out[MAX_OUTPUT_PORTS];

  for (int ch = 0; ch < chs; ch++)
  {
    if (!drv->output_port[ch])
      return;

    jack_out[ch] = (float *)jack_port_get_buffer(drv->output_port[ch], nframes);
    if (!jack_out[ch])
      return;
  }

  if (atomic_load_int(&drv->input_passthrough))
  {
    int ok = 0;

    if (drv->num_input_channels > 0 &&
        drv->num_input_channels <= MAX_INPUT_PORTS &&
        drv->bytes_per_jack_input_frame > 0)
    {
      float *jack_in[MAX_INPUT_PORTS];
      ok = 1;

      for (int ch = 0; ch < (int)drv->num_input_channels; ch++)
      {
        if (!drv->input_port[ch])
        {
          ok = 0;
          break;
        }

        jack_in[ch] = (float *)jack_port_get_buffer(drv->input_port[ch], nframes);
        if (!jack_in[ch])
        {
          ok = 0;
          break;
        }
      }

      if (ok)
      {
        if (drv->num_input_channels == 1)
        {
          for (int ch = 0; ch < chs; ch++)
            memcpy(jack_out[ch], jack_in[0], sample_bytes);
        }
        else if (chs == 1)
        {
          JACK_mix_stereo_to_mono(jack_out[0],
                                  jack_in[0],
                                  jack_in[1],
                                  (long)nframes);
        }
        else
        {
          memcpy(jack_out[0], jack_in[0], sample_bytes);
          memcpy(jack_out[1], jack_in[1], sample_bytes);
          for (int ch = 2; ch < chs; ch++)
            memcpy(jack_out[ch], jack_in[1], sample_bytes);
        }

        JACK_apply_output_volume(drv, jack_out, chs, nframes);
        JACK_drain_playback_ring(drv, play);
        return;
      }
    }

    JACK_silence_outputs(jack_out, chs, nframes);
    JACK_drain_playback_ring(drv, play);
    return;
  }

  if (!play || frame_bytes == 0)
  {
    JACK_silence_outputs(jack_out, chs, nframes);
    return;
  }

  const long available_frames =
      (long)(jack_ringbuffer_read_space(play) / frame_bytes);
  const long target_frames =
      (available_frames < nframes_long) ? available_frames : nframes_long;

  if (target_frames <= 0)
  {
    atomic_exchange_long(&drv->underrun_count, 1);
    JACK_silence_outputs(jack_out, chs, nframes);
    return;
  }

  jack_ringbuffer_data_t vec[2];
  jack_ringbuffer_get_read_vector(play, vec);

  long frames_done = 0;

  for (int v = 0; v < 2 && frames_done < target_frames; v++)
  {
    const float *src = (const float *)vec[v].buf;
    long vec_frames = vec[v].len / frame_bytes;
    long remaining = target_frames - frames_done;
    long to_copy = (vec_frames < remaining) ? vec_frames : remaining;

    if (to_copy <= 0)
      continue;

    if (chs == 2)
    {
      JACK_deinterleave_stereo(jack_out[0] + frames_done,
                               jack_out[1] + frames_done,
                               src,
                               to_copy);
    }
    else if (chs == 1)
    {
      memcpy(jack_out[0] + frames_done,
             src,
             (size_t)to_copy * sizeof(float));
    }
    else
    {
      for (int ch = 0; ch < chs; ch++)
      {
        float *dst = jack_out[ch] + frames_done;
        const float *s = src + ch;

        for (long f = 0; f < to_copy; f++)
          dst[f] = s[f * chs];
      }
    }

    frames_done += to_copy;
  }

  if (frames_done < nframes_long)
  {
    atomic_exchange_long(&drv->underrun_count, 1);

    long zero_frames = nframes_long - frames_done;
    for (int ch = 0; ch < chs; ch++)
      memset(jack_out[ch] + frames_done, 0, zero_frames * sizeof(float));
  }

  JACK_apply_output_volume(drv, jack_out, chs, nframes);
  jack_ringbuffer_read_advance(play, frames_done * frame_bytes);
}


static void
JACK_callback_capture(jack_driver_t *drv, jack_nframes_t nframes)
{
  if (!drv || drv->num_input_channels == 0)
    return;

  if (drv->num_input_channels > MAX_INPUT_PORTS)
    return;

  const int chs = (int)drv->num_input_channels;
  const long nframes_long = (long)nframes;
  const size_t frame_bytes = drv->bytes_per_jack_input_frame;

  if (frame_bytes == 0)
    return;

  jack_ringbuffer_t *rec = JACK_LoadRing(&drv->pRecPtr);
  if (!rec)
    return;

  const long writable_frames =
      (long)(jack_ringbuffer_write_space(rec) / frame_bytes);
  const long frames_to_write =
      (nframes_long < writable_frames) ? nframes_long : writable_frames;

  if (frames_to_write <= 0)
  {
    __sync_add_and_fetch(&drv->input_overrun_count, 1);
    return;
  }

  if (frames_to_write < nframes_long)
    __sync_add_and_fetch(&drv->input_overrun_count, 1);

  float *jack_in[MAX_INPUT_PORTS];

  for (int ch = 0; ch < chs; ch++)
  {
    if (!drv->input_port[ch])
      return;

    jack_in[ch] = (float *)jack_port_get_buffer(drv->input_port[ch], nframes);
    if (!jack_in[ch])
      return;
  }

  jack_ringbuffer_data_t vec[2];
  jack_ringbuffer_get_write_vector(rec, vec);

  long frames_done = 0;

  for (int v = 0; v < 2 && frames_done < frames_to_write; v++)
  {
    float *dst = (float *)vec[v].buf;
    long vec_frames = vec[v].len / frame_bytes;
    long remaining = frames_to_write - frames_done;
    long to_copy = (vec_frames < remaining) ? vec_frames : remaining;

    if (to_copy <= 0)
      continue;

    if (chs == 2)
    {
      JACK_interleave_stereo(dst,
                             jack_in[0] + frames_done,
                             jack_in[1] + frames_done,
                             to_copy);
    }
    else if (chs == 1)
    {
      memcpy(dst,
             jack_in[0] + frames_done,
             (size_t)to_copy * sizeof(float));
    }
    else
    {
      for (long f = 0; f < to_copy; f++)
      {
        for (int ch = 0; ch < chs; ch++)
          dst[(f * chs) + ch] = jack_in[ch][frames_done + f];
      }
    }

    frames_done += to_copy;
  }

  jack_ringbuffer_write_advance(rec, frames_done * frame_bytes);
}

static void
JACK_callback_silence(jack_driver_t *drv, jack_nframes_t nframes)
{
  unsigned long chs = drv->num_output_channels;

  if (chs > MAX_OUTPUT_PORTS)
    chs = MAX_OUTPUT_PORTS;

  for (unsigned long ch = 0; ch < chs; ch++)
  {
    jack_port_t *port = drv->output_port[ch];
    float *out;

    if (!port)
      continue;

    out = (float *)jack_port_get_buffer(port, nframes);
    if (out)
      memset(out, 0, (size_t)nframes * sizeof(float));
  }
}

/*
 * JACK process thread: no locks, no allocation, no logging.
 * rt_seq is odd for the duration of the cycle (see JACK_RetireRingbuffer).
 */
static int JACK_callback(jack_nframes_t nframes, void *arg)
{
  jack_driver_t *drv = (jack_driver_t *)arg;

  if (!drv)
    return 0;

  atomic_add_fetch_ulong(&drv->rt_seq, 1);

  /* hardware clock: counts every cycle from activation on */
  atomic_add_fetch_ulong(&drv->last_hw_frame_count, (unsigned long)nframes);

  if (!atomic_load_int(&drv->rt_enabled))
  {
    JACK_callback_silence(drv, nframes);
  }
  else
  {
    atomic_store_int(&drv->cb_active, TRUE);

    JACK_update_played_position(drv);

    JACK_callback_capture(drv, nframes);
    JACK_callback_playback(drv, nframes);
  }

  atomic_add_fetch_ulong(&drv->rt_seq, 1);

  return 0;
}

/*
 * JACK notification thread: record the new rate. The resamplers, ratios and
 * ringbuffers are rebuilt by the next JACK_Write / JACK_Read.
 */
int JACK_srate(nframes_t nframes, void *arg)
{
  jack_driver_t *drv = (jack_driver_t *)arg;

  atomic_store_long(&drv->pending_jack_sample_rate, (long)nframes);
  atomic_store_int(&drv->srate_pending, TRUE);

  return 0;
}

/*
 * Called by JACK when the server goes away. Must behave like an async signal
 * handler and may not call jack_client_close(): only mark the driver dead.
 * The client is closed and its resources freed by the next JACK_Write /
 * JACK_Read (JACK_ServiceLocked) or by JACK_Close.
 */
void JACK_shutdown(void *arg)
{
  jack_driver_t *drv = (jack_driver_t *)arg;

  if (!drv)
    return;

  atomic_store_int(&drv->rt_enabled, FALSE);
  atomic_store_int(&drv->cb_active, FALSE);
  atomic_store_int(&drv->state, CLOSED);
  atomic_store_int(&drv->shutdown_pending, TRUE);
  atomic_store_int(&drv->jackd_died, TRUE);
}

#define JACK_RESAMPLE_MAX_CLIENT_FRAMES 8192
#define JACK_RESAMPLE_BUF_ALIGNMENT     32

static enum AVSampleFormat JACK_ClientSampleFormat(jack_driver_t *drv)
{
  return (drv->bits_per_channel == 16) ? AV_SAMPLE_FMT_S16 : AV_SAMPLE_FMT_U8;
}

/*
 * (Re)build the client -> JACK resampler and its output buffer for the
 * current jack_sample_rate. Never called while the resampler is in use:
 * either the client is not active yet or drv->mutex is held.
 */
static int JACK_BuildOutputResampler(jack_driver_t *drv)
{
  const enum AVSampleFormat client_fmt = JACK_ClientSampleFormat(drv);

  if (drv->swr_ctx)
    swr_free(&drv->swr_ctx);

  if (drv->resample_buf)
  {
    free(drv->resample_buf);
    drv->resample_buf = NULL;
  }
  drv->resample_buf_frames = 0;

  if (drv->jack_sample_rate <= 0 || drv->client_sample_rate <= 0)
    return -1;

#if LIBAVUTIL_VERSION_MAJOR >= 57
  AVChannelLayout out_layout;
  AVChannelLayout in_layout;

  av_channel_layout_default(&out_layout, drv->num_output_channels);
  av_channel_layout_default(&in_layout, drv->num_output_channels);

  drv->swr_ctx = NULL;

  swr_alloc_set_opts2(
      &drv->swr_ctx,
      &out_layout,
      AV_SAMPLE_FMT_FLT,
      drv->jack_sample_rate,
      &in_layout,
      client_fmt,
      drv->client_sample_rate,
      0,
      NULL);

  av_channel_layout_uninit(&out_layout);
  av_channel_layout_uninit(&in_layout);
#else
  drv->swr_ctx = swr_alloc_set_opts(
      NULL,
      av_get_default_channel_layout(drv->num_output_channels),
      AV_SAMPLE_FMT_FLT,
      drv->jack_sample_rate,
      av_get_default_channel_layout(drv->num_output_channels),
      client_fmt,
      drv->client_sample_rate,
      0,
      NULL);
#endif

  if (!drv->swr_ctx || swr_init(drv->swr_ctx) < 0)
  {
    veejay_msg(VEEJAY_MSG_ERROR,
               "[AUDIO] Failed to initialize output resampler context");
    if (drv->swr_ctx)
      swr_free(&drv->swr_ctx);
    return -1;
  }

  const long max_out_frames =
      (long)ceil(
          (double)JACK_RESAMPLE_MAX_CLIENT_FRAMES *
          (double)drv->jack_sample_rate /
          (double)drv->client_sample_rate) +
      32;

  size_t size =
      max_out_frames *
      drv->num_output_channels *
      sizeof(float);

  int err = posix_memalign((void **)&drv->resample_buf, JACK_RESAMPLE_BUF_ALIGNMENT, size);
  if (err != 0 || !drv->resample_buf)
  {
    drv->resample_buf = NULL;
    veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO] Failed to allocate output resample buffer");
    return -1;
  }

  drv->resample_buf_frames = max_out_frames;

  return 0;
}

/* (Re)build the JACK -> client resampler and its input buffer, see above */
static int JACK_BuildInputResampler(jack_driver_t *drv)
{
  const enum AVSampleFormat client_fmt = JACK_ClientSampleFormat(drv);

  if (drv->swr_in_ctx)
    swr_free(&drv->swr_in_ctx);

  if (drv->input_resample_buf)
  {
    free(drv->input_resample_buf);
    drv->input_resample_buf = NULL;
  }
  drv->input_resample_buf_frames = 0;

  if (drv->jack_sample_rate <= 0 || drv->client_sample_rate <= 0)
    return -1;

#if LIBAVUTIL_VERSION_MAJOR >= 57
  AVChannelLayout out_layout;
  AVChannelLayout in_layout;

  av_channel_layout_default(&out_layout, drv->num_input_channels);
  av_channel_layout_default(&in_layout, drv->num_input_channels);

  drv->swr_in_ctx = NULL;

  swr_alloc_set_opts2(
      &drv->swr_in_ctx,
      &out_layout,
      client_fmt,
      drv->client_sample_rate,
      &in_layout,
      AV_SAMPLE_FMT_FLT,
      drv->jack_sample_rate,
      0,
      NULL);

  av_channel_layout_uninit(&out_layout);
  av_channel_layout_uninit(&in_layout);
#else
  drv->swr_in_ctx = swr_alloc_set_opts(
      NULL,
      av_get_default_channel_layout(drv->num_input_channels),
      client_fmt,
      drv->client_sample_rate,
      av_get_default_channel_layout(drv->num_input_channels),
      AV_SAMPLE_FMT_FLT,
      drv->jack_sample_rate,
      0,
      NULL);
#endif

  if (!drv->swr_in_ctx || swr_init(drv->swr_in_ctx) < 0)
  {
    veejay_msg(VEEJAY_MSG_ERROR,
               "[AUDIO] Failed to initialize input resampler context");
    if (drv->swr_in_ctx)
      swr_free(&drv->swr_in_ctx);
    return -1;
  }

  const long max_in_jack_frames =
      (long)ceil(
          (double)JACK_RESAMPLE_MAX_CLIENT_FRAMES *
          (double)drv->jack_sample_rate /
          (double)drv->client_sample_rate) +
      atomic_load_long(&drv->jack_buffer_size) +
      64;

  size_t size =
      max_in_jack_frames *
      drv->num_input_channels *
      sizeof(float);

  int err = posix_memalign((void **)&drv->input_resample_buf, JACK_RESAMPLE_BUF_ALIGNMENT, size);
  if (err != 0 || !drv->input_resample_buf)
  {
    drv->input_resample_buf = NULL;
    veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO] Failed to allocate input resample buffer");
    return -1;
  }

  drv->input_resample_buf_frames = max_in_jack_frames;

  return 0;
}

static void
JACK_Error(const char *desc)
{
  ERR("%s", desc);
}

static int
JACK_OpenDeviceRaw(jack_driver_t *drv)
{
  const char **ports;
  char *our_client_name = 0;
  unsigned int i;
  int failed = 0;

#if JACK_CLOSE_HACK

  if (drv->client)
  {
    if (drv->in_use)
      return ERR_OPENING_JACK;

    drv->in_use = TRUE;
    return ERR_SUCCESS;
  }
#endif

  jack_set_error_function(JACK_Error);

  pthread_mutex_lock(&client_name_mutex);

  int name_len = snprintf(NULL, 0, "%s_%d_%d%02d", client_name, getpid(),
                          drv->deviceID, drv->clientCtr + 1);

  our_client_name = (char *)vj_calloc(name_len + 1);

  if (our_client_name == NULL)
  {
    pthread_mutex_unlock(&client_name_mutex);
    ERR("Failed to allocate memory for client name.");
    return ERR_OPENING_JACK;
  }

  snprintf(our_client_name, name_len + 1, "%s_%d_%d%02d", client_name, getpid(),
           drv->deviceID, drv->clientCtr++);

  pthread_mutex_unlock(&client_name_mutex);

  jack_client_t *client;
#ifndef HAVE_JACK2
  if ((client = jack_client_new(our_client_name)) == 0)
#else
  jack_status_t status;
  if ((client = jack_client_open(our_client_name, JackNullOption | JackNoStartServer, &status)) == 0)
#endif
  {

    free(our_client_name);
    return ERR_OPENING_JACK;
  }

  free(our_client_name);

  /* a new client: forget the death of the previous one before JACK_shutdown
     can be registered for this one */
  atomic_store_int(&drv->rt_enabled, FALSE);
  atomic_store_int(&drv->shutdown_pending, FALSE);
  atomic_store_int(&drv->jackd_died, FALSE);
  atomic_store_int(&drv->resize_pending, FALSE);
  atomic_store_int(&drv->srate_pending, FALSE);
  atomic_store_uint(&drv->play_flush_req, 0);
  atomic_store_uint(&drv->play_flush_ack, 0);

  pthread_mutex_lock(&drv->handle_mutex);
  drv->client = client;
  pthread_mutex_unlock(&drv->handle_mutex);

  jack_set_process_callback(drv->client, JACK_callback, drv);

  jack_set_buffer_size_callback(drv->client, JACK_bufsize, drv);

  jack_set_sample_rate_callback(drv->client, JACK_srate, drv);

  jack_set_xrun_callback(drv->client, JACK_xrun_callback, drv);

  jack_on_shutdown(drv->client, JACK_shutdown, drv);

  drv->jack_sample_rate = jack_get_sample_rate(drv->client);
  atomic_store_long(&drv->jack_buffer_size, (long)jack_get_buffer_size(drv->client));

  if (drv->client_sample_rate <= 0)
    drv->client_sample_rate = drv->jack_sample_rate;

  JACK_RecalculateRatios(drv);

  if (drv->num_output_channels > 0 && JACK_BuildOutputResampler(drv) != 0)
    return -1;

  if (drv->num_input_channels > 0 && JACK_BuildInputResampler(drv) != 0)
    return -1;

  for (i = 0; i < drv->num_output_channels; i++)
  {
    char portname[32];
    JACK_FormatPortName(portname, sizeof(portname), "output", i);

    drv->output_port[i] = jack_port_register(drv->client, portname,
                                             JACK_DEFAULT_AUDIO_TYPE,
                                             JackPortIsOutput, 0);
    if (drv->output_port[i] == NULL)
    {
      ERR("Failed to register output port '%s'. Cannot continue connection.", portname);
      failed = 1;
      break;
    }
  }

  for (i = 0; i < drv->num_input_channels; i++)
  {
    char portname[32];
    JACK_FormatPortName(portname, sizeof(portname), "input", i);

    drv->input_port[i] = jack_port_register(drv->client, portname,
                                            JACK_DEFAULT_AUDIO_TYPE,
                                            JackPortIsInput, 0);
    if (drv->input_port[i] == NULL)
    {
      ERR("Failed to register input port '%s'.", portname);
      failed = 1;
      break;
    }
  }

  if (failed)
  {
    JACK_TeardownLocked(drv);
    return ERR_OPENING_JACK;
  }

#if JACK_CLOSE_HACK
  drv->in_use = TRUE;
#endif

  /* the ringbuffers exist before the process callback can run */
  JACK_ResizeRingBuffers(drv, drv->SPVF);

  if (jack_activate(drv->client))
  {
    ERR("cannot activate client");
    return ERR_OPENING_JACK;
  }

  const char *client_name_stable = jack_get_client_name(drv->client);
  if (client_name_stable == NULL)
  {
    ERR("FATAL: jack_get_client_name returned NULL after activation.");
    return ERR_OPENING_JACK;
  }

  for (i = 0; i < drv->num_output_channels; i++)
  {
    char full_portname[64];
    char portname_suffix[32];

    JACK_FormatPortName(portname_suffix, sizeof(portname_suffix), "output", i);

    snprintf(full_portname, sizeof(full_portname), "%s:%s", client_name_stable, portname_suffix);

    jack_port_t *active_port = jack_port_by_name(drv->client, full_portname);

    if (active_port != NULL)
    {
      /* the process callback may already read output_port[] */
      if (active_port != drv->output_port[i])
        drv->output_port[i] = active_port;
    }
    else
    {

      ERR("Failed to retrieve active port pointer for %s. Original pointer remains.", full_portname);
    }
  }

  if ((drv->num_output_channels > 0) &&
      (port_connection_mode == CONNECT_ALL ||
       port_connection_mode == CONNECT_OUTPUT))
  {
    if ((drv->jack_port_name_count == 0) || (drv->jack_port_name_count == 1))
    {
      if (drv->jack_port_name_count == 0)
      {

        ports = JACK_GetPreferredPlaybackPorts(drv);
      }
      else
      {
        ports = JACK_GetPortsAudioOrAny(drv,
                                      drv->jack_port_name[0],
                                      drv->jack_output_port_flags);
      }

      if (!ports)
      {
        WARN("No JACK playback target ports found; output ports remain available for manual wiring");
      }
      else
      {
        unsigned int connected = 0;
        unsigned int seen_usable = 0;
        const int default_autoconnect = (drv->jack_port_name_count == 0);

        for (i = 0; ports[i]; i++)
        {
          const int playback_target = JACK_PortLooksLikePlaybackTarget(ports[i]);

          if (!JACK_PortIsUsable(drv, ports[i], JackPortIsInput))
            continue;

          if (default_autoconnect)
          {
            if (!playback_target && JACK_PortLooksLikeNonPlaybackTarget(ports[i]))
              continue;

            if (connected >= drv->num_output_channels && !playback_target)
              break;
          }
          else if (connected >= drv->num_output_channels)
          {
            break;
          }

          seen_usable++;

          const int n = connected % drv->num_output_channels;

          if (jack_connect(drv->client,
                           jack_port_name(drv->output_port[n]),
                           ports[i]))
          {
            WARN("cannot connect output channel %d to JACK playback target '%s'",
                 n, ports[i]);
          }
          else
          {
            connected++;
          }
        }

        if (connected == 0)
        {
          WARN("No usable JACK playback target ports were connected; output ports remain available for manual wiring");
        }
        else if (!default_autoconnect && connected < drv->num_output_channels)
        {
          WARN("Only connected %u/%lu JACK playback output channels",
               connected,
               drv->num_output_channels);
        }

        if (seen_usable == 0)
        {
          WARN("No usable JACK playback targets found after filtering own/capture/monitor ports");
        }

        free(ports);
      }
    }
    else
    {
      for (i = 0; i < drv->jack_port_name_count && i < drv->num_output_channels; i++)
      {
        ports = JACK_GetPortsAudioOrAny(drv,
                               drv->jack_port_name[i],
                               drv->jack_output_port_flags);

        if (!ports)
        {
          WARN("jack_get_ports() found no playback target matching '%s'",
               drv->jack_port_name[i]);
          continue;
        }

        if (!JACK_PortIsUsable(drv, ports[0], JackPortIsInput))
        {
          WARN("skipping unusable JACK playback target '%s'", ports[0]);
          free(ports);
          continue;
        }

        if (jack_connect(drv->client,
                         jack_port_name(drv->output_port[i]),
                         ports[0]))
        {
          WARN("cannot connect output channel %u to JACK playback target '%s'",
               i, ports[0]);
          failed = 1;
        }

        free(ports);
      }
    }
  }

  if ((drv->num_input_channels > 0) &&
      (port_connection_mode == CONNECT_ALL))
  {
    if ((drv->jack_port_name_count == 0) || (drv->jack_port_name_count == 1))
    {
      if (drv->jack_port_name_count == 0)
      {
        ports = jack_get_ports(drv->client, NULL, JACK_DEFAULT_AUDIO_TYPE, drv->jack_input_port_flags);
      }
      else
      {
        ports = jack_get_ports(drv->client, drv->jack_port_name[0], JACK_DEFAULT_AUDIO_TYPE,
                               drv->jack_input_port_flags);
      }

      if (!ports)
      {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO] No JACK capture source ports found; input ports remain available for manual wiring");
      }
      else
      {
        unsigned int connected = 0;
        unsigned int seen_usable = 0;

        for (i = 0; ports[i]; i++)
        {
          if (!JACK_PortIsUsable(drv, ports[i], JackPortIsOutput))
            continue;

          seen_usable++;
          int n = connected % drv->num_input_channels;

          if (jack_connect(drv->client, ports[i], jack_port_name(drv->input_port[n])))
          {
            WARN("cannot connect JACK capture source %d('%s')", n, ports[i]);
          }

          connected++;

          if (port_connection_mode != CONNECT_ALL && connected >= drv->num_input_channels)
            break;
        }

        if (seen_usable == 0)
        {
          veejay_msg(VEEJAY_MSG_WARNING,
                     "[AUDIO] No usable external JACK audio capture sources found; input ports remain available for manual wiring");
        }

        free(ports);
      }
    }
    else
    {
      for (i = 0; i < drv->jack_port_name_count; i++)
      {
        ports = jack_get_ports(drv->client, drv->jack_port_name[i], JACK_DEFAULT_AUDIO_TYPE,
                               drv->jack_input_port_flags);

        if (!ports)
        {
          WARN("jack_get_ports() found no capture source matching '%s'",
               drv->jack_port_name[i]);
          continue;
        }

        int n = i % drv->num_input_channels;

        if (!JACK_PortIsUsable(drv, ports[0], JackPortIsOutput))
        {
          WARN("skipping unusable JACK capture source '%s'", ports[0]);
          free(ports);
          continue;
        }

        if (jack_connect(drv->client, ports[0], jack_port_name(drv->input_port[n])))
        {
          WARN("cannot connect JACK capture source '%s' to input port %d",
               ports[0], n);
        }

        free(ports);
      }
    }
  }

  if (failed)
  {
    JACK_TeardownLocked(drv);
    return ERR_OPENING_JACK;
  }

  atomic_store_int(&drv->state, PAUSED);
  atomic_store_int(&drv->rt_enabled, TRUE);

  return ERR_SUCCESS;
}

static int
JACK_OpenDevice(jack_driver_t *drv)
{
  if (!JACK_ReconnectAllowed(drv))
    return ERR_OPENING_JACK;

  int retval = JACK_OpenDeviceRaw(drv);

  if (retval == ERR_SUCCESS)
  {
    JACK_ResetReconnectPolicy(drv);
    return ERR_SUCCESS;
  }

  if (drv && drv->client)
    JACK_TeardownLocked(drv);

  JACK_RecordOpenFailure(drv, retval);
  return retval;
}

#if JACK_CLOSE_HACK
static void
JACK_CloseDevice(jack_driver_t *drv, bool close_client)
#else
static void
JACK_CloseDevice(jack_driver_t *drv)
#endif
{
  unsigned int i;

  /* called with drv->mutex held, never from a JACK callback */
#if JACK_CLOSE_HACK
  if (close_client)
  {
#endif
    JACK_TeardownLocked(drv);

    if (drv->jack_port_name_count > 0 && drv->jack_port_name != NULL)
    {
      for (i = 0; i < drv->jack_port_name_count; i++)
        free(drv->jack_port_name[i]);
      free(drv->jack_port_name);
      drv->jack_port_name = NULL;
    }
    drv->jack_port_name_count = 0;

#if JACK_CLOSE_HACK
  }
  else
  {
    drv->in_use = FALSE;

    if (!drv->client)
    {

    }
  }
#endif
}

static void
JACK_ResetFromDriver(jack_driver_t *drv)
{
  if (!drv)
    return;

  atomic_exchange_int(&drv->state, RESET);
}

void JACK_Reset(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  JACK_ResetFromDriver(drv);
}

int JACK_Open(int *deviceID, unsigned int bits_per_channel, unsigned long *rate,
              int channels, double SPVF)
{
  return JACK_OpenEx(deviceID, bits_per_channel,
                     rate,
                     0, channels,
                     NULL, 0, JackPortIsPhysical, SPVF);
}

/* called with device_mutex and drv->mutex held */
static int JACK_OpenExLocked(jack_driver_t *drv, int *deviceID, unsigned int bits_per_channel,
                             unsigned long *rate,
                             unsigned int input_channels, unsigned int output_channels,
                             const char **jack_port_name,
                             unsigned int jack_port_name_count, unsigned long jack_port_flags, double SPVF)
{
  unsigned int i;
  int retval;

  atomic_exchange_int(&drv->state, STOPPED);
  atomic_exchange_uint(&drv->last_callback_frame, 0);
  atomic_exchange_ulong(&drv->written_client_bytes, 0);
  atomic_exchange_ulong(&drv->client_bytes, 0);
  atomic_exchange_ulong(&drv->played_client_bytes, 0);
  atomic_exchange_ulong(&drv->captured_client_bytes, 0);
  atomic_exchange_long(&drv->input_overrun_count, 0);

  if (output_channels > MAX_OUTPUT_PORTS || input_channels > MAX_INPUT_PORTS)
  {
    return ERR_TOO_MANY_CHANNELS;
  }

  drv->jack_output_port_flags = jack_port_flags | JackPortIsInput;
  drv->jack_input_port_flags = jack_port_flags | JackPortIsOutput;

  drv->in_use = FALSE;
  drv->client_sample_rate = *rate;
  drv->bits_per_channel = bits_per_channel;
  drv->num_input_channels = input_channels;
  drv->num_output_channels = output_channels;

  drv->bytes_per_input_frame = (drv->bits_per_channel * drv->num_input_channels) / 8;
  drv->bytes_per_output_frame = (drv->bits_per_channel * drv->num_output_channels) / 8;

  drv->bytes_per_jack_output_frame = sizeof(jack_default_audio_sample_t) * drv->num_output_channels;
  drv->bytes_per_jack_input_frame = sizeof(jack_default_audio_sample_t) * drv->num_input_channels;

  drv->SPVF = SPVF;

  drv->jack_port_name = NULL;
  drv->jack_port_name_count = 0;

  if (jack_port_name && jack_port_name_count > 0)
  {
    drv->jack_port_name = (char **)vj_calloc(sizeof(char *) * jack_port_name_count);
    if (!drv->jack_port_name)
      return ERR_OPENING_JACK;

    for (i = 0; i < jack_port_name_count; i++)
    {
      if (!jack_port_name[i])
        continue;

      size_t len = strlen(jack_port_name[i]);
      drv->jack_port_name[i] = (char *)vj_calloc(len + 1);
      if (!drv->jack_port_name[i])
      {
        for (unsigned int j = 0; j < i; j++)
          free(drv->jack_port_name[j]);
        free(drv->jack_port_name);
        drv->jack_port_name = NULL;
        drv->jack_port_name_count = 0;
        return ERR_OPENING_JACK;
      }

      memcpy(drv->jack_port_name[i], jack_port_name[i], len);
    }

    drv->jack_port_name_count = jack_port_name_count;
  }

  retval = JACK_OpenDevice(drv);
  if (retval != ERR_SUCCESS)
  {
    /* the client was torn down by JACK_OpenDevice; drop the port names */
    if (drv->jack_port_name)
    {
      for (i = 0; i < drv->jack_port_name_count; i++)
        free(drv->jack_port_name[i]);
      free(drv->jack_port_name);
      drv->jack_port_name = NULL;
    }
    drv->jack_port_name_count = 0;
    return retval;
  }

  JACK_RecalculateRatios(drv);
  JACK_ResizeRingBuffers(drv, SPVF);

  jack_nframes_t buffer_size = jack_get_buffer_size(drv->client);
  atomic_store_long(&drv->jack_buffer_size, (long)buffer_size);
  drv->allocated = TRUE;
  *deviceID = drv->deviceID;

  return ERR_SUCCESS;
}

int JACK_OpenEx(int *deviceID, unsigned int bits_per_channel,
                unsigned long *rate,
                unsigned int input_channels, unsigned int output_channels,
                const char **jack_port_name,
                unsigned int jack_port_name_count, unsigned long jack_port_flags, double SPVF)
{
  jack_driver_t *drv = 0;
  unsigned int i;
  int retval;

  if (input_channels < 1 && output_channels < 1)
  {
    ERR("no input OR output channels, nothing to do");
    return ERR_OPENING_JACK;
  }

  pthread_mutex_lock(&device_mutex);

  for (i = 0; i < MAX_OUTDEVICES; i++)
  {
    if (!outDev[i].allocated)
    {
      drv = &outDev[i];
      break;
    }
  }

  if (!drv)
  {
    pthread_mutex_unlock(&device_mutex);
    ERR("no more devices available");
    return ERR_OPENING_JACK;
  }

  /* raised before locking, so I/O paths never wait behind the open */
  JACK_LifecycleEnter(drv);
  pthread_mutex_lock(&drv->mutex);

  retval = JACK_OpenExLocked(drv, deviceID, bits_per_channel, rate,
                             input_channels, output_channels,
                             jack_port_name, jack_port_name_count,
                             jack_port_flags, SPVF);

  if (retval != ERR_SUCCESS && !drv->allocated)
  {
    /* the slot stays free: forget the failure so the next open starts
       with a fresh reconnect policy instead of a used-up one */
    JACK_ResetReconnectPolicy(drv);
    atomic_store_int(&drv->shutdown_pending, FALSE);
    atomic_store_int(&drv->jackd_died, FALSE);
  }

  pthread_mutex_unlock(&drv->mutex);
  JACK_LifecycleLeave(drv);
  pthread_mutex_unlock(&device_mutex);

  return retval;
}

int JACK_Close(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  if (!drv)
    return -1;

  pthread_mutex_lock(&device_mutex);

  if (!drv->allocated)
  {
    pthread_mutex_unlock(&device_mutex);
    return -1;
  }

  /* raised before locking: I/O paths waiting for the lock give up */
  JACK_LifecycleEnter(drv);
  pthread_mutex_lock(&drv->mutex);

  atomic_exchange_int(&drv->state, CLOSED);

#if JACK_CLOSE_HACK
  JACK_CloseDevice(drv, TRUE);
#else
  JACK_CloseDevice(drv);
#endif

  JACK_ResetReconnectPolicy(drv);

  atomic_store_int(&drv->shutdown_pending, FALSE);
  atomic_store_int(&drv->jackd_died, FALSE);
  atomic_store_int(&drv->play_reset_pending, FALSE);
  atomic_store_int(&drv->rec_reset_pending, FALSE);

  drv->allocated = FALSE;
  atomic_exchange_int(&drv->in_use, FALSE);

  pthread_mutex_unlock(&drv->mutex);
  JACK_LifecycleLeave(drv);
  pthread_mutex_unlock(&device_mutex);

  return 0;
}

void JACK_Flush(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  JACK_flush(drv);
}

static long JACK_RingbufferWriteFrames(jack_driver_t *drv, jack_ringbuffer_t *play, const float *src, long frames)
{
  jack_ringbuffer_data_t vec[2];
  jack_ringbuffer_get_write_vector(play, vec);

  long frames_written = 0;
  const int chs = (int)drv->num_output_channels;
  const size_t frame_bytes = drv->bytes_per_jack_output_frame;

  for (int v = 0; v < 2 && frames_written < frames; v++)
  {
    const long vec_frames = vec[v].len / frame_bytes;
    const long remaining = frames - frames_written;
    const long to_copy = (remaining < vec_frames) ? remaining : vec_frames;

    if (to_copy <= 0)
      continue;

    memcpy(vec[v].buf,
           src + frames_written * chs,
           (size_t)to_copy * frame_bytes);

    frames_written += to_copy;
  }

  jack_ringbuffer_write_advance(
      play,
      (size_t)frames_written * frame_bytes);

  return frames_written;
}

static void JACK_add_accepted_output_bytes(jack_driver_t *drv,
                                           unsigned long bytes)
{
  if (!drv || bytes == 0)
    return;

  atomic_add_fetch_ulong(&drv->client_bytes, bytes);
  atomic_add_fetch_ulong(&drv->written_client_bytes, bytes);
}

/* called with drv->mutex held */
static long JACK_WriteLocked(jack_driver_t *drv, unsigned char *data, unsigned long bytes)
{
  if (!JACK_ServiceLocked(drv))
    return 0;

  /* only this thread (holding drv->mutex) swaps pPlayPtr: load it once */
  jack_ringbuffer_t *play = (jack_ringbuffer_t *)drv->pPlayPtr;

  if (drv->num_output_channels == 0 || !play || !drv->swr_ctx || !drv->resample_buf)
    return 0;

  const int output_channels = (int)drv->num_output_channels;
  const int bytes_per_sample = (drv->bits_per_channel == 16) ? 2 : 1;
  const int bytes_per_frame = bytes_per_sample * output_channels;
  const size_t jack_frame_bytes = drv->bytes_per_jack_output_frame;

  if (bytes_per_frame <= 0 || jack_frame_bytes == 0)
    return 0;

  const long in_frames = bytes / bytes_per_frame;

  if (in_frames <= 0)
    return 0;

  if (atomic_load_int(&drv->input_passthrough))
  {
    JACK_add_accepted_output_bytes(
        drv,
        (unsigned long)in_frames * (unsigned long)bytes_per_frame);
    return in_frames;
  }

  /* wait until the process thread has drained the playback ring */
  if (atomic_load_uint(&drv->play_flush_ack) != atomic_load_uint(&drv->play_flush_req))
    return 0;

  long out_required = JACK_get_required_free_frames(drv, (int)in_frames);
  int out_frames_needed = (int)out_required;

  if (out_frames_needed <= 0)
    return 0;

  if (out_frames_needed > drv->resample_buf_frames)
  {
    int upper = swr_get_out_samples(drv->swr_ctx, in_frames);
    WARN("JACK_Write block too large for resample buffer: client=%ld jack_required=%d upper=%d cap=%ld delay=%" PRId64 " rates=%ld/%ld",
         in_frames,
         out_frames_needed,
         upper,
         drv->resample_buf_frames,
         swr_get_delay(drv->swr_ctx, drv->client_sample_rate),
         drv->client_sample_rate,
         drv->jack_sample_rate);
    return 0;
  }

  const size_t rb_write_space = jack_ringbuffer_write_space(play);
  const long rb_frames_capacity = rb_write_space / jack_frame_bytes;

  if (rb_frames_capacity < out_frames_needed)
    return 0;

  const uint8_t *in_ptr = data;
  float *out_ptr = drv->resample_buf;

  const int out_frames = swr_convert(
      drv->swr_ctx,
      (uint8_t **)&out_ptr,
      out_frames_needed,
      (const uint8_t **)&in_ptr,
      in_frames);

  if (out_frames <= 0)
    return 0;

  long jack_frames_written = JACK_RingbufferWriteFrames(drv, play, out_ptr, out_frames);

  if (jack_frames_written != out_frames)
    return 0;

  JACK_add_accepted_output_bytes(
      drv,
      (unsigned long)in_frames * (unsigned long)bytes_per_frame);

  return in_frames;
}

long JACK_Write(int deviceID, unsigned char *data, unsigned long bytes)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  long ret;

  if (!drv || !data || bytes == 0)
    return 0;

  /* busy with open/close/reconnect: back-pressure */
  if (!JACK_LockIO(drv))
    return 0;

  ret = JACK_WriteLocked(drv, data, bytes);

  pthread_mutex_unlock(&drv->mutex);

  return ret;
}

static long
JACK_RingbufferReadFramesToFloat(jack_driver_t *drv, jack_ringbuffer_t *rec, float *dst, long frames)
{
  if (!drv || !rec || !dst || frames <= 0)
    return 0;

  const int chs = drv->num_input_channels;
  const size_t frame_bytes = drv->bytes_per_jack_input_frame;

  if (chs <= 0 || frame_bytes == 0)
    return 0;

  jack_ringbuffer_data_t vec[2];
  jack_ringbuffer_get_read_vector(rec, vec);

  long frames_read = 0;

  for (int v = 0; v < 2 && frames_read < frames; v++)
  {
    const long vec_frames = vec[v].len / frame_bytes;
    const long remaining = frames - frames_read;
    const long to_copy = (remaining < vec_frames) ? remaining : vec_frames;

    if (to_copy <= 0)
      continue;

    memcpy(
        dst + frames_read * chs,
        vec[v].buf,
        (size_t)to_copy * frame_bytes);

    frames_read += to_copy;
  }

  jack_ringbuffer_read_advance(rec, frames_read * frame_bytes);

  return frames_read;
}

/* called with drv->mutex held */
static long JACK_ReadLocked(jack_driver_t *drv, unsigned char *data, unsigned long bytes)
{
  if (!JACK_ServiceLocked(drv))
    return 0;

  /* only threads holding drv->mutex swap pRecPtr: load it once */
  jack_ringbuffer_t *rec = (jack_ringbuffer_t *)drv->pRecPtr;

  if (drv->num_input_channels == 0 || !rec || !drv->swr_in_ctx || !drv->input_resample_buf)
    return 0;

  if (drv->bytes_per_jack_input_frame == 0)
    return 0;

  const int input_channels = (int)drv->num_input_channels;
  const int bytes_per_sample = (drv->bits_per_channel == 16) ? 2 : 1;
  const int bytes_per_frame = bytes_per_sample * input_channels;
  const size_t jack_frame_bytes = drv->bytes_per_jack_input_frame;
  const long max_chunk_jack_frames = drv->input_resample_buf_frames;

  if (bytes_per_frame <= 0 || max_chunk_jack_frames <= 0)
    return 0;

  const long target_client_frames = bytes / bytes_per_frame;

  if (target_client_frames <= 0)
    return 0;

  long client_frames_done = 0;

  while (client_frames_done < target_client_frames)
  {
    const size_t available_bytes = jack_ringbuffer_read_space(rec);
    const long available_jack_frames = (long)(available_bytes / jack_frame_bytes);

    if (available_jack_frames <= 0)
      break;

    const long remaining_client_frames = target_client_frames - client_frames_done;
    const long desired_jack_frames =
        JACK_rescale_client_to_jack_frames_ceil(drv, remaining_client_frames) + 8;

    long chunk_jack_frames =
        (available_jack_frames < desired_jack_frames)
            ? available_jack_frames
            : desired_jack_frames;
    chunk_jack_frames =
        (chunk_jack_frames < max_chunk_jack_frames)
            ? chunk_jack_frames
            : max_chunk_jack_frames;

    if (chunk_jack_frames <= 0)
      break;

    long read_jack_frames =
        JACK_RingbufferReadFramesToFloat(
            drv,
            rec,
            drv->input_resample_buf,
            chunk_jack_frames);

    if (read_jack_frames <= 0)
      break;

    const uint8_t *in_ptr = (const uint8_t *)drv->input_resample_buf;
    uint8_t *out_ptr =
        data + (client_frames_done * bytes_per_frame);

    const int out_capacity =
        (int)(target_client_frames - client_frames_done);

    const int out_frames = swr_convert(
        drv->swr_in_ctx,
        &out_ptr,
        out_capacity,
        (const uint8_t **)&in_ptr,
        (int)read_jack_frames);

    if (out_frames < 0)
      break;

    if (out_frames == 0 && read_jack_frames < chunk_jack_frames)
      break;

    client_frames_done += out_frames;

    if (read_jack_frames < chunk_jack_frames)
      break;
  }

  const unsigned long bytes_done =
      (unsigned long)(client_frames_done * bytes_per_frame);

  if (bytes_done > 0)
    atomic_add_fetch_ulong(&drv->captured_client_bytes, bytes_done);

  return (long)bytes_done;
}

long JACK_Read(int deviceID, unsigned char *data, unsigned long bytes)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  long ret;

  if (!drv || !data || bytes == 0)
    return 0;

  /* busy with open/close/reconnect: no data */
  if (!JACK_LockIO(drv))
    return 0;

  ret = JACK_ReadLocked(drv, data, bytes);

  pthread_mutex_unlock(&drv->mutex);

  return ret;
}

static int
JACK_SetVolumeForChannelFromDriver(jack_driver_t *drv,
                                   unsigned int channel, unsigned int volume)
{
  if (!drv || channel >= drv->num_output_channels)
    return 1;

  volume = (volume > 100) ? 100 : volume;

  atomic_exchange_uint(&drv->volume[channel], volume);

  return ERR_SUCCESS;
}

int JACK_SetVolumeForChannel(int deviceID, unsigned int channel,
                             unsigned int volume)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  int retval = JACK_SetVolumeForChannelFromDriver(drv, channel, volume);
  return retval;
}

int JACK_SetAllVolume(int deviceID, unsigned int volume)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  unsigned int i;

  if (!drv)
    return 1;

  for (i = 0; i < drv->num_output_channels; i++)
  {
    if (JACK_SetVolumeForChannelFromDriver(drv, i, volume) != ERR_SUCCESS)
    {
      return 1;
    }
  }

  return ERR_SUCCESS;
}

void JACK_GetVolumeForChannel(int deviceID, unsigned int channel,
                              unsigned int *volume)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);

  if (!drv)
    return;

  if (channel >= drv->num_output_channels)
  {
    ERR("asking for channel index %d but we only have %d channels",
        channel, drv->num_output_channels);
    return;
  }

  if (volume)
  {
    *volume = atomic_load_uint(&drv->volume[channel]);
  }
}

int JACK_SetVolumeEffectType(int deviceID, int type)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  if (!drv)
    return LINEAR;

  int retval = atomic_exchange_int(&drv->volumeEffectType, type);

  return retval;
}

int JACK_SetState(int deviceID, int state)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  if (!drv)
    return -1;

  atomic_exchange_int(&drv->state, state);

  if (__sync_add_and_fetch(&drv->state, 0) == RESET)
  {
    atomic_exchange_ulong(&drv->written_client_bytes, 0);
    atomic_exchange_ulong(&drv->played_client_bytes, 0);
    atomic_exchange_ulong(&drv->client_bytes, 0);
    atomic_exchange_long(&drv->position_byte_offset, 0);

    JACK_flush(drv);

    atomic_exchange_ulong(&drv->captured_client_bytes, 0);

    atomic_exchange_int(&drv->state, STOPPED);
    veejay_msg(0, "[AUDIO] Jack playback/capture stopped");
  }

  return 0;
}

int JACK_XRUNHandled(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  if (!drv)
    return -1;
  return atomic_exchange_int(&drv->xrun_flag,0);
}

int JACK_GetCallbackActive(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);

  if (!drv || !drv->allocated)
  {
    return CLOSED;
  }

  return atomic_load_int(&drv->cb_active);
}

int JACK_GetState(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);

  if (!drv || !drv->allocated)
  {
    return CLOSED;
  }

  int return_val = atomic_load_int(&drv->state);

  return return_val;
}

unsigned long
JACK_GetOutputBytesPerSecondFromDriver(jack_driver_t *drv)
{
  if (!drv)
    return 0;

  unsigned long bytes_per_frame = drv->bytes_per_output_frame;
  long sample_rate = drv->client_sample_rate;

  return bytes_per_frame * sample_rate;
}

unsigned long
JACK_GetOutputBytesPerSecond(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  unsigned long return_val;

  return_val = JACK_GetOutputBytesPerSecondFromDriver(drv);

  return return_val;
}

static long
JACK_GetInputBytesPerSecondFromDriver(jack_driver_t *drv)
{
  if (!drv)
    return 0;

  unsigned long bytes_per_frame = drv->bytes_per_input_frame;
  long sample_rate = drv->client_sample_rate;

  return (long)(bytes_per_frame * sample_rate);
}

unsigned long
JACK_GetInputBytesPerSecond(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  long return_val;
  ;
  return_val = JACK_GetInputBytesPerSecondFromDriver(drv);
  ;

  return return_val;
}

unsigned long
JACK_GetBytesPerInputFrame(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);

  if (!drv)
    return 0;

  return (unsigned long)drv->bytes_per_input_frame;
}

unsigned long
JACK_GetInputBytesStored(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);

  if (!drv || drv->bytes_per_jack_input_frame == 0)
    return 0;

  pthread_mutex_lock(&drv->handle_mutex);
  jack_ringbuffer_t *rec = (jack_ringbuffer_t *)drv->pRecPtr;
  size_t bytes_in_rb = rec ? jack_ringbuffer_read_space(rec) : 0;
  pthread_mutex_unlock(&drv->handle_mutex);

  unsigned long jack_frames =
      (unsigned long)(bytes_in_rb / drv->bytes_per_jack_input_frame);

  unsigned long client_frames =
      JACK_RescaleJackFramesToClientFramesRound(drv, jack_frames);

  return client_frames * drv->bytes_per_input_frame;
}

long
JACK_GetInputOverruns(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);

  if (!drv)
    return 0;

  return atomic_load_long(&drv->input_overrun_count);
}

/*
 * The rates are loaded once: a teardown on another thread may zero
 * jack_sample_rate between the check and the division.
 */
static unsigned long
JACK_RescaleJackFramesToClientFramesFloor(jack_driver_t *drv, unsigned long jack_frames)
{
  if (!drv || jack_frames == 0)
    return 0;

  const long jack_rate = drv->jack_sample_rate;
  const long client_rate = drv->client_sample_rate;

  if (jack_rate <= 0 || client_rate <= 0 || jack_rate == client_rate)
    return jack_frames;

  return (unsigned long)(((uint64_t)jack_frames *
                          (uint64_t)client_rate) /
                         (uint64_t)jack_rate);
}

static unsigned long
JACK_RescaleJackFramesToClientFramesRound(jack_driver_t *drv, unsigned long jack_frames)
{
  if (!drv || jack_frames == 0)
    return 0;

  const long jack_rate = drv->jack_sample_rate;
  const long client_rate = drv->client_sample_rate;

  if (jack_rate <= 0 || client_rate <= 0 || jack_rate == client_rate)
    return jack_frames;

  return (unsigned long)((((uint64_t)jack_frames *
                           (uint64_t)client_rate) +
                          ((uint64_t)jack_rate / 2ULL)) /
                         (uint64_t)jack_rate);
}

static unsigned long
JACK_JackFramesToClientBytesFloor(jack_driver_t *drv,
                                  unsigned long jack_frames,
                                  unsigned long client_frame_size)
{
  unsigned long client_frames =
      JACK_RescaleJackFramesToClientFramesFloor(drv, jack_frames);

  return client_frames * client_frame_size;
}

/* read space of the playback ring, safe against a concurrent swap/free */
static size_t JACK_PlayReadSpace(jack_driver_t *drv, int *valid)
{
  size_t n = 0;

  pthread_mutex_lock(&drv->handle_mutex);
  jack_ringbuffer_t *play = (jack_ringbuffer_t *)drv->pPlayPtr;
  if (play)
    n = jack_ringbuffer_read_space(play);
  pthread_mutex_unlock(&drv->handle_mutex);

  if (valid)
    *valid = (play != NULL);

  return n;
}

/* write space of the playback ring, safe against a concurrent swap/free */
static size_t JACK_PlayWriteSpace(jack_driver_t *drv, int *valid)
{
  size_t n = 0;

  pthread_mutex_lock(&drv->handle_mutex);
  jack_ringbuffer_t *play = (jack_ringbuffer_t *)drv->pPlayPtr;
  if (play)
    n = jack_ringbuffer_write_space(play);
  pthread_mutex_unlock(&drv->handle_mutex);

  if (valid)
    *valid = (play != NULL);

  return n;
}

static long
JACK_GetBytesStoredFromDriver(jack_driver_t *drv)
{
  int valid = 0;

  if (!drv)
    return 0;

  unsigned long jack_frame_size = drv->bytes_per_jack_output_frame;
  unsigned long client_frame_size = drv->bytes_per_output_frame;

  if (jack_frame_size == 0 || client_frame_size == 0)
    return 0;

  const size_t read_space = JACK_PlayReadSpace(drv, &valid);
  if (!valid)
    return 0;

  const long period = atomic_load_long(&drv->jack_buffer_size);
  unsigned long jack_frames =
      (unsigned long)(read_space / jack_frame_size);
  unsigned long reserve_jack_frames =
      (period > 0) ? (unsigned long)period : 0UL;

  if (jack_frames <= reserve_jack_frames)
    return 0;

  unsigned long effective_jack_frames = jack_frames - reserve_jack_frames;
  unsigned long client_bytes =
      JACK_JackFramesToClientBytesFloor(drv,
                                        effective_jack_frames,
                                        client_frame_size);

  return (long)client_bytes;
}

unsigned long
JACK_GetBytesStored(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  return (unsigned long)JACK_GetBytesStoredFromDriver(drv);
}

static unsigned long
JACK_GetBytesFreeSpaceFromDriver(jack_driver_t *drv)
{
  int valid = 0;

  if (!drv)
    return 0;

  unsigned long jack_frame_size = drv->bytes_per_jack_output_frame;
  unsigned long client_frame_size = drv->bytes_per_output_frame;

  if (jack_frame_size == 0 || client_frame_size == 0)
    return 0;

  const size_t write_space = JACK_PlayWriteSpace(drv, &valid);
  if (!valid)
    return 0;

  const long period = atomic_load_long(&drv->jack_buffer_size);
  unsigned long free_jack_frames =
      (unsigned long)(write_space / jack_frame_size);
  unsigned long reserve_jack_frames =
      (period > 0) ? (unsigned long)period : 0UL;

  if (free_jack_frames <= reserve_jack_frames)
    return 0;

  free_jack_frames -= reserve_jack_frames;

  return JACK_JackFramesToClientBytesFloor(drv,
                                           free_jack_frames,
                                           client_frame_size);
}

unsigned long
JACK_GetBytesFreeSpace(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  unsigned long return_val;

  return_val = JACK_GetBytesFreeSpaceFromDriver(drv);

  return return_val;
}

static unsigned long
JACK_GetPositionFromDriver(jack_driver_t *drv, int position, int type)
{
  if (!drv)
    return 0;

  long return_val = 0;
  long output_bytes_per_sec = JACK_GetOutputBytesPerSecondFromDriver(drv);

  if (atomic_load_int(&drv->state) == RESET)
  {
    return 0L;
  }

  if (type == WRITTEN)
  {
    return_val = atomic_load_ulong(&drv->client_bytes);
  }
  else if (type == WRITTEN_TO_JACK)
  {
    return_val = atomic_load_ulong(&drv->written_client_bytes);
  }
  else if (type == FRAMES_WRITTEN_TO_JACK)
  {
    return_val = atomic_load_ulong(&drv->written_client_bytes) / drv->bytes_per_output_frame;
  }
  else if (type == PLAYED)
  {
    return_val = atomic_load_ulong(&drv->played_client_bytes);

    jack_nframes_t current_jack_frame = 0;
    const long jack_rate = drv->jack_sample_rate;

    pthread_mutex_lock(&drv->handle_mutex);
    if (drv->client && !atomic_load_int(&drv->jackd_died))
      current_jack_frame = jack_frame_time(drv->client);
    pthread_mutex_unlock(&drv->handle_mutex);

    if (current_jack_frame != 0 && jack_rate > 0 && output_bytes_per_sec > 0)
    {
      jack_nframes_t last_cb_frame = atomic_load_uint(&drv->last_callback_frame);

      if (last_cb_frame != 0 && current_jack_frame > last_cb_frame)
      {
        const uint64_t frames_since_cb =
            (uint64_t)(current_jack_frame - last_cb_frame);
        const uint64_t bytes_since =
            (frames_since_cb *
             (uint64_t)drv->client_sample_rate *
             (uint64_t)drv->bytes_per_output_frame) /
            (uint64_t)jack_rate;

        return_val += (long)bytes_since;
      }
    }
  }

  return_val += atomic_load_long(&drv->position_byte_offset);

  if (position == MILLISECONDS)
  {
    return_val = (output_bytes_per_sec != 0)
                     ? (long)(((double)return_val / (double)output_bytes_per_sec) * 1000.0)
                     : 0;
  }

  return return_val;
}

static long JACK_get_underruns(jack_driver_t *drv)
{

  return atomic_load_long(&drv->underrun_count);
}

static double JACK_get_total_latency(jack_driver_t *drv)
{
  double latency = 0.0;

  if (!drv || drv->bytes_per_jack_output_frame == 0)
    return 0.0;

  pthread_mutex_lock(&drv->handle_mutex);

  jack_ringbuffer_t *play = (jack_ringbuffer_t *)drv->pPlayPtr;
  const long jack_rate = drv->jack_sample_rate;

  /* ports are only stable while the device is fully open (rt_enabled) */
  if (drv->client && play && jack_rate > 0 &&
      atomic_load_int(&drv->rt_enabled) && drv->output_port[0] &&
      !atomic_load_int(&drv->jackd_died))
  {
    jack_latency_range_t range;
    jack_port_get_latency_range(drv->output_port[0], JackPlaybackLatency, &range);

    const double inv_jack_rate = 1.0 / (double)jack_rate;
    const size_t bytes_buffered = jack_ringbuffer_read_space(play);
    const double ringbuffer_frames =
        (double)bytes_buffered / (double)drv->bytes_per_jack_output_frame;
    const jack_nframes_t frames_since_cycle =
        jack_frames_since_cycle_start(drv->client);

    latency = ((double)range.max +
               ringbuffer_frames +
               (double)frames_since_cycle) *
              inv_jack_rate;
  }

  pthread_mutex_unlock(&drv->handle_mutex);

  return latency;
}

static unsigned long JACK_get_played_frames_from_driver(jack_driver_t *drv)
{
  if (!drv)
    return 0;
  return atomic_load_ulong(&drv->last_hw_frame_count);
}

long JACK_GetPosition(int deviceID, int position, int type)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  long return_val;

  return_val = JACK_GetPositionFromDriver(drv, position, type);

  return return_val;
}

unsigned long
JACK_GetPlayedFramesFromDriver(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  return JACK_get_played_frames_from_driver(drv);
}

double
JACK_GetClockTime(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  jack_time_t usecs = 0;

  if (!drv || drv->jack_sample_rate <= 0)
    return 0.0;

  /*
   * last_hw_frame_count is intentionally a JACK process-cycle counter.  It
   * advances by one complete JACK period at callback entry and is useful for
   * queue accounting, but it is too coarse to be a video presentation clock.
   *
   * jack_frame_time() gives non-process threads JACK's continuously estimated
   * current frame time.  Convert that frame time through JACK's own time map
   * so callers get a continuous clock in seconds without involving the client
   * sample rate (and therefore without per-period resampling/rounding error).
   */
  pthread_mutex_lock(&drv->handle_mutex);
  if (drv->client && !atomic_load_int(&drv->jackd_died))
  {
    const jack_nframes_t frame = jack_frame_time(drv->client);
    usecs = jack_frames_to_time(drv->client, frame);
  }
  pthread_mutex_unlock(&drv->handle_mutex);

  if (usecs == 0)
    return 0.0;

  return (double)usecs / 1000000.0;
}

long JACK_GetUnderruns(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  return JACK_get_underruns(drv);
}

double
JACK_GetTotalLatency(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  return JACK_get_total_latency(drv);
}

void JACK_SetInputPassthrough(int deviceID, int enabled)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  if (!drv)
    return;

  const int on = enabled ? TRUE : FALSE;
  atomic_exchange_int(&drv->input_passthrough, on);
}

int JACK_GetInputPassthrough(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  if (!drv)
    return 0;
  return atomic_load_int(&drv->input_passthrough) ? 1 : 0;
}

static long JACK_rescale_client_to_jack_frames_ceil(jack_driver_t *drv,
                                                        long client_frames)
{
  if (!drv || client_frames <= 0)
    return 0;

  const long jack_rate = drv->jack_sample_rate;
  const long client_rate = drv->client_sample_rate;

  if (client_rate <= 0 || jack_rate <= 0)
    return client_frames;

  if (client_rate == jack_rate)
    return client_frames;

  return (long)((((uint64_t)client_frames * (uint64_t)jack_rate) +
                 (uint64_t)client_rate - 1ULL) /
                (uint64_t)client_rate);
}

static long JACK_get_required_free_frames(jack_driver_t *drv, int client_frames)
{
  long ratio_frames;
  long required;

  if (!drv || client_frames <= 0)
    return 0;

  ratio_frames = JACK_rescale_client_to_jack_frames_ceil(drv, client_frames);
  required = ratio_frames;

  required += (drv->client_sample_rate > 0 && drv->jack_sample_rate > 0 &&
               drv->client_sample_rate != drv->jack_sample_rate)
                  ? VJ_JACK_RESAMPLE_SLACK_FRAMES
                  : 0;

  return (required > 0) ? required : client_frames;
}

int JACK_get_ringbuffer_free_frames(jack_driver_t *drv)
{
  int valid = 0;

  if (!drv)
    return 0;

  unsigned long jack_frame_size = drv->bytes_per_jack_output_frame;
  if (jack_frame_size == 0)
    return 0;

  const size_t write_space = JACK_PlayWriteSpace(drv, &valid);
  if (!valid)
    return 0;

  unsigned long jack_frames =
      (unsigned long)(write_space / jack_frame_size);
  unsigned long client_frames =
      JACK_RescaleJackFramesToClientFramesFloor(drv, jack_frames);

  return (client_frames > (unsigned long)INT32_MAX)
             ? INT32_MAX
             : (int)client_frames;
}

long JACK_get_ringbuffer_used(jack_driver_t *drv)
{
  int valid = 0;

  if (!drv)
    return 0;

  unsigned long jack_frame_size = drv->bytes_per_jack_output_frame;

  if (jack_frame_size == 0)
    return 0;

  const size_t read_space = JACK_PlayReadSpace(drv, &valid);
  if (!valid)
    return 0;

  unsigned long jack_frames =
      (unsigned long)(read_space / jack_frame_size);
  unsigned long client_frames =
      JACK_RescaleJackFramesToClientFramesFloor(drv, jack_frames);

  return (client_frames > (unsigned long)INT32_MAX)
             ? INT32_MAX
             : (long)client_frames;
}

int JACK_get_ringbuffer_size(jack_driver_t *drv)
{
  if (!drv || drv->bytes_per_jack_output_frame == 0)
    return 0;

  pthread_mutex_lock(&drv->handle_mutex);
  jack_ringbuffer_t *play = (jack_ringbuffer_t *)drv->pPlayPtr;
  const size_t rb_size = play ? play->size : 0;
  pthread_mutex_unlock(&drv->handle_mutex);

  if (rb_size == 0)
    return 0;

  unsigned long jack_frames =
      (unsigned long)(rb_size / drv->bytes_per_jack_output_frame);
  unsigned long client_frames =
      JACK_RescaleJackFramesToClientFramesFloor(drv, jack_frames);

  return (client_frames > (unsigned long)INT32_MAX)
             ? INT32_MAX
             : (int)client_frames;
}

int JACK_get_client_to_jack_frames(jack_driver_t *drv, int client_frames)
{
  long frames;

  if (!drv)
    return 0;

  frames = JACK_rescale_client_to_jack_frames_ceil(drv, client_frames);
  if (frames <= 0)
    return client_frames;

  return (int)frames;
}

int JACK_BufferIsStarving(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  int return_val;

  return_val = JACK_isStarving(drv);

  return return_val;
}

unsigned long
JACK_GetBytesPerOutputFrame(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);

  if (!drv)
    return 0;

  unsigned long return_val = (unsigned long)drv->bytes_per_output_frame;

  return return_val;
}

void JACK_ResetBuffer(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);

  if (!drv)
    return;

  if (!JACK_LockIO(drv))
  {
    /* busy with open/close/reconnect: applied by JACK_ServiceLocked */
    atomic_store_int(&drv->play_reset_pending, TRUE);
    return;
  }

  atomic_store_int(&drv->play_reset_pending, FALSE);

  if (drv->allocated)
    JACK_FlushPlaybackLocked(drv);

  pthread_mutex_unlock(&drv->mutex);
}

void JACK_ResetInputBuffer(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);

  if (!drv)
    return;

  if (!JACK_LockIO(drv))
  {
    /* busy with open/close/reconnect: applied by JACK_ServiceLocked */
    atomic_store_int(&drv->rec_reset_pending, TRUE);
    return;
  }

  atomic_store_int(&drv->rec_reset_pending, FALSE);

  if (drv->allocated)
    JACK_FlushCaptureLocked(drv);

  pthread_mutex_unlock(&drv->mutex);
}

long JACK_GetSampleRate(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  if (!drv)
    return 0;

  return drv->client_sample_rate;
}

int JACK_GetRingBufferFreeFrames(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  int return_val;
  return_val = JACK_get_ringbuffer_free_frames(drv);
  return return_val;
}

long JACK_GetSampleRateJack(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  if (!drv)
    return 0;

  return drv->jack_sample_rate;
}

long JACK_GetPeriodSize(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  if (!drv)
    return 0;

  return atomic_load_long(&drv->jack_buffer_size);
}

int JACK_GetClientToJackFrames(int deviceID, int client_frames)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  int return_val;
  return_val = JACK_get_client_to_jack_frames(drv, client_frames);
  return return_val;
}

int JACK_GetRingBufferSize(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  int return_val = 0;
  return_val = JACK_get_ringbuffer_size(drv);
  return return_val;
}

long JACK_GetRequiredFreeFrames(int deviceID, int client_frames)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  long return_val = 0;
  return_val = JACK_get_required_free_frames(drv, client_frames);
  return return_val;
}

long JACK_GetRingBufferUsed(int deviceID)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  long return_val = 0;
  return_val = JACK_get_ringbuffer_used(drv);
  return return_val;
}

/*
 * Release everything the process thread may use. Only called when no JACK
 * client is active for drv (after jack_client_close or before the first
 * open), with drv->mutex held or during JACK_Init.
 * jackd_died is left alone: the reconnect logic depends on it.
 */
static void JACK_CleanupDriver(jack_driver_t *drv)
{
  if (!drv)
    return;

  atomic_exchange_int(&drv->state, CLOSED);
  atomic_exchange_int(&drv->in_use, FALSE);
  atomic_exchange_int(&drv->cb_active, FALSE);
  atomic_exchange_int(&drv->input_passthrough, FALSE);
  atomic_store_int(&drv->rt_enabled, FALSE);

  /* detach the client and rings from observers before freeing them */
  pthread_mutex_lock(&drv->handle_mutex);

  drv->client = NULL;

  jack_ringbuffer_t *old_play_ptr =
      (jack_ringbuffer_t *)atomic_exchange_ptr((uintptr_t *)&drv->pPlayPtr, (uintptr_t)NULL);
  drv->pPlayPtr_size = 0;

  jack_ringbuffer_t *old_rec_ptr =
      (jack_ringbuffer_t *)atomic_exchange_ptr((uintptr_t *)&drv->pRecPtr, (uintptr_t)NULL);
  drv->pRecPtr_size = 0;

  pthread_mutex_unlock(&drv->handle_mutex);

  if (old_play_ptr)
    jack_ringbuffer_free(old_play_ptr);

  if (old_rec_ptr)
    jack_ringbuffer_free(old_rec_ptr);

  JACK_ReclaimRetiredRingbuffers(drv, 1);
  drv->retired_full_warned = FALSE;

  atomic_store_int(&drv->resize_pending, FALSE);
  atomic_store_int(&drv->srate_pending, FALSE);
  atomic_store_uint(&drv->play_flush_req, 0);
  atomic_store_uint(&drv->play_flush_ack, 0);

  if (drv->swr_ctx)
  {
    swr_free(&drv->swr_ctx);
    drv->swr_ctx = NULL;
  }

  if (drv->swr_in_ctx)
  {
    swr_free(&drv->swr_in_ctx);
    drv->swr_in_ctx = NULL;
  }

  if (drv->resample_buf)
  {
    free(drv->resample_buf);
    drv->resample_buf = NULL;
  }
  drv->resample_buf_frames = 0;

  if (drv->input_resample_buf)
  {
    free(drv->input_resample_buf);
    drv->input_resample_buf = NULL;
  }
  drv->input_resample_buf_frames = 0;

  drv->jack_sample_rate = 0;
  atomic_store_long(&drv->jack_buffer_size, 0);

  drv->output_sample_rate_ratio = 1.0;
  drv->input_sample_rate_ratio = 1.0;

  atomic_exchange_long(&drv->input_overrun_count, 0);
  atomic_exchange_ulong(&drv->captured_client_bytes, 0);
  atomic_exchange_ulong(&drv->played_client_bytes, 0);
  atomic_exchange_uint(&drv->last_callback_frame, 0);

  for (int i = 0; i < MAX_OUTPUT_PORTS; i++)
    drv->output_port[i] = NULL;

  for (int i = 0; i < MAX_INPUT_PORTS; i++)
    drv->input_port[i] = NULL;

  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  drv->previousTime = now;
  drv->last_reconnect_attempt = now;
}

void JACK_Init(void)
{
  jack_driver_t *drv;
  int x, y;

  if (init_done)
  {
    return;
  }
  init_done = 1;

  for (x = 0; x < MAX_OUTDEVICES; x++)
  {
    drv = &outDev[x];
    veejay_memset(drv, 0, sizeof(jack_driver_t));
    if (pthread_mutex_init(&drv->mutex, NULL) != 0)
    {
      ERR("Failed to initialize device mutex for device %d", x);
    }
    if (pthread_mutex_init(&drv->handle_mutex, NULL) != 0)
    {
      ERR("Failed to initialize device handle mutex for device %d", x);
    }

    drv->deviceID = x;
    drv->volumeEffectType = LINEAR;

    for (y = 0; y < MAX_OUTPUT_PORTS; y++)
    {
      drv->volume[y] = DEFAULT_VOLUME;
    }

    JACK_CleanupDriver(drv);
    JACK_ResetReconnectPolicy(drv);

    JACK_ResetFromDriver(drv);
  }

  pthread_mutex_lock(&client_name_mutex);
  client_name = NULL;
  pthread_mutex_unlock(&client_name_mutex);
  JACK_SetClientName((char*)"bio2jack");

}

void JACK_SetClientName(char *name)
{
  char *new_name = NULL;
  char *old_name;

  if (name && strlen(name) > 0)
  {
    int max_jack_size = jack_client_name_size();
    int name_len = strlen(name);

    int alloc_size = (name_len >= max_jack_size) ? max_jack_size : (name_len + 1);

    new_name = (char *)vj_calloc(alloc_size * sizeof(char));

    if (new_name)
    {
      snprintf(new_name, alloc_size, "%s", name);
    }
    else
    {
      veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO] Unable to allocate %d bytes for JACK client_name", alloc_size);
    }
  }

  pthread_mutex_lock(&client_name_mutex);
  old_name = client_name;
  client_name = new_name;
  pthread_mutex_unlock(&client_name_mutex);

  if (old_name)
    free(old_name);
}

void JACK_FreeClientName(void)
{
  char *old_name;

  pthread_mutex_lock(&client_name_mutex);
  old_name = client_name;
  client_name = NULL;
  pthread_mutex_unlock(&client_name_mutex);

  if (old_name)
    free(old_name);
}

long JACK_OutputStatus(int deviceID, long *sec, long *nsec)
{
  jack_driver_t *drv = JACK_GetDriverRaw(deviceID);
  if (!drv)
    return 0;

  atomic_synchronize();
  *sec = drv->previousTime.tv_sec;
  *nsec = drv->previousTime.tv_nsec;

  unsigned long current_bytes = atomic_load_ulong(&drv->written_client_bytes);
  unsigned long client_frame_size = drv->bytes_per_output_frame;

  if (client_frame_size != 0)
  {
    return (long)(current_bytes / client_frame_size);
  }

  return 0;
}

void JACK_SetPortConnectionMode(enum JACK_PORT_CONNECTION_MODE mode)
{
  port_connection_mode = mode;
}
#endif
