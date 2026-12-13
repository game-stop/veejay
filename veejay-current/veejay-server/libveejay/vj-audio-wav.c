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
#include <config.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <math.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <libveejay/vj-audio-wav.h>

/* bytes 2..15 of KSDATAFORMAT_SUBTYPE_PCM / _IEEE_FLOAT; bytes 0..1 hold the format tag */
static const uint8_t wav_subformat_tail[14] = {
    0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
    0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71
};

static uint32_t wav_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t wav_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void wav_reason(vj_audio_wav_info_t *info, const char *fmt, int a, int b)
{
    snprintf(info->reason, sizeof(info->reason), fmt, a, b);
}

static int wav_check_playable(vj_audio_wav_info_t *info)
{
    if(info->format == VJ_AUDIO_WAV_FORMAT_PCM) {
        if(info->bits != 8 && info->bits != 16 && info->bits != 24 && info->bits != 32) {
            wav_reason(info, "%d-bit PCM is not supported (8, 16, 24 or 32-bit)", info->bits, 0);
            return 0;
        }
    }
    else if(info->format == VJ_AUDIO_WAV_FORMAT_FLOAT) {
        if(info->bits != 32 && info->bits != 64) {
            wav_reason(info, "%d-bit float is not supported (32 or 64-bit)", info->bits, 0);
            return 0;
        }
    }
    else {
        wav_reason(info, "encoding 0x%04x is not supported (PCM or IEEE float)", info->format, 0);
        return 0;
    }

    if(info->channels < 1 || info->channels > VJ_AUDIO_WAV_MAX_CHANNELS) {
        wav_reason(info, "%d channels are not supported (mono or stereo)", info->channels, 0);
        return 0;
    }

    if(info->sample_rate < VJ_AUDIO_WAV_MIN_RATE || info->sample_rate > VJ_AUDIO_WAV_MAX_RATE) {
        wav_reason(info, "sample rate %d Hz is out of range (%d..384000 Hz)",
                   info->sample_rate, VJ_AUDIO_WAV_MIN_RATE);
        return 0;
    }

    {
        const int sample_bytes = (info->bits + 7) / 8;
        const int expect_align = info->channels * sample_bytes;

        /* a missing or too small alignment is read packed, as it always was */
        if(info->block_align < expect_align)
            info->block_align = expect_align;

        if(info->block_align % info->channels != 0) {
            wav_reason(info, "block alignment %d is not a multiple of %d channels",
                       info->block_align, info->channels);
            return 0;
        }

        if(info->block_align > 2 * expect_align) {
            wav_reason(info, "block alignment %d is too large for %d bytes per frame",
                       info->block_align, expect_align);
            return 0;
        }

        /* wider containers (24-bit samples in 4 bytes) keep the sample in
           the first bytes of each slot */
        info->sample_stride = info->block_align / info->channels;
        if(info->sample_stride < sample_bytes)
            info->sample_stride = sample_bytes;
    }

    info->total_frames = info->data_bytes / info->block_align;
    info->length_ms = (info->total_frames * 1000LL) / (long long)info->sample_rate;

    if(info->total_frames <= 0) {
        wav_reason(info, "data chunk holds no sample frames", 0, 0);
        return 0;
    }

    return 1;
}

/* a plausible RIFF chunk header: printable four character code and a size
   that fits in the file */
static int wav_chunk_header_at(FILE *fp, long long pos, long long file_size)
{
    uint8_t chdr[8];
    uint32_t size;

    if(file_size >= 0 && pos + 8 > file_size)
        return 0;
    if(fseeko(fp, (off_t)pos, SEEK_SET) != 0 || fread(chdr, 1, sizeof(chdr), fp) != sizeof(chdr))
        return 0;

    for(int i = 0; i < 4; i++) {
        if(chdr[i] < 0x20 || chdr[i] > 0x7e)
            return 0;
    }

    size = wav_le32(chdr + 4);
    return file_size < 0 || pos + 8 + (long long)size <= file_size;
}

int vj_audio_wav_probe_fp(FILE *fp, vj_audio_wav_info_t *info)
{
    uint8_t hdr[12];
    long long file_size = -1;
    int got_fmt = 0;
    struct stat st;

    if(!info)
        return 0;

    memset(info, 0, sizeof(*info));

    if(!fp) {
        wav_reason(info, "file is not open", 0, 0);
        return 0;
    }

    if(fstat(fileno(fp), &st) == 0 && S_ISREG(st.st_mode))
        file_size = (long long)st.st_size;

    if(fseeko(fp, 0, SEEK_SET) != 0 || fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) {
        wav_reason(info, "file is too short for a RIFF header", 0, 0);
        return 0;
    }

    if(memcmp(hdr, "RF64", 4) == 0) {
        wav_reason(info, "RF64 (64-bit RIFF) WAV files are not supported", 0, 0);
        return 0;
    }

    if(memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        wav_reason(info, "not a RIFF/WAVE file", 0, 0);
        return 0;
    }

    for(;;) {
        uint8_t chdr[8];
        uint32_t size;
        long long pos;
        long long next;

        if(fread(chdr, 1, sizeof(chdr), fp) != sizeof(chdr))
            break;

        size = wav_le32(chdr + 4);
        pos = (long long)ftello(fp);
        if(pos < 0)
            break;
        next = pos + (long long)size + (long long)(size & 1U);

        if(memcmp(chdr, "fmt ", 4) == 0) {
            uint8_t fmt[40];
            size_t n = size < sizeof(fmt) ? (size_t)size : sizeof(fmt);
            int tag;

            if(n < 16 || fread(fmt, 1, n, fp) != n) {
                wav_reason(info, "fmt chunk is truncated", 0, 0);
                return 0;
            }

            tag = (int)wav_le16(fmt + 0);
            info->channels = (int)wav_le16(fmt + 2);
            info->sample_rate = (int)wav_le32(fmt + 4);
            info->block_align = (int)wav_le16(fmt + 12);
            info->bits = (int)wav_le16(fmt + 14);
            info->valid_bits = info->bits;

            if(tag == VJ_AUDIO_WAV_FORMAT_EXTENSIBLE) {
                if(n < 40) {
                    wav_reason(info, "WAVE_FORMAT_EXTENSIBLE fmt chunk is truncated", 0, 0);
                    return 0;
                }
                info->valid_bits = (int)wav_le16(fmt + 18);
                if(info->valid_bits <= 0 || info->valid_bits > info->bits)
                    info->valid_bits = info->bits;
                if(memcmp(fmt + 26, wav_subformat_tail, sizeof(wav_subformat_tail)) != 0) {
                    wav_reason(info, "WAVE_FORMAT_EXTENSIBLE sub format is not PCM or IEEE float", 0, 0);
                    return 0;
                }
                tag = (int)wav_le16(fmt + 24);
            }

            info->format = tag;
            got_fmt = 1;
        }
        else if(memcmp(chdr, "data", 4) == 0) {
            long long bytes = (long long)size;

            if(!got_fmt) {
                wav_reason(info, "data chunk comes before the fmt chunk", 0, 0);
                return 0;
            }

            if(file_size >= 0) {
                long long left = file_size - pos;

                if(left < 0)
                    left = 0;

                /* streaming writers leave 0 or 0xffffffff in the size field
                   of the last chunk: the data runs to the end of the file.
                   A 0 size followed by another chunk is an empty data chunk,
                   and the chunks after it are never played as audio. */
                if(size == 0xffffffffU)
                    bytes = left;
                else if(size == 0 && !wav_chunk_header_at(fp, pos, file_size))
                    bytes = left;

                /* a truncated file holds less than the header promises */
                if(bytes > left)
                    bytes = left;
            }
            else if(size == 0xffffffffU) {
                bytes = 0x7fffffffffffLL;
            }

            info->is_wav = 1;
            info->data_start = pos;
            info->data_bytes = bytes;

            /* length as read packed; wav_check_playable() settles the
               alignment of playable files */
            {
                int packed = info->channels * ((info->bits + 7) / 8);
                int align = info->block_align > packed ? info->block_align : packed;
                if(align > 0 && info->sample_rate > 0) {
                    info->total_frames = bytes / align;
                    info->length_ms = (info->total_frames * 1000LL) / (long long)info->sample_rate;
                }
            }

            info->playable = wav_check_playable(info);
            if(info->playable && fseeko(fp, (off_t)info->data_start, SEEK_SET) != 0) {
                wav_reason(info, "cannot seek to the sample data", 0, 0);
                info->playable = 0;
            }
            return info->playable;
        }

        if(size == 0xffffffffU || (file_size >= 0 && next > file_size))
            break;
        if(fseeko(fp, (off_t)next, SEEK_SET) != 0)
            break;
    }

    wav_reason(info, got_fmt ? "no data chunk" : "no fmt chunk", 0, 0);
    return 0;
}

int vj_audio_wav_probe(const char *path, vj_audio_wav_info_t *info)
{
    FILE *fp;
    int ok;

    if(!info)
        return 0;

    if(!path || !path[0]) {
        memset(info, 0, sizeof(*info));
        wav_reason(info, "empty path", 0, 0);
        return 0;
    }

    fp = fopen(path, "rb");
    if(!fp) {
        memset(info, 0, sizeof(*info));
        snprintf(info->reason, sizeof(info->reason), "cannot open: %s", strerror(errno));
        return 0;
    }

    ok = vj_audio_wav_probe_fp(fp, info);
    fclose(fp);
    return ok;
}

static inline int wav_clip16(long v)
{
    return v < -32768 ? -32768 : (v > 32767 ? 32767 : (int)v);
}

static inline int wav_float_to_s16(double f)
{
    if(!(f == f))           /* NaN */
        return 0;
    if(f > 1.0)
        f = 1.0;
    else if(f < -1.0)
        f = -1.0;
    return wav_clip16(lrint(f * 32767.0));
}

static inline int wav_sample_s16(const vj_audio_wav_info_t *info, const uint8_t *p)
{
    if(info->format == VJ_AUDIO_WAV_FORMAT_FLOAT) {
        if(info->bits == 32) {
            uint32_t u = wav_le32(p);
            float f;
            memcpy(&f, &u, sizeof(f));
            return wav_float_to_s16((double)f);
        }
        else {
            uint64_t u = (uint64_t)wav_le32(p) | ((uint64_t)wav_le32(p + 4) << 32);
            double d;
            memcpy(&d, &u, sizeof(d));
            return wav_float_to_s16(d);
        }
    }

    switch(info->bits) {
        case 8:
            return ((int)p[0] - 128) * 256;
        case 16:
            return (int)(int16_t)wav_le16(p);
        case 24: {
            int32_t v = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 8;
            return wav_clip16(((long)v + 128L) >> 8);
        }
        case 32: {
            int32_t v = (int32_t)wav_le32(p);
            return wav_clip16((long)(((int64_t)v + 32768LL) >> 16));
        }
        default:
            return 0;
    }
}

void vj_audio_wav_decode_s16(const vj_audio_wav_info_t *info,
                             const uint8_t *src,
                             int frames,
                             uint8_t *dst)
{
    int sample_bytes;

    if(!info || !src || !dst || frames <= 0 || info->channels <= 0)
        return;

    sample_bytes = info->sample_stride > 0 ? info->sample_stride : (info->bits + 7) / 8;

    if(info->format == VJ_AUDIO_WAV_FORMAT_PCM && info->bits == 16 &&
       info->block_align == info->channels * 2)
    {
        memcpy(dst, src, (size_t)frames * (size_t)info->block_align);
        return;
    }

    for(int f = 0; f < frames; f++) {
        const uint8_t *fp = src + (size_t)f * (size_t)info->block_align;
        for(int c = 0; c < info->channels; c++) {
            int v = wav_sample_s16(info, fp + (size_t)c * (size_t)sample_bytes);
            *dst++ = (uint8_t)(v & 0xff);
            *dst++ = (uint8_t)((v >> 8) & 0xff);
        }
    }
}

const char *vj_audio_wav_format_name(const vj_audio_wav_info_t *info, char *buf, int buf_len)
{
    if(!buf || buf_len <= 0)
        return "";

    if(!info || !info->is_wav) {
        snprintf(buf, (size_t)buf_len, "unknown");
        return buf;
    }

    snprintf(buf, (size_t)buf_len, "%d-bit %s, %d ch, %d Hz",
             info->bits,
             info->format == VJ_AUDIO_WAV_FORMAT_FLOAT ? "float" :
             (info->format == VJ_AUDIO_WAV_FORMAT_PCM ? "PCM" : "encoded"),
             info->channels,
             info->sample_rate);
    return buf;
}
