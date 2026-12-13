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
#ifndef VJ_AUDIO_WAV_H
#define VJ_AUDIO_WAV_H

/*
 * RIFF/WAVE header parsing and sample conversion.
 *
 * Used by the WAV sync provider (vj-audio-sync.c), the WAV profile slots
 * (liblavplayvj.c) and the waveform peak scanner (vj-audio-peaks.c), so all
 * three agree on what a playable WAV is.
 *
 * Playable: RIFF/WAVE with a fmt chunk before the data chunk, format PCM
 * (8-bit unsigned, 16/24/32-bit signed) or IEEE float (32/64-bit), also when
 * wrapped in WAVE_FORMAT_EXTENSIBLE, 1 or 2 channels, 1000..384000 Hz.
 * The block alignment may pad each sample to a wider container (for
 * example 24-bit samples in 4 bytes), up to twice the packed size.
 * Unknown chunks (LIST, bext, fact, JUNK, ...) are skipped.  Every playable
 * format is converted to signed 16-bit by vj_audio_wav_decode_s16().
 */

#include <stdio.h>
#include <stdint.h>

#define VJ_AUDIO_WAV_FORMAT_PCM        1
#define VJ_AUDIO_WAV_FORMAT_FLOAT      3
#define VJ_AUDIO_WAV_FORMAT_EXTENSIBLE 0xFFFE

#define VJ_AUDIO_WAV_MIN_RATE      1000
#define VJ_AUDIO_WAV_MAX_RATE      384000
#define VJ_AUDIO_WAV_MAX_CHANNELS  2

typedef struct
{
    int is_wav;              /* RIFF/WAVE header with fmt and data chunks */
    int playable;            /* the engine can play this format */
    int format;              /* VJ_AUDIO_WAV_FORMAT_PCM or _FLOAT (EXTENSIBLE resolved) */
    int channels;
    int sample_rate;
    int bits;                /* container bits per sample: 8, 16, 24, 32 or 64 */
    int valid_bits;          /* significant bits (EXTENSIBLE), else bits */
    int block_align;         /* bytes per sample frame in the file */
    int sample_stride;       /* bytes per sample in the file: block_align / channels */
    long long data_start;    /* byte offset of the first sample */
    long long data_bytes;    /* bytes of sample data (clamped to the file) */
    long long total_frames;
    long long length_ms;
    char reason[160];        /* why the file is not playable */
} vj_audio_wav_info_t;

/* Parse the header of an open file. The file position is left at
 * data_start when the result is playable. Returns info->playable. */
int  vj_audio_wav_probe_fp(FILE *fp, vj_audio_wav_info_t *info);

/* Open, parse and close. Returns info->playable. */
int  vj_audio_wav_probe(const char *path, vj_audio_wav_info_t *info);

/* Bytes per sample frame of the decoded (signed 16-bit) stream. */
static inline int vj_audio_wav_s16_frame_bytes(const vj_audio_wav_info_t *info)
{
    return info ? info->channels * 2 : 0;
}

/* Convert `frames` sample frames from the file layout described by `info`
 * into interleaved signed 16-bit little endian with the same channel count.
 * src and dst may not overlap. */
void vj_audio_wav_decode_s16(const vj_audio_wav_info_t *info,
                             const uint8_t *src,
                             int frames,
                             uint8_t *dst);

/* Short human readable description, e.g. "24-bit PCM" or "32-bit float". */
const char *vj_audio_wav_format_name(const vj_audio_wav_info_t *info,
                                     char *buf,
                                     int buf_len);

#endif
