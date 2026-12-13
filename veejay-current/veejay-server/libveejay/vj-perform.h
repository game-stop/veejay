#ifndef VJ_PERFORM_H
#define VJ_PERFORM_H

#include "vj-lib.h"

/* multithreaded code, what starts in queue belongs to playback_thread */
uint8_t *vj_perform_get_preview_buffer(veejay_t *info);
void vj_perform_request_pre_projection_preview(veejay_t *info);
int vj_perform_lock_pre_projection_preview_frame(veejay_t *info, VJFrame *frame);
void vj_perform_unlock_pre_projection_preview_frame(veejay_t *info);
int vj_perform_preview_max_width(veejay_t *info);
int vj_perform_preview_max_height(veejay_t *info);

void	vj_perform_update_plugin_frame(VJFrame *frame);         

VJFrame	*vj_perform_init_plugin_frame(veejay_t *info);
VJFrameInfo *vj_perform_init_plugin_frame_info(veejay_t *info);

int vj_perform_init(veejay_t * info);

int vj_perform_init_audio(veejay_t * info, int aorb);

void vj_perform_free(veejay_t *info);

int vj_perform_audio_start(veejay_t * info);

int vj_perform_set_audio_mix_mode(veejay_t *info, int mode);
int vj_perform_get_audio_mix_mode(veejay_t *info);
int vj_perform_set_audio_mix_crossfade(veejay_t *info, int crossfade);
int vj_perform_get_audio_mix_crossfade(veejay_t *info);

void vj_perform_audio_status(struct timeval tmpstmp, unsigned int nb_out,
			     unsigned int nb_err);
int vj_perform_transition_sample( veejay_t *info, VJFrame *a, VJFrame *b );

void vj_perform_audio_stop(veejay_t * info);

void vj_perform_get_primary_frame(veejay_t * info, uint8_t ** frame );

void	vj_perform_get_primary_frame_420p(veejay_t *info, uint8_t **frame );

int vj_perform_tag_decode_buffers(veejay_t * info, int entry);

int vj_perform_queue_frame(veejay_t * info, int skip);

void vj_perform_inc_frame(veejay_t *info, int incr_val);

int vj_perform_queue_audio_frame(veejay_t * info, void *ptr,uint8_t *abuf, int speed, long long target_frame, int sample_id);

int vj_perform_queue_video_frame(veejay_t * info, VJFrame *dst);

int vj_perform_queue_audio_chunk(veejay_t *info, int client_frames_to_write, int audio_slice);

double vj_perform_initial_audio_queue(veejay_t *info);

void vj_perform_record_stop(veejay_t *info);

void vj_perform_record_sample_frame(veejay_t *info, int sample, int type); 

void vj_perform_record_tag_frame(veejay_t *info ); 

int	vj_perform_get_cropped_frame( veejay_t *info, uint8_t **frame, int crop );
void	vj_perform_get_crop_dimensions(veejay_t *info, int *w, int *h);
int	vj_perform_rand_update(veejay_t *info);
void	vj_perform_randomize(veejay_t *info);

void       vj_perform_free_plugin_frame(VJFrameInfo *f );

void       vj_perform_send_primary_frame_s2(veejay_t *info, int mcast, int dst_link, VJFrame *frame);
void       vj_perform_get_backstore( uint8_t **frame );
int        vj_perform_get_sampling(void);

int	vj_perform_get_width( veejay_t *info );
int	vj_perform_get_height( veejay_t *info );

void	vj_perform_follow_fade(veejay_t *info, int status);
size_t	vj_perform_fx_chain_size(void);

void	vj_perform_record_video_frame(veejay_t *info);

void vj_perform_start_offline_recorder(veejay_t *v, int rec_format, int stream_id, int duration, int autoplay, int sample_id);
int vj_perform_commit_offline_recording(veejay_t *info, int id, char *recording);

int vj_perform_try_sequence(veejay_t *info);

int vj_perform_get_next_sequence_id(veejay_t *info, int *type, int current, int *new_current);

int vj_perform_next_sequence( veejay_t *info, int *type, int *next_bank, int *next_slot );

void vj_perform_setup_transition(veejay_t *info, int next_sample_id, int next_type, int sample_id, int current_type, int next_seq_bank, int next_seq_idx );
int vj_perform_setup_manual_transition(veejay_t *info, int next_sample_id, int next_type, int sample_id, int current_type);
int vj_perform_manual_transition_audio_begin(veejay_t *info, int source_id);
void vj_perform_manual_transition_audio_end(veejay_t *info);
long vj_perform_take_manual_transition_audio_frame(veejay_t *info, int source_id);

void    vj_perform_reset_transition(veejay_t *info);

void	vj_tag_update_ascociated_samples(int s1);
int vj_perform_seq_setup_transition(veejay_t *info);

void vj_perform_initiate_edge_change(veejay_t *info, int edge_type, int prev_dir, int cur_dir);

int vj_perform_play_audio(veejay_t *info,
                          video_playback_setup *settings,
                          uint8_t *source,
                          int len,
                          uint8_t *silence);

int vj_perform_queue_audio_chunk_ext(veejay_t *info, int client_frames_to_write, long long target_frame, int fade_in, uint8_t *dst_buf);
void vj_perform_audio_transport_inputs(veejay_t *info, int *speed, int *sfd, double *runtime_rate);
/* offline renderer of the external route transport (the automatic mux) */
#define VJ_WAV_TRANSPORT_OTHER_SOURCE 15
void *vj_perform_wav_seed_new(int channels);
void vj_perform_wav_seed_request(void *seed);
int vj_perform_wav_seed_withdraw(void *seed);
void vj_perform_wav_seed_free(void *seed);
long vj_perform_wav_seed_frame(void *seed);
void vj_perform_wav_seed_reach_back(void *seed, double seconds);
int vj_perform_wav_seed_block(void *seed, long long *block, double *wav_pos);
void vj_perform_wav_note_seat(long ms);
int vj_perform_wav_last_seat(long long *block, int *ms);
int vj_perform_wav_last_xport(long long *block, int *speed, int *sfd, int *mode, int *reset, float *rate);
void *vj_perform_wav_transport_new(int audio_rate, int audio_chans, int audio_bps, double video_fps,
                                   void *seed, int *seeded, double *lag_seconds, int *cut,
                                   const char *wav_path, int wav_loop);
void vj_perform_wav_transport_free(void *ptr);
int vj_perform_wav_transport_block(void *ptr, uint8_t *out, const uint8_t *fresh, int frames, int frame_bytes,
                                   int sync_mode, int reset_seq, int speed, int sfd, double runtime_rate,
                                   int client_rate, long wav_ms);
/* the route tick: the WAV time (ms) of the frame of the next audio block, -1
   when no WAV route plays there; reverse reads the WAV from there */
void vj_perform_wav_note_target(long ms, const char *path, int loop);
int vj_perform_queue_audio_chunk_crossfade(
    veejay_t *info,
    int client_frames_to_write,
    long long target_frame_a,
    long long target_frame_b,
    uint8_t *audio_payload_chunk,
    int sample_b,
    long long trans_start_frame,
    long long trans_end_frame
);
void vj_produce_audio_chain(veejay_t *info, int sample_id);
void vj_audio_consume_chain(veejay_t *info, uint8_t *audio_chunk, int num_samples);

long vj_calc_next_subframe(veejay_t *info, int b);

void vj_perform_global_chain_reset(veejay_t *info);

void vj_perform_record_audio_source_reset(veejay_t *info);
void vj_perform_record_output_audio_tap_configure(veejay_t *info, int frame_bytes, int sample_rate);

#ifdef HAVE_JACK
int vj_perform_audio_sync_sample_seek_rearm(veejay_t *info, int sample_id, long target_frame, const char *reason);
int vj_perform_audio_sync_sample_seek_rearm_try(veejay_t *info, int sample_id, long target_frame, const char *reason);
int veejay_audio_sync_route_suspended(veejay_t *info, int sample_id);
int vj_perform_audio_output_peak_take(void);
long vj_perform_audio_output_clip_blocks(void);
void vj_perform_audio_source_transition_guard(int blocks);
void vj_perform_audio_source_transition_guard_ex(int blocks,
                                                        const char *reason,
                                                        int old_source,
                                                        int new_source,
                                                        int sync_mode,
                                                        int mute);
int vj_perform_audio_source_transition_guard_pending(void);
int vj_perform_audio_source_transition_silence_pending(void);
int vj_perform_audio_source_transition_fade_pending(void);
int vj_perform_audio_source_transition_guard_seq_debug(void);
#endif

#endif
