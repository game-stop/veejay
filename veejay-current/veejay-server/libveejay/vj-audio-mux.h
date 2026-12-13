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
#ifndef VJ_AUDIO_MUX_H
#define VJ_AUDIO_MUX_H

/*
 * Muxing a WAV profile slot into a copy of a sample's clip
 * (VIMS_AUDIO_MUX_WAV, VIMS_AUDIO_MUX_AUTO).
 *
 * A job writes a new AVI with the frames start..end of the sample's edit
 * list and the WAV as its audio track, then adds that file as a new sample.
 * Frame n of the new clip carries the WAV from wav_ms + n * 1000 / fps on,
 * resampled to the output rate; per frame exactly
 *     floor((n + 1) * rate / fps) - floor(n * rate / fps)
 * sample frames are written, so the audio never drifts from the picture.
 *
 *  - Video: compressed frames are copied unchanged when every file of the
 *    range is an AVI with an intra-frame codec lav_io writes (MJPEG,
 *    HuffYUV, LJPEG, LZO, QOI, VJ20/VJ22, IYUV, YV16, DV) and all share one
 *    codec and size. Otherwise frames are decoded and encoded with the
 *    sample recorder's codec at the project size (MJPEG when the recorder
 *    codec does not write a file lav_io can mux).
 *  - Audio: signed 16-bit PCM at the rate and channel count of the clip's
 *    audio; for a clip without audio, stereo at the JACK rate (48000 Hz
 *    without JACK). The WAV is resampled with a windowed sinc. A mono WAV
 *    feeds every output channel, a stereo WAV feeds a mono clip with the
 *    average and channels 1 and 2 of a wider clip.
 *  - Mode 0 replaces the audio. Mode 1 adds the WAV to the original audio
 *    at unity gain with a soft clip above -2.5 dBFS.
 *  - Past the end of the WAV the audio is silent, or wraps when the slot
 *    loops. Frames before the switch frame of a derived mapping keep their
 *    original audio (silence for a clip without audio).
 *  - The automatic mux of a recording keeps, per written frame, the source
 *    frame it showed and whether the engine re-seated the WAV there (loop
 *    edge, ping-pong bounce, random jump, seek, arming), and places the WAV
 *    as the engine played it: each run starts at the anchor mapping of its
 *    first frame (of the landing frame, plus the cursor moves since, when
 *    the render after a loop edge no longer showed it) and streams on at 1x, a re-seat crossfades the old run
 *    into the new one over 8 ms with the engine's raised cosine gains, and
 *    frames showing a source frame before the switch frame keep their
 *    original audio.
 *  - The output is written next to the first source file of the range,
 *    or into the working directory (where the recorder writes) when that
 *    directory is not writable, as <name>-wav<slot>.avi, then
 *    <name>-wav<slot>-2.avi and so on; nothing is overwritten.
 *
 * One job runs at a time in a low priority worker thread with its own
 * clone of the edit list, so deleting the source sample while it runs is
 * safe. Starting, completing (adding the sample) and the automatic mux
 * all run on the thread that handles VIMS events and records samples.
 * Nothing here runs on the audio callback.
 */

#include <libsubsample/subsample.h>
#include <libveejay/vj-lib.h>

#define VJ_AUDIO_MUX_MODE_REPLACE 0
#define VJ_AUDIO_MUX_MODE_MIX     1

/* VIMS_AUDIO_MUX_WAV. sample_id 0 = current sample; slot 0 = the slot the
 * sample is bound to; wav_ms_at_start -1 = derive from the sample's anchor
 * pair. Returns 1 when a job started, 0 when refused or failed. */
int  vj_audio_mux_start(veejay_t *info, int sample_id, int slot, int wav_ms_at_start, int mode);

/* VIMS_AUDIO_MUX_AUTO, not persisted (like the recorder settings) */
void vj_audio_mux_set_auto(int on);
int  vj_audio_mux_get_auto(void);

/* VJ_STATUS_AUDIO_MUX_AUTO, _PROGRESS and _RESULT */
char *vj_audio_mux_status(char *ptr);

/* once per cycle on the VIMS thread: adds the sample of a finished job and
 * starts a queued automatic one */
void vj_audio_mux_poll(veejay_t *info);

/* Sample recorder hooks for the automatic mux, on the recording thread:
 * note_transport before the producer reads the frame it renders (it takes
 * the engine's WAV re-seat counters with that frame), record_frame before
 * each frame of a sample recording is written, record_committed after a
 * finished file was added as new_sample_id (0 or less when adding failed,
 * or the id the commit returned, which is checked to be that file). */
void vj_audio_mux_note_transport(veejay_t *info);
/* note_transport for a frame the producer presents from the sample clock:
 * the re-seat and arm counters and the advance_state values logged right
 * after the cursor moved to that frame */
void vj_audio_mux_note_transport_at(veejay_t *info, int reseat, int arm,
                                    long long tick, long long edge_tick, long long edge_frame);
/* on the thread that advances the transport, after each move of the cursor
 * to frame; edge: a loop edge of the playing sample landed there */
void vj_audio_mux_note_advance(long long frame, int edge);
/* the moves counted by note_advance, and the move and frame of the last
 * loop edge */
void vj_audio_mux_advance_state(long long *tick, long long *edge_tick, long long *edge_frame);
void vj_audio_mux_record_frame(veejay_t *info, int sample_id);
/* frames of the current recording captured so far (any thread) */
long vj_audio_mux_captured_frames(void);
void vj_audio_mux_record_committed(veejay_t *info, int sample_id, int new_sample_id);

/* A WAV file read at any frame, for the engine's transport: frame k as
   16-bit samples of the file's channels, NULL for silence (before the start,
   past the end of a WAV that does not loop). */
void *vj_audio_mux_wav_reader_open(const char *path, int loop);
void vj_audio_mux_wav_reader_close(void *reader);
int  vj_audio_mux_wav_reader_format(void *reader, int *rate, int *chans);
const int16_t *vj_audio_mux_wav_reader_frame(void *reader, long long k);

/* cancels and joins a running job, removes its partial file */
void vj_audio_mux_shutdown(void);

#endif
