 /*
 * This program is free software; you can redistribute it and/or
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
 */

/* todo: cleanup. lots bad things. */
#ifndef VJ_LIBLAVPLAY_H
#define VJ_LIBLAVPLAY_H
#include <config.h>
#include "vj-lib.h"

#if defined(__GNUC__)
#define VJ_LIB_LOCAL __attribute__((visibility("hidden")))
#else
#define VJ_LIB_LOCAL
#endif

void	veejay_set_instance( veejay_t *info );

veejay_t *veejay_malloc(void);

void veejay_change_playback_mode(veejay_t *info, int pm, int sample);
void veejay_change_playback_mode_transition(veejay_t *info, int pm, int sample);

int veejay_free(veejay_t *info);
void	vj_lock(veejay_t *info);

void	vj_unlock(veejay_t *info);
void veejay_busy(veejay_t * info);
void veejay_signal_loop(void *);

int veejay_init_editlist(veejay_t * info);

int veejay_init(veejay_t *info,int w, int h, char *arg, int td, int ta);

int veejay_open(veejay_t *info);

int veejay_open_files(veejay_t * info, char **files, int num_files, float fps, int force, int pixfmt,	char norm, int switch_jpeg);

int veejay_main(veejay_t * info);

void veejay_quit(veejay_t *info);

int veejay_dummy_open(veejay_t * info,int ofps, char *file, int pixfmt);

int veejay_close(veejay_t *info);

char     *veejay_title(veejay_t *info);

void veejay_sample_set_initial_positions(veejay_t *info);

void veejay_prepare_sample_positions(int id);

int veejay_setup_video_out(veejay_t *info);

VJ_LIB_LOCAL VJFrame *veejay_video_queue_reserve_buffer(veejay_t *info);
VJ_LIB_LOCAL void veejay_video_queue_post_frame(veejay_t *info, VJFrame *vf);
VJ_LIB_LOCAL VJFrame *veejay_video_queue_get_frame(veejay_t *info);
VJ_LIB_LOCAL void video_queue_return_frame(veejay_t *info, VJFrame *vf);

void veejay_reset_sample_positions(veejay_t *info, int sample_id);
long veejay_sample_rewind(veejay_t *info, int sample_id);

void veejay_stop_sampling(veejay_t *info);

void veejay_set_sample(veejay_t *info, int sample);

int veejay_set_frame(veejay_t *info, long frame_num);

void veejay_change_state(veejay_t *info, int new_state);

int veejay_set_speed(veejay_t *info , int speed, int force_seek);

int veejay_hold_frame(veejay_t *info, int rrp, int pos);

int veejay_increase_frame(veejay_t * info, long numframes);

void	veejay_composite_transform_points( veejay_t *info, void *coords, int points, int blob_id, int cx, int cy,int w, int h, int num_objects,uint8_t *plane );

void	veejay_composite_dummy(void);

int	veejay_composite_active( veejay_t *info );


int veejay_create_tag(veejay_t * info, int type, char *filename,
			int index, int palette, int channel);

int veejay_set_framedup(veejay_t *info, int n);

void    veejay_set_framerate( veejay_t *info , float fps );

int veejay_get_state(veejay_t *info); 

int veejay_create_sample(veejay_t * info, long start, long end);

int veejay_edit_copy(veejay_t *info, editlist *el, long start, long end);

int veejay_edit_delete(veejay_t *info, editlist *el,  long start, long end);

int veejay_edit_cut(veejay_t * info, editlist *el, long start, long end);

int veejay_edit_paste(veejay_t * info, editlist *el, long destination);

int veejay_edit_move(veejay_t * info, editlist *el , long start, long end,long dest);

int veejay_edit_addmovie(veejay_t * info, editlist *el, char *movie, long start );

int veejay_edit_addmovie_sample(veejay_t * info, char *movie , int new_s);

int veejay_edit_set_playable(veejay_t * info, long start, long end);

void veejay_set_sampling(veejay_t *info, subsample_mode_t m);


int veejay_toggle_audio(veejay_t * info, int audio);

int veejay_save_selection(veejay_t * info, char *filename, long start,long end);

int veejay_save_all(veejay_t * info, char *filename, long n1, long n2);

int vj_server_setup(veejay_t *info);

void veejay_default_tags(veejay_t *info); 

void veejay_loop_count(veejay_t *info);

editlist *veejay_edit_copy_to_new(veejay_t * info, editlist *el, long start, long end);

void veejay_change_state_save(veejay_t * info, int new_state);
int veejay_write_recovery_files(veejay_t *info);

void veejay_handle_signal(int sig, siginfo_t *si, void *unused);

void     veejay_check_homedir(void *arg);

void     veejay_auto_loop(veejay_t *info);

int      prepare_cache_line(int perc, int n_slots);

int	veejay_set_yuv_range( veejay_t *info );

int	veejay_start_playing_sample( veejay_t *info, int sample_id );

void usleep_accurate(long long usec, video_playback_setup *settings);

void	veejay_event_handle(veejay_t *info);

int veejay_set_record_audio_source(veejay_t *info, int source);

#ifdef HAVE_JACK
void veejay_audio_sync_thread_set_enabled(int enabled);
void veejay_audio_beat_thread_set_enabled(int enabled);
#endif

int veejay_audio_beat_toggle(veejay_t *info);
int veejay_audio_beat_set_enabled(veejay_t *info, int enabled);
int veejay_audio_beat_push_config(veejay_t *info, int freeze_ms, int cooldown_ms, int threshold, int input_channels);
int veejay_audio_beat_is_enabled(veejay_t *info);
int veejay_audio_beat_get_status(veejay_t *info, int *enabled, int *open, long *hits, int *level_q15, int *transient_q8);

int veejay_audio_sync_set_enabled(veejay_t *info, int enabled);
int veejay_audio_sync_set_mode_control(veejay_t *info, int mode);
int veejay_audio_sync_set_bridge_correction(veejay_t *info, int max_pct);

int veejay_audio_sync_set_external_jack(veejay_t *info, int mode, int channels);
int veejay_audio_sync_set_external_wav(veejay_t *info, const char *path, int loop, int mode);
int veejay_audio_sync_set_target_clock(veejay_t *info, int bpm_x10, int phase_pct, int confidence_pct);
#ifdef HAVE_JACK
int veejay_audio_sync_global_status(veejay_t *info, int enabled);
int veejay_audio_sync_global_mode(veejay_t *info, int mode);
int veejay_audio_sync_global_jack(veejay_t *info, int mode, int channels);
int veejay_audio_sync_global_wav(veejay_t *info, const char *path, int loop, int mode);
#endif

#endif
