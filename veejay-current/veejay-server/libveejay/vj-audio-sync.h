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
#ifndef VJ_AUDIO_SYNC_H
#define VJ_AUDIO_SYNC_H

#include <stdint.h>
#include <limits.h>

#ifndef VJ_AUDIO_SYNC_PATH_MAX
#ifdef PATH_MAX
#define VJ_AUDIO_SYNC_PATH_MAX PATH_MAX
#else
#define VJ_AUDIO_SYNC_PATH_MAX 4096
#endif
#endif

#define VJ_AUDIO_SYNC_ALIGN_FEATURES 4096

/* longest seam crossfade, output frames */
#define VJ_AUDIO_SYNC_SEAM_MAX_FRAMES 512

/* vj_audio_sync_wav_seek flags: the stream was just armed at this position,
   wait for its first data instead of pre-reading a cue */
#define VJ_AUDIO_SYNC_SEEK_FRESH 1

static inline int vj_audio_sync_mode_is_control_only(int mode)
{
    return mode == VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL;
}

static inline int vj_audio_sync_mode_is_tempo_follow(int mode)
{
    return mode == VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW;
}

static inline int vj_audio_sync_mode_is_clean_monitor(int mode)
{
    return mode == VJ_AUDIO_SYNC_MODE_MONITOR;
}

static inline int vj_audio_sync_mode_is_trickplay_monitor(int mode)
{
    return mode == VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY;
}

static inline int vj_audio_sync_mode_uses_external_playback(int mode)
{
    return mode == VJ_AUDIO_SYNC_MODE_MONITOR ||
           mode == VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY ||
           mode == VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE ||
           mode == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN;
}

static inline int vj_audio_sync_mode_uses_transport_driven_playback(int mode)
{
    return mode == VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY ||
           mode == VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE ||
           mode == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN;
}

static inline int vj_audio_sync_mode_is_audio_sync_family(int mode)
{
    return mode == VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL ||
           mode == VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW ||
           vj_audio_sync_mode_uses_external_playback(mode);
}

static inline int vj_audio_sync_source_is_external_provider(int source)
{
    return source == VJ_AUDIO_SYNC_SOURCE_JACK ||
           source == VJ_AUDIO_SYNC_SOURCE_WAV_FILE ||
           source == VJ_AUDIO_SYNC_SOURCE_PUSH;
}

static inline int vj_audio_sync_mode_supports_wav_master(int mode)
{
    return vj_audio_sync_mode_is_audio_sync_family(mode);
}

typedef struct
{
    int enabled;
    int open;
    int running;
    int mode;
    int source;
    int target_mode;

    int channels;
    int bytes_per_frame;
    int bits_per_channel;
    int sample_rate;

    float level;
    float envelope;
    float transient;
    float bpm;
    float beat_phase;
    float confidence;

    float target_bpm;
    float target_phase;
    float target_confidence;

    long hits;
    long last_hit_ms;
    long overruns;
    long underruns;
    long reads;

    long target_queue_overruns;
    long target_queue_reads;
    int  target_queue_pending_ms;
    int  target_queue_retained_ms;
    int  target_queue_ring_ms;

    double bridge_ratio;
    double bridge_correction;
    int max_correction_pct;
    int bridge_state;

    int track_align_locked;
    int track_align_offset_ms;
    int track_align_confidence_pct;
    int track_align_correction_ppm;
    int track_align_state;

    int track_align_snap_pending;
    int track_align_snap_delta_frames;
    int track_align_snap_confidence_pct;
} vj_audio_sync_snapshot_t;


typedef struct vj_audio_sync_shared_t
{
    volatile int initialized;
    volatile int stop_request;
    volatile int running;
    volatile int enabled;
    volatile int open;

    volatile int mode;
    volatile int source;
    volatile int target_mode;
    volatile int input_channels_request;
    volatile int reset_seq;
    volatile int file_generation;

    volatile int channels;
    volatile int bytes_per_frame;
    volatile int bits_per_channel;
    volatile int sample_rate;

    volatile int level_q15;
    volatile int envelope_q15;
    volatile int transient_q15;
    volatile int source_bpm_q8;
    volatile int source_phase_q15;
    volatile int confidence_q15;
    volatile int target_bpm_q8;
    volatile int target_phase_q15;
    volatile int target_confidence_q15;
    volatile int max_correction_pct;

    volatile int track_align_locked;
    volatile int track_align_offset_ms;
    volatile int track_align_confidence_pct;
    volatile int track_align_correction_ppm;
    volatile int track_align_state;

    volatile int track_align_snap_pending;
    volatile int track_align_snap_delta_frames;
    volatile int track_align_snap_confidence_pct;
    volatile int track_align_snap_seq;

    volatile long hits;
    volatile long last_hit_ms;
    volatile long overruns;
    volatile long underruns;
    volatile long reads;

    volatile int ring_lock;
    uint8_t *ring;
    int ring_frames;
    int ring_write_frame;
    long long write_frame_abs;

    long long analysis_read_frame;
    long long beat_read_frame;
    long long record_read_frame;

    double bridge_read_pos;
    int bridge_read_valid;
    double monitor_read_pos;
    int monitor_read_valid;
    int monitor_last_l;
    int monitor_last_r;
    int monitor_last_valid;
    long monitor_resyncs;
    long monitor_last_debug_ms;

    double bridge_ratio_smooth;
    double bridge_last_correction;
    long bridge_latch_updated_ms;
    volatile int bridge_state;

    double bridge_source_bpm_latched;
    double bridge_target_bpm_latched;
    int    bridge_bpm_latch_valid;


    float align_source_feat[VJ_AUDIO_SYNC_ALIGN_FEATURES];
    float align_target_feat[VJ_AUDIO_SYNC_ALIGN_FEATURES];
    int   align_source_pos;
    int   align_target_pos;
    int   align_source_count;
    int   align_target_count;
    double align_source_accum;
    double align_target_accum;
    int   align_source_accum_frames;
    int   align_target_accum_frames;
    double align_source_prev_level;
    double align_target_prev_level;
    double align_offset_smooth_ms;
    double align_conf_smooth;
    int   align_hold_blocks;
    long  align_last_snap_ms;
    int   align_snap_cooldown_ms;
    volatile int align_video_fps_x1000;

    int  align_live_candidate_delta;
    int  align_live_candidate_conf_min;
    int  align_live_candidate_conf_sum;
    int  align_live_candidate_count;
    long align_live_candidate_ms;
    long align_live_last_snap_ms;
    int  align_live_last_snap_delta;

    int  align_rough_hint_offset_ms;
    int  align_rough_hint_conf;
    int  align_rough_hint_count;
    long align_rough_hint_ms;


    uint8_t *target_ring;
    int target_ring_frames;
    int target_ring_write_frame;
    long long target_write_frame_abs;


    long long target_read_frame_abs;

    long long target_process_frame_abs;

    int target_channels;
    int target_bytes_per_frame;
    int target_bits_per_channel;
    int target_sample_rate;
    volatile long target_queue_overruns;
    volatile long target_queue_reads;


    char wav_path[VJ_AUDIO_SYNC_PATH_MAX];
    volatile int wav_loop;
    volatile int wav_limit_ms;
    volatile int wav_start_ms;

    volatile int wav_plain_lock_valid;
    volatile int wav_plain_lock_delta_frames;
    volatile int wav_plain_lock_confidence_pct;

    /* WAV position map, under ring_lock: ring frame wav_map_abs holds the
       unwrapped WAV frame wav_map_file_frame, the count of frames from the
       start of the file that keeps running when a looping WAV wraps (the
       file frame is that modulo wav_map_total_frames) */
    int wav_map_valid;
    int wav_map_loop;
    long long wav_map_abs;
    long long wav_map_file_frame;
    long long wav_map_total_frames;
    /* WAV position of the first frame of the last rendered output block */
    volatile int wav_audible_ms;
    volatile long wav_audible_stamp_ms;
    /* the same in WAV frames with the resampler's fraction, for the thread
       that rendered the block (vj_audio_sync_wav_block_pos) */
    double wav_block_pos;
    int wav_block_pos_valid;

    /* WAV stream in the ring, under ring_lock: blocks the sync thread read
       from a reader of another generation are dropped when published, and
       ring frames before stream_start_abs belong to an earlier stream */
    int stream_gen;
    long long stream_start_abs;

    /* seek requests, lock free: the next output block the monitor or bridge
       renderer produces starts at WAV position seek_req_ms
       (vj_audio_sync_wav_seek) */
    volatile int seek_req_seq;
    volatile int seek_req_ms;
    volatile int seek_req_flags;
    /* the request the renderers work on, under ring_lock */
    int seek_done_seq;
    int seek_pending;
    int seek_ms;
    int seek_flags;
    int seek_faded;
    long long seek_elapsed_dst;
    int seek_dst_rate;

    /* cue: a second reader of the same file, opened and pre-read by the sync
       thread at a position a later seek is expected to ask for, so the seek
       is served without waiting for the disk. cue_hint_ms comes from the
       caller (vj_audio_sync_wav_cue), cue_urgent_ms from a seek that found
       neither the ring nor the cue at its position; -1 = none. */
    volatile int cue_hint_ms;
    volatile int cue_urgent_ms;
    /* the pre-read cue, under ring_lock */
    int cue_ready;
    int cue_gen;
    int cue_file_generation;
    int cue_ms;
    int cue_channels;
    int cue_rate;
    int cue_loop;
    int cue_frames;
    long long cue_first;
    long long cue_total_frames;
    uint8_t *cue_buf;
    int cue_buf_frames;

    /* seam: the old stream rendered past a seek point, faded out while the
       new position fades in, under ring_lock */
    int16_t seam_buf[VJ_AUDIO_SYNC_SEAM_MAX_FRAMES * 2];
    int seam_len;
    int seam_pos;

    /* the monitor renderer's last call and the ring lead it wants ahead of
       its read position; the sync thread reads a WAV ahead of the renderer
       by that much instead of pacing itself by the wall clock */
    volatile long monitor_stamp_ms;
    volatile int monitor_want_lead;
    /* seeks served from the ring or the cue / seeks that waited */
    volatile long seeks_served;
    volatile long seeks_cold;



    double fast_energy;
    double slow_energy;
    double envelope;
    double last_level;
    double beat_period_ms;
    long last_analysis_ms;

    double target_fast_energy;
    double target_slow_energy;
    double target_envelope;
    double target_last_level;
    double target_beat_period_ms;
    long target_last_analysis_ms;
    long target_last_hit_ms;
} vj_audio_sync_shared_t;

void vj_audio_sync_init(vj_audio_sync_shared_t *s, int input_channels);
void vj_audio_sync_request_stop(vj_audio_sync_shared_t *s);
void vj_audio_sync_free(vj_audio_sync_shared_t *s);
void *vj_audio_sync_thread(void *arg);

int  vj_audio_sync_enable(vj_audio_sync_shared_t *s);
int  vj_audio_sync_disable(vj_audio_sync_shared_t *s);
int  vj_audio_sync_is_enabled(vj_audio_sync_shared_t *s);
int  vj_audio_sync_is_running(vj_audio_sync_shared_t *s);
int  vj_audio_sync_is_open(vj_audio_sync_shared_t *s);
int  vj_audio_sync_get_mode(vj_audio_sync_shared_t *s);

void vj_audio_sync_set_mode(vj_audio_sync_shared_t *s, int mode);
void vj_audio_sync_set_input_channels(vj_audio_sync_shared_t *s, int channels);
void vj_audio_sync_set_source_jack(vj_audio_sync_shared_t *s, int channels);

void vj_audio_sync_set_source_push(vj_audio_sync_shared_t *s,
                                   int channels,
                                   int bits_per_channel,
                                   int sample_rate);
int  vj_audio_sync_push_audio(vj_audio_sync_shared_t *s,
                              const uint8_t *src,
                              int frames,
                              int frame_bytes,
                              int channels,
                              int sample_rate);
int  vj_audio_sync_set_source_wav(vj_audio_sync_shared_t *s, const char *path, int loop);
int  vj_audio_sync_set_source_wav_limited(vj_audio_sync_shared_t *s,
                                          const char *path,
                                          int loop,
                                          int limit_ms);
int  vj_audio_sync_set_source_wav_limited_at(vj_audio_sync_shared_t *s,
                                             const char *path,
                                             int loop,
                                             int limit_ms,
                                             long start_ms);
void vj_audio_sync_wav_restart(vj_audio_sync_shared_t *s);
int  vj_audio_sync_wav_plain_lock_valid(vj_audio_sync_shared_t *s);
int  vj_audio_sync_wav_plain_lock_get(vj_audio_sync_shared_t *s,
                                      int *delta_frames,
                                      int *confidence_pct);
void vj_audio_sync_wav_plain_lock_store(vj_audio_sync_shared_t *s,
                                        int delta_frames,
                                        int confidence_pct);
void vj_audio_sync_set_target_clock(vj_audio_sync_shared_t *s,
                                    float bpm,
                                    float phase,
                                    float confidence);
void vj_audio_sync_set_target_mode(vj_audio_sync_shared_t *s, int mode);
int  vj_audio_sync_get_target_mode(vj_audio_sync_shared_t *s);
void vj_audio_sync_set_track_align_video_fps(vj_audio_sync_shared_t *s, double fps);
void vj_audio_sync_reset_target_clock(vj_audio_sync_shared_t *s);
int  vj_audio_sync_push_target_audio(vj_audio_sync_shared_t *s,
                                     const uint8_t *src,
                                     int frames,
                                     int frame_bytes,
                                     int channels,
                                     int sample_rate);
void vj_audio_sync_set_bridge_correction(vj_audio_sync_shared_t *s, int max_pct);
int  vj_audio_sync_track_align_frame_action(vj_audio_sync_shared_t *s,
                                            double video_fps,
                                            int current_speed);
void vj_audio_sync_track_align_reset(vj_audio_sync_shared_t *s);
void vj_audio_sync_track_align_reset_target(vj_audio_sync_shared_t *s);
void vj_audio_sync_track_align_reset_acquisition(vj_audio_sync_shared_t *s);
int vj_audio_sync_track_align_source_ready(vj_audio_sync_shared_t *s, int min_source_features);
int vj_audio_sync_track_align_last_snap(vj_audio_sync_shared_t *s, long *snap_ms, int *delta_frames);


int  vj_audio_sync_track_align_probe_target_audio(vj_audio_sync_shared_t *s,
                                                  const uint8_t *src,
                                                  int frames,
                                                  int frame_bytes,
                                                  int channels,
                                                  int bits_per_channel,
                                                  int sample_rate,
                                                  int *confidence_pct);
void vj_audio_sync_track_align_offer_snap(vj_audio_sync_shared_t *s,
                                          int delta_frames,
                                          int confidence_pct);
int  vj_audio_sync_track_align_offer_servo_nudge(vj_audio_sync_shared_t *s,
                                                  int delta_frames,
                                                  int confidence_pct);
int  vj_audio_sync_track_align_consume_snap(vj_audio_sync_shared_t *s,
                                            int *delta_frames,
                                            int *confidence_pct);

int  vj_audio_sync_get_format(vj_audio_sync_shared_t *s,
                              int *channels,
                              int *bytes_per_frame,
                              int *bits_per_channel,
                              int *sample_rate);

int  vj_audio_sync_read_analysis_audio(vj_audio_sync_shared_t *s,
                                       uint8_t *dst,
                                       int max_bytes);

int  vj_audio_sync_read_beat_audio(vj_audio_sync_shared_t *s,
                                   uint8_t *dst,
                                   int max_bytes);

void vj_audio_sync_reset_beat_reader(vj_audio_sync_shared_t *s);
void vj_audio_sync_reset_record_reader(vj_audio_sync_shared_t *s);

int  vj_audio_sync_copy_record_audio(vj_audio_sync_shared_t *s,
                                     uint8_t *dst,
                                     int dst_frames,
                                     int dst_frame_bytes,
                                     int dst_channels,
                                     int dst_sample_rate);

int  vj_audio_sync_render_bridge_s16(vj_audio_sync_shared_t *s,
                                     uint8_t *dst,
                                     int dst_frames,
                                     int dst_frame_bytes,
                                     int dst_channels,
                                     int dst_sample_rate);

int  vj_audio_sync_render_monitor_s16(vj_audio_sync_shared_t *s,
                                      uint8_t *dst,
                                      int dst_frames,
                                      int dst_frame_bytes,
                                      int dst_channels,
                                      int dst_sample_rate);

int  vj_audio_sync_render_monitor_s16_latency(vj_audio_sync_shared_t *s,
                                              uint8_t *dst,
                                              int dst_frames,
                                              int dst_frame_bytes,
                                              int dst_channels,
                                              int dst_sample_rate,
                                              int latency_ms,
                                              int force_retarget);

void vj_audio_sync_reset_monitor_transport(vj_audio_sync_shared_t *s);

/* Position in ms of the WAV frame the monitor/bridge renderer put into the
 * last output block, or -1 when the source is not a WAV file, sync is
 * disabled or nothing was rendered within max_age_ms. Lock free. */
int  vj_audio_sync_wav_audible_ms(vj_audio_sync_shared_t *s, int max_age_ms);

/* WAV frame, with its fraction, of the first frame the monitor renderer put
 * into the last output block, or -1 when unknown (no WAV, waiting for a
 * seek). For the thread that rendered the block. */
double vj_audio_sync_wav_block_pos(vj_audio_sync_shared_t *s);

/* The monitor renderer's interpolation between two 16-bit samples a and b
 * at frac (0..1) past a, clipped. */
int vj_audio_sync_lerp_s16(int a, int b, double frac);

/* WAV seeks without reopening the stream. Lock free, any thread.
 *
 * vj_audio_sync_wav_seek: the next block the monitor or bridge renderer
 * produces starts at WAV position ms. The renderer serves it, in order of
 * preference, from audio already in the ring, from the cue, or by asking
 * the sync thread for a cue at that position and staying silent until it
 * is there; it then skips the time that passed, so the WAV lands where it
 * would have been. The old position fades out while the new one fades in
 * (8 ms).
 *
 * vj_audio_sync_wav_cue: position a coming seek will most likely ask for,
 * -1 for none. The sync thread opens a second reader there and pre-reads
 * it, so that seek is served on the sample. */
void vj_audio_sync_wav_seek(vj_audio_sync_shared_t *s, long ms, int flags);
void vj_audio_sync_wav_cue(vj_audio_sync_shared_t *s, long ms);

int  vj_audio_sync_get_snapshot(vj_audio_sync_shared_t *s,
                                vj_audio_sync_snapshot_t *dst);

#endif /* VJ_AUDIO_SYNC_H */
