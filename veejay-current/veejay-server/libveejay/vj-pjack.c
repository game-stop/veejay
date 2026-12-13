/* veejay - Linux VeeJay
 *           (C) 2002-2004 Niels Elburg <nwelburg@gmail.com> 
 *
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
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */
#include <config.h>
#ifdef HAVE_JACK
#include <stdint.h>
#include <sys/time.h>
#include <jack/jack.h>
#include <veejaycore/defs.h>
#include <bio2jack/bio2jack.h>
#include <libel/vj-el.h>
#include <veejaycore/vj-msg.h>
#include <veejaycore/atomic.h>
#include "vj-jack.h"
#include <libveejay/vj-audio-dynamics.h>

#include <time.h>
#include <pthread.h>

#define VJ_JACK_CAPTURE_OPEN_MAX_ATTEMPTS   6
#define VJ_JACK_CAPTURE_OPEN_INITIAL_MS     250L
#define VJ_JACK_CAPTURE_OPEN_MAX_MS         8000L

static pthread_mutex_t capture_open_mutex = PTHREAD_MUTEX_INITIALIZER;
static int capture_open_attempts = 0;
static long capture_open_next_retry_ms = 0;
static int capture_open_failed = 0;

static int capture_open_quiet = 0;

static long vj_jack_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ((long)ts.tv_sec * 1000L) + ((long)ts.tv_nsec / 1000000L);
}

static void vj_jack_capture_open_reset_locked(void)
{
    capture_open_attempts = 0;
    capture_open_next_retry_ms = 0;
    capture_open_failed = 0;
}

static int vj_jack_capture_open_allowed_locked(long now_ms)
{
    if (capture_open_failed)
        return 0;

    if (capture_open_attempts > 0 && now_ms < capture_open_next_retry_ms)
        return 0;

    return 1;
}

static void vj_jack_capture_open_record_failure_locked(long now_ms)
{
    long delay_ms;

    capture_open_attempts++;

    if (capture_open_attempts >= VJ_JACK_CAPTURE_OPEN_MAX_ATTEMPTS)
    {
        capture_open_failed = 1;
        capture_open_next_retry_ms = 0;

        veejay_msg(1,
                   "[AUDIO] Giving up on JACK capture after %d failed attempts",
                   capture_open_attempts);
        return;
    }

    delay_ms = VJ_JACK_CAPTURE_OPEN_INITIAL_MS << (capture_open_attempts - 1);
    if (delay_ms > VJ_JACK_CAPTURE_OPEN_MAX_MS)
        delay_ms = VJ_JACK_CAPTURE_OPEN_MAX_MS;

    capture_open_next_retry_ms = now_ms + delay_ms;

    veejay_msg(2,
               "[AUDIO] JACK capture open failed, attempt %d/%d, retrying in %ld ms",
               capture_open_attempts,
               VJ_JACK_CAPTURE_OPEN_MAX_ATTEMPTS,
               delay_ms);
}

/*
 * The device is opened / closed by the playback setup and by the audio-sync
 * and beat threads, while the producer and readers use it concurrently.
 * Open/close/initialize are serialised on vj_jack_lifecycle_mutex. The play,
 * read and query paths never take it: they read the state below atomically
 * and bio2jack itself rejects calls on a device that was closed meanwhile.
 * driver_open is published last on open and cleared first on close.
 */
static pthread_mutex_t vj_jack_lifecycle_mutex = PTHREAD_MUTEX_INITIALIZER;

static volatile int driver = -1;
static volatile int driver_open = 0;
static volatile int driver_input_channels = 0;
static volatile int driver_output_channels = 0;

/* master output gain 0..100 (VIMS_SET_VOLUME); kept here so that it
   survives a reopen of the JACK output and can be reported in status */
static volatile int master_volume = 100;

/* The engine applies the master volume to the blocks it writes, ahead of
   the master dynamics (vj_jack_engine_volume). bio2jack applies the gain
   set on the device in its process callback; that stays at 100 except
   while input passthrough replaces the engine's blocks, or the engine
   cannot process the output format: then the device applies the master
   volume. -1: not set since the device opened. */
static volatile int device_volume = -1;
/* the check, set and store of the device gain: the VIMS thread
   (vj_jack_set_volume) and the audio producer (vj_jack_engine_volume,
   which only tries it and catches up the next block) */
static pthread_mutex_t device_volume_lock = PTHREAD_MUTEX_INITIALIZER;

/* device id when open, -1 otherwise */
static inline int _vj_jack_dev(void)
{
    if(!atomic_load_int(&driver_open))
        return -1;
    return atomic_load_int(&driver);
}

/* device id when open with input ports, -1 otherwise */
static inline int _vj_jack_in_dev(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0 || atomic_load_int(&driver_input_channels) <= 0)
        return -1;
    return dev;
}

/* device id when open with output ports, -1 otherwise */
static inline int _vj_jack_out_dev(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0 || atomic_load_int(&driver_output_channels) <= 0)
        return -1;
    return dev;
}

extern void veejay_msg(int type, const char format[], ...);

static int _vj_jack_bits_per_channel(int bytes_per_frame, int audio_channels)
{
    if(bytes_per_frame <= 0 || audio_channels <= 0)
        return 0;
    return (bytes_per_frame * 8) / audio_channels;
}

static void _vj_jack_clear_open_state(void)
{
    atomic_store_int(&driver_open, 0);
    atomic_store_int(&driver, -1);
    atomic_store_int(&driver_input_channels, 0);
    atomic_store_int(&driver_output_channels, 0);
    pthread_mutex_lock(&device_volume_lock);
    atomic_store_int(&device_volume, -1);
    pthread_mutex_unlock(&device_volume_lock);
}

static void _vj_jack_set_open_state(int dev, int input_channels, int output_channels)
{
    atomic_store_int(&driver, dev);
    atomic_store_int(&driver_input_channels, input_channels);
    atomic_store_int(&driver_output_channels, output_channels);
    atomic_store_int(&driver_open, 1);
}

static void _vj_jack_report_open_error(int err,
                                       long audio_rate,
                                       int input_channels,
                                       int output_channels)
{
    if (capture_open_quiet && err == ERR_OPENING_JACK)
        return;

    switch (err)
    {
        case ERR_OPENING_JACK:
            veejay_msg(0, "[AUDIO] Unable to connect with jack");
            break;

        case ERR_RATE_MISMATCH:
            veejay_msg(0, "[AUDIO] Samplerate mismatch %ld Hz", audio_rate);
            break;

        case ERR_TOO_MANY_OUTPUT_CHANNELS:
            veejay_msg(0, "[AUDIO] Too many output channels: %d", output_channels);
            break;

        case ERR_TOO_MANY_INPUT_CHANNELS:
            veejay_msg(0, "[AUDIO] Too many input channels: %d", input_channels);
            break;

        case ERR_TOO_MANY_CHANNELS:
            veejay_msg(0,
                       "[AUDIO] Too many channels: input=%d output=%d",
                       input_channels,
                       output_channels);
            break;

        case ERR_PORT_NOT_FOUND:
            veejay_msg(0, "[AUDIO] Unable to find jack port");
            break;

        default:
            veejay_msg(0, "[AUDIO] Jack error %d", err);
            break;
    }
}

int vj_jack_capture_open_failed(void)
{
    int failed;

    pthread_mutex_lock(&capture_open_mutex);
    failed = capture_open_failed;
    pthread_mutex_unlock(&capture_open_mutex);

    return failed;
}

void vj_jack_capture_open_reset(void)
{
    pthread_mutex_lock(&capture_open_mutex);
    vj_jack_capture_open_reset_locked();
    pthread_mutex_unlock(&capture_open_mutex);
}

int vj_jack_initialize(void)
{
    pthread_mutex_lock(&vj_jack_lifecycle_mutex);
    JACK_Init();
    /* never forget (and leak) a device another thread has open */
    if(!atomic_load_int(&driver_open))
    {
        JACK_SetClientName("veejay");
        _vj_jack_clear_open_state();
    }
    pthread_mutex_unlock(&vj_jack_lifecycle_mutex);
    return 0;
}

/* called with vj_jack_lifecycle_mutex held */
static int _vj_jack_start_ex(int bytes_per_frame,
                             long audio_rate,
                             int audio_channels,
                             int input_channels,
                             int output_channels,
                             unsigned long jack_port_flags,
                             double SPVF,
                             enum JACK_PORT_CONNECTION_MODE connect_mode)
{
    int bpc = _vj_jack_bits_per_channel(bytes_per_frame, audio_channels);
    unsigned long rate = (unsigned long)audio_rate;
    int dev = -1;
    int err;

    if(bpc <= 0)
        return 0;

    JACK_SetPortConnectionMode(connect_mode);

    err = JACK_OpenEx(&dev, bpc, &rate,
                      (unsigned int)input_channels,
                      (unsigned int)output_channels,
                      NULL,
                      0,
                      jack_port_flags,
                      SPVF);

    if(err != ERR_SUCCESS)
    {
        /* JACK_OpenEx releases everything it allocated on failure */
        _vj_jack_report_open_error(err, audio_rate, input_channels, output_channels);
        _vj_jack_clear_open_state();
        return 0;
    }

    if(output_channels > 0) {
        pthread_mutex_lock(&device_volume_lock);
        JACK_SetAllVolume(dev, 100);
        atomic_store_int(&device_volume, 100);
        pthread_mutex_unlock(&device_volume_lock);
    }

    _vj_jack_set_open_state(dev, input_channels, output_channels);
    return 1;
}

/* called with vj_jack_lifecycle_mutex held */
static int _vj_jack_stop_locked(void)
{
    int dev = atomic_load_int(&driver);

    if(!atomic_load_int(&driver_open) || dev < 0)
    {
        _vj_jack_clear_open_state();
        return 1;
    }

    /* unpublish first; JACK_Close waits for a JACK_Write / JACK_Read in flight */
    _vj_jack_clear_open_state();

    JACK_SetInputPassthrough(dev, 0);

    if(JACK_GetState(dev) == PLAYING)
        JACK_SetState(dev, STOPPED);

    JACK_Reset(dev);

    if(JACK_Close(dev))
        veejay_msg(2, "[AUDIO] Error closing jack device");

    return 1;
}

int vj_jack_stop(void)
{
    int ret;

    pthread_mutex_lock(&vj_jack_lifecycle_mutex);
    ret = _vj_jack_stop_locked();
    pthread_mutex_unlock(&vj_jack_lifecycle_mutex);

    return ret;
}

/* called with vj_jack_lifecycle_mutex held */
static int _vj_jack_start(int bytes_per_frame, long audio_rate, int audio_channels, double SPVF)
{
    int input_channels = 2;

    if(audio_channels < 1)
        return 0;

    return _vj_jack_start_ex(
        bytes_per_frame,
        audio_rate,
        audio_channels,
        input_channels,
        audio_channels,
        0,
        SPVF,
        CONNECT_OUTPUT
    );
}

int vj_jack_init(editlist *el)
{
    int ok;

    if (!el)
        return 0;

    pthread_mutex_lock(&vj_jack_lifecycle_mutex);

    if (atomic_load_int(&driver_open))
        _vj_jack_stop_locked();

    ok = _vj_jack_start(
        el->audio_bps,
        el->audio_rate,
        el->audio_chans,
        1.0 / (double)el->video_fps
    );

    pthread_mutex_unlock(&vj_jack_lifecycle_mutex);

    if (ok)
        vj_jack_capture_open_reset();

    return ok;
}

int vj_jack_init_input(editlist *el)
{
    int ok;

    if (!el)
        return 0;

    pthread_mutex_lock(&vj_jack_lifecycle_mutex);

    if (atomic_load_int(&driver_open))
        _vj_jack_stop_locked();

    ok = _vj_jack_start_ex(
        el->audio_bps,
        el->audio_rate,
        el->audio_chans,
        2,
        0,
        0,
        1.0 / (double)el->video_fps,
        CONNECT_NONE
    );

    pthread_mutex_unlock(&vj_jack_lifecycle_mutex);

    if (ok)
        vj_jack_capture_open_reset();

    return ok;
}

int vj_jack_init_duplex(editlist *el)
{
    int ok;

    if (!el)
        return 0;

    pthread_mutex_lock(&vj_jack_lifecycle_mutex);

    if (atomic_load_int(&driver_open))
        _vj_jack_stop_locked();

    ok = _vj_jack_start_ex(
        el->audio_bps,
        el->audio_rate,
        el->audio_chans,
        2,
        el->audio_chans,
        0,
        1.0 / (double)el->video_fps,
        CONNECT_OUTPUT
    );

    pthread_mutex_unlock(&vj_jack_lifecycle_mutex);

    if (ok)
        vj_jack_capture_open_reset();

    return ok;
}

int vj_jack_init_capture(int input_channels,
                         unsigned int bits_per_channel,
                         unsigned long jack_port_flags)
{
    int bytes_per_frame;
    int ok;
    long now_ms;

    if (input_channels < 1)
        input_channels = 2;

    if (bits_per_channel != 8 && bits_per_channel != 16)
        bits_per_channel = 16;

    /* lock order: vj_jack_lifecycle_mutex, then capture_open_mutex */
    pthread_mutex_lock(&vj_jack_lifecycle_mutex);

    if (atomic_load_int(&driver_open))
    {
        ok = atomic_load_int(&driver_input_channels) > 0;
        pthread_mutex_unlock(&vj_jack_lifecycle_mutex);
        return ok;
    }

    pthread_mutex_lock(&capture_open_mutex);

    now_ms = vj_jack_now_ms();

    if (!vj_jack_capture_open_allowed_locked(now_ms))
    {
        pthread_mutex_unlock(&capture_open_mutex);
        pthread_mutex_unlock(&vj_jack_lifecycle_mutex);
        return 0;
    }

    capture_open_quiet = 1;

    bytes_per_frame = input_channels * ((int)bits_per_channel / 8);

    ok = _vj_jack_start_ex(
        bytes_per_frame,
        0,
        input_channels,
        input_channels,
        0,
        jack_port_flags,
        1.0 / 25.0,
        CONNECT_NONE
    );

    now_ms = vj_jack_now_ms();

    if (ok)
        vj_jack_capture_open_reset_locked();
    else
        vj_jack_capture_open_record_failure_locked(now_ms);

    capture_open_quiet = 0;

    pthread_mutex_unlock(&capture_open_mutex);
    pthread_mutex_unlock(&vj_jack_lifecycle_mutex);

    return ok;
}

int vj_jack_update_buffer(uint8_t *buff, int bps, int num_channels, int buf_len)
{
    (void)bps;
    (void)num_channels;
    return vj_jack_play(buff, buf_len);
}

int vj_jack_get_client_samplerate(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return 0;
    return JACK_GetSampleRate(dev);
}

int vj_jack_start(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return 0;
    JACK_SetState(dev, PLAYING);
    return 1;
}

long vj_jack_underruns(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return 0;
    return JACK_GetUnderruns(dev);
}

long vj_jack_input_overruns(void)
{
    int dev = _vj_jack_in_dev();
    if(dev < 0)
        return 0;
    return JACK_GetInputOverruns(dev);
}

int vj_jack_xrun_flag(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return 0;
    return JACK_XRUNHandled(dev);
}

void vj_jack_enable(void)
{
    int dev = _vj_jack_dev();
    if(dev >= 0)
        JACK_SetState(dev, PLAYING);
}

void vj_jack_disable(void)
{
    int dev = _vj_jack_dev();
    if(dev >= 0)
        JACK_SetState(dev, STOPPED);
}

int vj_jack_c_play(void *data, int len, int entry)
{
    (void)data;
    (void)len;
    (void)entry;
    return 0;
}

/*
 * Returns the number of client frames accepted. 0 is back-pressure (ring
 * full, block too large, device busy reconnecting): the caller retries
 * later, so it is neither logged nor treated as a failure.
 */
int vj_jack_play(void *data, int len)
{
    long frames;
    int dev = _vj_jack_out_dev();
    if(dev < 0 || !data || len <= 0)
        return 0;
    frames = JACK_Write(dev, data, (unsigned long)len);
    if(frames < 0)
        veejay_msg(0, "[AUDIO] Error writing to JACK (%ld)", frames);
    return (int)frames;
}

int vj_jack_play2(void *data, int len)
{
    return vj_jack_play(data, len);
}

int vj_jack_read(void *data, int len)
{
    int dev = _vj_jack_in_dev();
    if(dev < 0 || !data || len <= 0)
        return 0;
    return (int)JACK_Read(dev, data, (unsigned long)len);
}

int vj_jack_capture_read(void *data, int len)
{
    return vj_jack_read(data, len);
}

int vj_jack_get_rate(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return 0;
    return JACK_GetSampleRateJack(dev);
}

/*
 * Master output gain. bio2jack applies it in the JACK process callback to
 * every output port, after the engine wrote its final mix, so it covers
 * every audio source. Returns 1 when applied to an open output, 0 when the
 * value is only remembered for the next time the output opens.
 */
int vj_jack_set_volume(int volume)
{
    int dev;

    if(volume < 0)
        volume = 0;
    else if(volume > 100)
        volume = 100;

    atomic_store_int(&master_volume, volume);

    dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0;

    /* the engine picks the new volume up with its next block; the device
       gain follows only while the device applies the master volume */
    {
        int rc = 1;
        pthread_mutex_lock(&device_volume_lock);
        if(atomic_load_int(&device_volume) != 100) {
            if(JACK_SetAllVolume(dev, (unsigned int)volume) == 0)
                atomic_store_int(&device_volume, volume);
            else
                rc = 0;
        }
        pthread_mutex_unlock(&device_volume_lock);
        return rc;
    }
}

int vj_jack_engine_volume(int engine_can_apply)
{
    const int dev = _vj_jack_out_dev();
    const int master = atomic_load_int(&master_volume);
    int engine_applies;
    int want;

    if(dev < 0)
        return master;

    engine_applies = engine_can_apply && !JACK_GetInputPassthrough(dev);
    want = engine_applies ? 100 : master;

    if(atomic_load_int(&device_volume) != want &&
       pthread_mutex_trylock(&device_volume_lock) == 0) {
        if(atomic_load_int(&device_volume) != want &&
           JACK_SetAllVolume(dev, (unsigned int)want) == 0)
            atomic_store_int(&device_volume, want);
        pthread_mutex_unlock(&device_volume_lock);
    }

    return engine_applies ? master : 100;
}

int vj_jack_get_volume(void)
{
    return atomic_load_int(&master_volume);
}

void vj_jack_flush(void)
{
    int dev = _vj_jack_dev();
    if(dev >= 0)
        JACK_Flush(dev);
}

int vj_jack_pause(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return 0;
    JACK_SetState(dev, PAUSED);
    return 1;
}

int vj_jack_resume(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return 0;
    JACK_SetState(dev, PLAYING);
    return 1;
}

int vj_jack_get_space(void)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0;
    return JACK_GetBytesFreeSpace(dev);
}

long vj_jack_get_status(long int *sec, long int *nsec)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
    {
        if(sec)
            *sec = 0;
        if(nsec)
            *nsec = 0;
        return 0;
    }
    return JACK_OutputStatus(dev, sec, nsec);
}

double vj_jack_get_played_position(void)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0.0;
    return (double)JACK_GetPosition(dev, MILLISECONDS, PLAYED) / 1000.0;
}

unsigned long vj_jack_get_played_frames(void)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0;
    return JACK_GetPlayedFramesFromDriver(dev);
}

double vj_jack_get_clock_time(void)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0.0;
    return JACK_GetClockTime(dev);
}

long vj_jack_get_written_frames(void)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0;
    return JACK_GetPosition(dev, BYTES, FRAMES_WRITTEN_TO_JACK);
}

void vj_jack_reset(void)
{
    int dev = _vj_jack_out_dev();
    if(dev >= 0)
        JACK_ResetBuffer(dev);
}

void vj_jack_reset_input(void)
{
    int dev = _vj_jack_in_dev();
    if(dev >= 0)
        JACK_ResetInputBuffer(dev);
}

int vj_jack_is_starving(void)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0;
    return JACK_BufferIsStarving(dev);
}

int vj_jack_get_period_size(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return 0;
    return JACK_GetPeriodSize(dev);
}

int vj_jack_get_ringbuffer_frames_free(void)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0;
    return JACK_GetRingBufferFreeFrames(dev);
}

int vj_jack_get_ringbuffer_size(void)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0;
    return JACK_GetRingBufferSize(dev);
}

long vj_jack_get_ringbuffer_used(void)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0;
    return JACK_GetRingBufferUsed(dev);
}

int vj_jack_client_to_jack_frames(int client_frames)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return client_frames;
    return JACK_GetClientToJackFrames(dev, client_frames);
}

long vj_jack_get_required_free_frames(int client_frames)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0;
    return JACK_GetRequiredFreeFrames(dev, client_frames);
}

unsigned long vj_jack_get_bytes_per_frame(void)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0;
    return JACK_GetBytesPerOutputFrame(dev);
}

unsigned long vj_jack_get_bytes_per_input_frame(void)
{
    int dev = _vj_jack_in_dev();
    if(dev < 0)
        return 0;
    return JACK_GetBytesPerInputFrame(dev);
}

unsigned long vj_jack_get_input_bytes_per_second(void)
{
    int dev = _vj_jack_in_dev();
    if(dev < 0)
        return 0;
    return JACK_GetInputBytesPerSecond(dev);
}

long vj_jack_get_bytes_stored_from_driver(void)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0;
    return JACK_GetBytesStored(dev);
}

long vj_jack_get_input_bytes_stored(void)
{
    int dev = _vj_jack_in_dev();
    if(dev < 0)
        return 0;
    return JACK_GetInputBytesStored(dev);
}

int vj_jack_is_stopped(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return 1;
    return JACK_GetState(dev) == STOPPED;
}

int vj_jack_is_playing(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return 0;
    return JACK_GetState(dev) == PLAYING;
}

int vj_jack_is_callback_active(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return CLOSED;
    return JACK_GetCallbackActive(dev);
}

double vj_jack_get_total_latency(void)
{
    int dev = _vj_jack_out_dev();
    if(dev < 0)
        return 0.0;
    /* plus the master limiter's look-ahead */
    return JACK_GetTotalLatency(dev) + vj_audio_dyn_latency_s();
}

void vj_jack_set_input_passthrough(int enabled)
{
    int dev = _vj_jack_dev();
    if(dev >= 0) {
        int on = enabled ? 1 : 0;
        JACK_SetInputPassthrough(dev, on);
    }
}

int vj_jack_get_input_passthrough(void)
{
    int dev = _vj_jack_dev();
    if(dev < 0)
        return 0;
    return JACK_GetInputPassthrough(dev);
}

int vj_jack_is_running(void)
{
    return atomic_load_int(&driver_open);
}

int vj_jack_has_input(void)
{
    return _vj_jack_in_dev() >= 0;
}

int vj_jack_has_output(void)
{
    return _vj_jack_out_dev() >= 0;
}

int vj_jack_get_input_channels(void)
{
    return atomic_load_int(&driver_input_channels);
}

int vj_jack_get_output_channels(void)
{
    return atomic_load_int(&driver_output_channels);
}

#endif
