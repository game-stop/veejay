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
#ifndef VJ_AUDIO_PEAKS_H
#define VJ_AUDIO_PEAKS_H

/*
 * Waveform peaks for the WAV profile slots and for the original audio of
 * samples, served to clients by VIMS_AUDIO_SYNC_WAV_PEAKS and
 * VIMS_SAMPLE_AUDIO_PEAKS.
 *
 * Files are read only by a low priority worker thread with its own file
 * handles (a private WAV reader, a private clone of the sample's edit list).
 * The worker parses the WAV header and scans the audio once; the result is
 * cached at a fixed resolution: 5 ms per bucket for a WAV, 8 buckets per
 * video frame for a sample. Queries are answered from the cache; while a
 * scan runs the answer is "pending" and the client asks again later.
 *
 * Queries and forget calls are made from the VIMS thread and never wait for
 * the worker. A WAV slot query stats its file at most once per second, to
 * notice a replaced file, and never while holding the cache lock. A sample
 * query copies the names and frame range of the edit list (no file I/O);
 * its content hash is recomputed only when the edit list or range changed.
 * Nothing here runs on the render loop or the audio callback.
 */

#include <stdint.h>
#include <stddef.h>
#include <libel/vj-el.h>

#define VJ_AUDIO_PEAKS_MAX_BUCKETS 4096

#define VJ_AUDIO_PEAKS_READY    0
#define VJ_AUDIO_PEAKS_PENDING  1
#define VJ_AUDIO_PEAKS_ERROR   -1

typedef struct
{
    int status;                  /* VJ_AUDIO_PEAKS_* */
    int generation;              /* changes when the scanned media changes */
    long long from;              /* range covered, after clamping */
    long long to;
    int buckets;                 /* 0 unless status is READY */
    int8_t minmax[2 * VJ_AUDIO_PEAKS_MAX_BUCKETS];
} vj_audio_peaks_result_t;

/* Identity of a WAV file: hash of path, size and modification time;
 * 0 when the file cannot be stat'ed. Always 0..2^31-1. Calls stat(). */
int  vj_audio_peaks_wav_generation(const char *path);

/* from_ms..to_ms is half open; path NULL or empty means an empty slot */
void vj_audio_peaks_slot_query(int slot,
                               const char *path,
                               long long from_ms,
                               long long to_ms,
                               int buckets,
                               vj_audio_peaks_result_t *res);
void vj_audio_peaks_slot_forget(int slot);

/* frames are positions in the sample's edit list (the frame numbers of
 * the sample start/end and of the playback position); from..to is
 * inclusive and clamped to range_start..range_end */
void vj_audio_peaks_sample_query(int sample_id,
                                 editlist *el,
                                 long long range_start,
                                 long long range_end,
                                 long long from,
                                 long long to,
                                 int buckets,
                                 vj_audio_peaks_result_t *res);
void vj_audio_peaks_sample_forget(int sample_id);

/* "<status> <generation> <from> <to> <buckets>[ <hex>]"; returns length */
int  vj_audio_peaks_format(const vj_audio_peaks_result_t *res, char *dst, size_t dst_len);
size_t vj_audio_peaks_format_size(const vj_audio_peaks_result_t *res);

void vj_audio_peaks_shutdown(void);

#endif
