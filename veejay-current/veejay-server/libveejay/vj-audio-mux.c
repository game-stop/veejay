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
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#endif
#include <veejaycore/defs.h>
#include <veejaycore/vjmem.h>
#include <veejaycore/vj-msg.h>
#include <veejaycore/atomic.h>
#include <libsample/sampleadm.h>
#include <libsubsample/subsample.h>
#include <libsamplerec/samplerecord.h>
#include <libstream/vj-tag.h>
#include <libel/lav_io.h>
#include <libel/vj-el.h>
#include <libel/vj-avcodec.h>
#include <libveejay/vj-lib.h>
#include <libveejay/vj-event.h>
#include <libveejay/libveejay.h>
#include <libveejay/vj-audio-wav.h>
#include <libveejay/vj-audio-mux.h>
#ifdef HAVE_JACK
#include <libveejay/vj-jack.h>
#endif

#define MUX_LOG "[AUDIO-MUX]"

#define MUX_WORKER_NICE   10
#define MUX_QUEUE_MAX     8

/* windowed sinc: zero crossings on each side, table steps per crossing */
#define MUX_KERNEL_ZEROS  16
#define MUX_KERNEL_STEPS  512
/* passband edge as a fraction of the lower Nyquist frequency */
#define MUX_KERNEL_CUTOFF 0.95

/* decoded WAV frames kept in memory: a sliding window and the head of the
   file, which a looping WAV reads again after each wrap */
#define MUX_WAV_WINDOW    65536
#define MUX_WAV_HEAD      16384

/* soft clip of the mix above -2.5 dBFS */
#define MUX_SOFT_KNEE     0.75f

#define MUX_DEFAULT_RATE  48000
#define MUX_DEFAULT_CHANS 2

typedef struct
{
    int sample_id;          /* sample whose frames are muxed */
    int slot;               /* WAV profile slot 1..4 */
    double wav_ms;          /* WAV time at the first frame */
    long keep_frames;       /* leading frames that keep their original audio */
    int mode;               /* VJ_AUDIO_MUX_MODE_* */
    int automatic;
} mux_request_t;

typedef struct
{
    mux_request_t rq;
    editlist *soft;         /* names and frame range only, no open handles */
    char src_file[PATH_MAX];
    char wav_path[4096];
    int loop;
    int rec_format;
    int pixel_format;
    VJFrame tmpl;           /* project frame, for encoding */
    long fallback_rate;
    int fallback_chans;
    char out_path[PATH_MAX];
    int ok;
} mux_job_t;

/* WAV reader of the worker */
typedef struct
{
    FILE *fp;
    vj_audio_wav_info_t info;
    int loop;
    long long total;
    int chans;
    uint8_t *raw;
    int16_t *win;
    long long win_start;
    int win_len;
    int16_t *head;
    int head_len;
    int margin;
    int error;
} mux_wav_t;

/* everything below is touched only by the thread that handles VIMS and
   records samples, except where noted */
static pthread_t mux_thread;
static mux_job_t *mux_job = NULL;          /* owned by the worker while it runs */
static mux_request_t mux_queue[MUX_QUEUE_MAX];
static int mux_queue_len = 0;

/* shared with the worker and the status writer */
static volatile int mux_cancel = 0;
static volatile int mux_finished = 0;
static volatile int mux_progress = -1;
static volatile int mux_result = 0;
static volatile int mux_auto = 0;

/* the automatic mux: what the first frame of the current recorded file
   showed, captured on the recording thread */
static struct
{
    int active;
    int sample_id;
    int slot;
    double fps;
    double wav_ms;
    long keep_frames;
    long long first_frame;
    int audible;
    int audible_ms;
    double audible_expected_ms;
    int written;            /* the encoder wrote a frame of this file */
    long long last_seq;     /* display sequence of the last recorded frame */
} mux_cap;

static float mux_kernel[MUX_KERNEL_ZEROS * MUX_KERNEL_STEPS + 2];
static pthread_once_t mux_kernel_once = PTHREAD_ONCE_INIT;

static void mux_kernel_init(void)
{
    int n = MUX_KERNEL_ZEROS * MUX_KERNEL_STEPS;

    for(int i = 0; i <= n; i++) {
        double u = (double)i / (double)MUX_KERNEL_STEPS;
        double s = (i == 0) ? 1.0 : sin(M_PI * u) / (M_PI * u);
        double r = u / (double)MUX_KERNEL_ZEROS;
        /* Blackman */
        double w = 0.42 + 0.5 * cos(M_PI * r) + 0.08 * cos(2.0 * M_PI * r);
        mux_kernel[i] = (float)(s * w);
    }
    mux_kernel[n + 1] = 0.0f;
}

static inline float mux_kernel_at(double u)
{
    double x;
    int i;

    if(u >= (double)MUX_KERNEL_ZEROS)
        return 0.0f;
    x = u * (double)MUX_KERNEL_STEPS;
    i = (int)x;
    return mux_kernel[i] + (mux_kernel[i + 1] - mux_kernel[i]) * (float)(x - (double)i);
}

static const char *mux_mode_name(int mode)
{
    return mode == VJ_AUDIO_MUX_MODE_MIX ? "mix" : "replace";
}

static void mux_fail(const char *what)
{
    atomic_store_int(&mux_result, -1);
    veejay_msg(VEEJAY_MSG_ERROR, "%s %s", MUX_LOG, what);
}

/* ---------------------------------------------------------------- WAV */

static int mux_wav_read(mux_wav_t *w, long long start, int16_t *dst, int count)
{
    size_t got;
    off_t pos = (off_t)(w->info.data_start + start * (long long)w->info.block_align);

    if(start < 0 || start >= w->total || count <= 0)
        return 0;
    if(start + count > w->total)
        count = (int)(w->total - start);

    if(fseeko(w->fp, pos, SEEK_SET) != 0) {
        w->error = 1;
        return 0;
    }

    got = fread(w->raw, (size_t)w->info.block_align, (size_t)count, w->fp);
    if(got < (size_t)count)
        w->error = 1;
    if(got > 0)
        vj_audio_wav_decode_s16(&w->info, w->raw, (int)got, (uint8_t*)dst);
    if(got < (size_t)count)
        memset(dst + got * (size_t)w->chans, 0, ((size_t)count - got) * (size_t)w->chans * sizeof(int16_t));
    return count;
}

static void mux_wav_close(mux_wav_t *w)
{
    if(w->fp)
        fclose(w->fp);
    free(w->raw);
    free(w->win);
    free(w->head);
    memset(w, 0, sizeof(*w));
}

static int mux_wav_open(mux_wav_t *w, const char *path, int loop, char *reason, size_t reason_len)
{
    memset(w, 0, sizeof(*w));

    w->fp = fopen(path, "rb");
    if(!w->fp) {
        snprintf(reason, reason_len, "%s", strerror(errno));
        return 0;
    }

    if(!vj_audio_wav_probe_fp(w->fp, &w->info)) {
        snprintf(reason, reason_len, "%s", w->info.reason[0] ? w->info.reason : "not a playable WAV file");
        mux_wav_close(w);
        return 0;
    }

    w->total = w->info.total_frames;
    w->chans = w->info.channels;
    w->loop = loop;
    if(w->total <= 0 || w->chans < 1 || w->chans > VJ_AUDIO_WAV_MAX_CHANNELS) {
        snprintf(reason, reason_len, "no audio data");
        mux_wav_close(w);
        return 0;
    }

    w->raw = (uint8_t*)vj_malloc((size_t)MUX_WAV_WINDOW * (size_t)w->info.block_align);
    w->win = (int16_t*)vj_malloc((size_t)MUX_WAV_WINDOW * (size_t)w->chans * sizeof(int16_t));
    w->head_len = (int)(w->total < MUX_WAV_HEAD ? w->total : MUX_WAV_HEAD);
    w->head = (int16_t*)vj_malloc((size_t)w->head_len * (size_t)w->chans * sizeof(int16_t));
    if(!w->raw || !w->win || !w->head) {
        snprintf(reason, reason_len, "out of memory");
        mux_wav_close(w);
        return 0;
    }

    mux_wav_read(w, 0, w->head, w->head_len);
    w->win_start = 0;
    w->win_len = 0;
    if(w->error) {
        snprintf(reason, reason_len, "read error");
        mux_wav_close(w);
        return 0;
    }
    return 1;
}

/* the s16 samples of WAV frame k, NULL for silence */
static inline const int16_t *mux_wav_frame(mux_wav_t *w, long long k)
{
    if(w->loop) {
        k %= w->total;
        if(k < 0)
            k += w->total;
    }
    else if(k < 0 || k >= w->total) {
        return NULL;
    }

    if(k < w->head_len)
        return w->head + k * w->chans;

    if(k < w->win_start || k >= w->win_start + w->win_len) {
        long long start = k - w->margin;
        if(start < w->head_len)
            start = w->head_len;
        w->win_start = start;
        w->win_len = mux_wav_read(w, start, w->win, MUX_WAV_WINDOW);
        if(k >= w->win_start + w->win_len)
            return NULL;
    }

    return w->win + (k - w->win_start) * w->chans;
}

/* ------------------------------------------------------------ helpers */

static inline void mux_map_channels(const float *in, int in_chans, float *out, int out_chans, float gain)
{
    if(in_chans == 1) {
        for(int c = 0; c < out_chans; c++)
            out[c] += in[0] * gain;
    }
    else if(out_chans == 1) {
        out[0] += 0.5f * (in[0] + in[1]) * gain;
    }
    else {
        out[0] += in[0] * gain;
        out[1] += in[1] * gain;
    }
}

static inline float mux_pcm_at(const uint8_t *p, int bytes)
{
    switch(bytes) {
        case 1:
            return (float)((int)p[0] - 128) / 128.0f;
        case 2:
            return (float)(int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)) / 32768.0f;
        case 3:
            return (float)((int32_t)(((uint32_t)p[0] << 8) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 24)) >> 8) / 8388608.0f;
        case 4:
            return (float)((double)(int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                                             ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24)) / 2147483648.0);
        default:
            return 0.0f;
    }
}

static inline float mux_soft_clip(float x)
{
    float a = fabsf(x);
    float y;

    if(a <= MUX_SOFT_KNEE)
        return x;
    y = MUX_SOFT_KNEE + (1.0f - MUX_SOFT_KNEE) * tanhf((a - MUX_SOFT_KNEE) / (1.0f - MUX_SOFT_KNEE));
    return x < 0.0f ? -y : y;
}

/* the inverse of the /32768 scale used when reading, so audio that is
   only passed through (frames before the switch frame) stays bit exact */
static inline int16_t mux_to_s16(float x)
{
    long v = lrintf(x * 32768.0f);
    if(v > 32767)
        v = 32767;
    else if(v < -32768)
        v = -32768;
    return (int16_t)v;
}

/* the frame rate as num/den, so the audio of every frame is counted in
   integers: 25, 30000/1001, 2997/100, ... */
static void mux_fps_rational(double fps, long long *num, long long *den)
{
    static const long long dens[] = { 1, 1001, 1000, 100, 10 };

    for(size_t i = 0; i < sizeof(dens) / sizeof(dens[0]); i++) {
        double v = fps * (double)dens[i];
        double r = floor(v + 0.5);
        if(r >= 1.0 && fabs(v - r) <= v * 2.0e-7) {
            *num = (long long)r;
            *den = dens[i];
            return;
        }
    }
    *num = llround(fps * 1000000.0);
    *den = 1000000;
}

/* lav_io format of a codec whose frames can be copied: intra-frame codecs
   that lav_open_output_file writes into an AVI */
static char mux_copy_format(const char *fourcc)
{
    static const struct { const char *fourcc; char format; } map[] = {
        { "mjpg", 'a' }, { "jpeg", 'a' }, { "mjpa", 'a' }, { "avrn", 'a' }, { "dmb1", 'a' },
        { "hfyu", 'H' }, { "jpgl", 'l' }, { "mlzo", 'L' }, { "qoiy", 'o' },
        { "vj20", 'v' }, { "vj22", 'V' }, { "iyuv", 'Y' }, { "i420", 'Y' },
        { "yv16", 'P' }, { "dvsd", 'd' },
    };

    if(!fourcc)
        return '\0';
    for(size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if(strncasecmp(fourcc, map[i].fourcc, 4) == 0)
            return map[i].format;
    return '\0';
}

/* every file referenced by the frame list is an AVI of one copyable codec
   and one size */
static int mux_can_copy(editlist *el, char *format, int *width, int *height, char *why, size_t why_len)
{
    int used[MAX_EDIT_LIST_FILES];
    char fmt = '\0';
    int w = 0, h = 0;

    memset(used, 0, sizeof(used));
    for(long n = 0; n < el->video_frames; n++) {
        int f = (int)N_EL_FILE(el->frame_list[n]);
        if(f >= 0 && f < MAX_EDIT_LIST_FILES)
            used[f] = 1;
    }

    for(int f = 0; f < el->num_video_files && f < MAX_EDIT_LIST_FILES; f++) {
        const char *fourcc;
        char this_fmt;

        if(!used[f])
            continue;
        if(el->backend[f] != VJ_EL_BACKEND_LEGACY || !el->lav_fd[f] || lav_filetype(el->lav_fd[f]) != 'a') {
            snprintf(why, why_len, "%s is not an AVI read by lav_io", el->video_file_list[f] ? el->video_file_list[f] : "a file");
            return 0;
        }
        fourcc = lav_video_compressor(el->lav_fd[f]);
        this_fmt = mux_copy_format(fourcc);
        if(this_fmt == '\0') {
            snprintf(why, why_len, "codec %.4s is not copied", fourcc ? fourcc : "?");
            return 0;
        }
        if(fmt == '\0') {
            fmt = this_fmt;
            w = lav_video_width(el->lav_fd[f]);
            h = lav_video_height(el->lav_fd[f]);
        }
        else if(fmt != this_fmt || w != lav_video_width(el->lav_fd[f]) || h != lav_video_height(el->lav_fd[f])) {
            snprintf(why, why_len, "the files differ in codec or size");
            return 0;
        }
    }

    if(fmt == '\0' || w <= 0 || h <= 0) {
        snprintf(why, why_len, "no video file");
        return 0;
    }

    *format = fmt;
    *width = w;
    *height = h;
    return 1;
}

/* compressed frame buffer size of the sample recorder (samplerecord.c) */
static int mux_encoder_max_size(void *encoder, int format, VJFrame *frame)
{
    int len = frame->len;
    int uv_len = frame->uv_len;

    switch(format) {
        case ENCODER_YUV420:
        case ENCODER_YUV420F:
            return 2048 + len + (len / 4) + (len / 4);
        case ENCODER_YUV422:
        case ENCODER_YUV422F:
        case ENCODER_YUV4MPEG:
            return 2048 + len + uv_len + uv_len;
        case ENCODER_LZO:
            return len * 3;
        case ENCODER_QOI:
            return 2048 + len;
        case ENCODER_DVVIDEO:
            return frame->height == 480 ? 120000 : 144000;
        case ENCODER_CUDA_MJPEG_422F:
        case ENCODER_CUDA_MJPEG_422:
        case ENCODER_CUDA_MJPEG_444F:
        case ENCODER_CUDA_MJPEG_444:
            return 2048 + len + len + len;
        default:
            return vj_avcodec_get_buf_size((vj_encoder*)encoder);
    }
}

/* creates a new empty file <dir>/<name>-wav<slot>[-N].avi next to src, or
   in the working directory when that directory is not writable */
static int mux_reserve_output(const char *src, int slot, char *out, size_t out_len)
{
    char dir[PATH_MAX];
    char name[PATH_MAX];
    const char *slash = strrchr(src, '/');
    const char *dirs[2];
    int ndirs = 0;
    char *dot;

    if(slash) {
        size_t dl = (size_t)(slash - src);
        if(dl == 0)
            dl = 1;     /* "/" */
        if(dl >= sizeof(dir))
            return 0;
        memcpy(dir, src, dl);
        dir[dl] = '\0';
        snprintf(name, sizeof(name), "%s", slash + 1);
    }
    else {
        dir[0] = '\0';
        snprintf(name, sizeof(name), "%s", src);
    }

    dot = strrchr(name, '.');
    if(dot && dot != name)
        *dot = '\0';
    if(name[0] == '\0')
        snprintf(name, sizeof(name), "mux");

    dirs[ndirs++] = dir;
    if(dir[0] != '\0')
        dirs[ndirs++] = "";

    for(int d = 0; d < ndirs; d++) {
        const char *sep = (dirs[d][0] == '\0') ? "" : (strcmp(dirs[d], "/") == 0 ? "" : "/");
        for(int i = 1; i < 10000; i++) {
            int fd;
            int len;

            if(i == 1)
                len = snprintf(out, out_len, "%s%s%s-wav%d.avi", dirs[d], sep, name, slot);
            else
                len = snprintf(out, out_len, "%s%s%s-wav%d-%d.avi", dirs[d], sep, name, slot, i);
            if(len < 0 || (size_t)len >= out_len)
                break;

            fd = open(out, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
            if(fd >= 0) {
                close(fd);
                return 1;
            }
            if(errno != EEXIST) {
                veejay_msg(VEEJAY_MSG_DEBUG, "%s cannot create %s: %s", MUX_LOG, out, strerror(errno));
                break;
            }
        }
    }

    out[0] = '\0';
    return 0;
}

/* writes the frames a libavcodec encoder still holds, one chunk each */
static int mux_encoder_flush(void *encoder, lav_file_t *out, long *written, int max_size)
{
    vj_encoder *av = (vj_encoder*)encoder;
    AVPacket *pkt;
    int ok = 1;

    if(!av || !av->context)
        return 1;

    pkt = av_packet_alloc();
    if(!pkt)
        return 0;

    avcodec_send_frame(av->context, NULL);
    while(avcodec_receive_packet(av->context, pkt) == 0) {
        if(pkt->size > 0 && pkt->size <= max_size) {
            if(lav_write_frame(out, pkt->data, pkt->size, 1) < 0) {
                ok = 0;
                av_packet_unref(pkt);
                break;
            }
            (*written)++;
        }
        av_packet_unref(pkt);
    }

    av_packet_free(&pkt);
    return ok;
}

static int mux_cancelled(void)
{
    return atomic_load_int(&mux_cancel);
}

/* ------------------------------------------------------------- worker */

static int mux_run(mux_job_t *job)
{
    mux_wav_t wav;
    editlist *el = NULL;
    lav_file_t *out = NULL;
    void *encoder = NULL;
    uint8_t *vbuf = NULL;
    long vbuf_len = 0;
    uint8_t *planes[4] = { NULL, NULL, NULL, NULL };
    uint8_t *araw = NULL;
    float *mix = NULL;
    int16_t *pcm = NULL;
    char reason[256];
    char lav_format = '\0';
    int copy;
    int width = 0, height = 0;
    int max_size = 0;
    long frames;
    double fps;
    long long fps_num, fps_den;
    int has_orig;
    int orig_bytes = 0;
    long rate;
    int chans;
    int spf_max;
    int orig_spf_max = 0;
    double wav_pos0;
    double step;
    double fc;
    int half;
    int direct;
    long long direct_offset = 0;
    double wav_len_ms;
    long written = 0;
    int ok = 0;

    memset(&wav, 0, sizeof(wav));
    reason[0] = '\0';

    if(!mux_wav_open(&wav, job->wav_path, job->loop, reason, sizeof(reason))) {
        veejay_msg(VEEJAY_MSG_ERROR, "%s WAV slot %d [%s] cannot be muxed: %s",
                   MUX_LOG, job->rq.slot, job->wav_path, reason);
        goto done;
    }

    el = vj_el_clone(job->soft);
    if(!el || !el->frame_list || el->video_frames <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "%s cannot open the video files of sample %d", MUX_LOG, job->rq.sample_id);
        goto done;
    }
    el->no_frame_cache = 1;

    frames = el->video_frames;
    fps = (double)el->video_fps;
    if(fps <= 0.0) {
        veejay_msg(VEEJAY_MSG_ERROR, "%s sample %d has no frame rate", MUX_LOG, job->rq.sample_id);
        goto done;
    }
    mux_fps_rational(fps, &fps_num, &fps_den);

    has_orig = el->has_audio && el->audio_rate > 0 && el->audio_chans > 0 && el->audio_bps > 0;
    if(has_orig) {
        orig_bytes = el->audio_bps / el->audio_chans;
        if(orig_bytes < 1 || orig_bytes > 4 || orig_bytes * el->audio_chans != el->audio_bps)
            has_orig = 0;
    }
    rate = has_orig ? el->audio_rate : job->fallback_rate;
    chans = has_orig ? el->audio_chans : job->fallback_chans;
    if(job->rq.mode == VJ_AUDIO_MUX_MODE_MIX && !has_orig)
        veejay_msg(VEEJAY_MSG_WARNING, "%s sample %d has no audio to mix with; the WAV is written alone",
                   MUX_LOG, job->rq.sample_id);

    /* the WAV must sound somewhere in the clip */
    if(job->rq.keep_frames >= frames) {
        veejay_msg(VEEJAY_MSG_ERROR, "%s all %ld frames lie before the switch frame", MUX_LOG, frames);
        goto done;
    }
    wav_len_ms = (double)wav.total * 1000.0 / (double)wav.info.sample_rate;
    if(!wav.loop) {
        double t0 = job->rq.wav_ms + (double)job->rq.keep_frames * 1000.0 / fps;
        double t1 = job->rq.wav_ms + (double)frames * 1000.0 / fps;
        if(t1 <= 0.0 || t0 >= wav_len_ms) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "%s the clip covers WAV time %.0f..%.0f ms, outside WAV slot %d (%.0f ms, not looping)",
                       MUX_LOG, t0, t1, job->rq.slot, wav_len_ms);
            goto done;
        }
    }

    copy = mux_can_copy(el, &lav_format, &width, &height, reason, sizeof(reason));
    if(!copy) {
        int format = job->rec_format;
        char cformat = (format >= 0) ? vj_avcodec_find_lav(format) : '\0';

        if(cformat == '\0' || cformat == 'S') {
            veejay_msg(VEEJAY_MSG_WARNING, "%s the recorder codec does not write a file to mux; encoding MJPEG", MUX_LOG);
            format = ENCODER_MJPEG;
            cformat = vj_avcodec_find_lav(format);
        }

        veejay_msg(VEEJAY_MSG_INFO, "%s re-encoding the video with %s: %s", MUX_LOG,
                   vj_avcodec_get_encoder_name(format), reason);

        if(job->tmpl.len <= 0 || job->tmpl.width <= 0 || job->tmpl.height <= 0) {
            veejay_msg(VEEJAY_MSG_ERROR, "%s no project frame to encode into", MUX_LOG);
            goto done;
        }
        job->tmpl.fps = (float)fps;
        job->rec_format = format;
        lav_format = cformat;
        width = job->tmpl.width;
        height = job->tmpl.height;

        for(int i = 0; i < 3; i++) {
            planes[i] = (uint8_t*)vj_malloc((size_t)job->tmpl.len);
            if(!planes[i]) {
                veejay_msg(VEEJAY_MSG_ERROR, "%s out of memory", MUX_LOG);
                goto done;
            }
        }
    }

    if(!mux_reserve_output(job->src_file, job->rq.slot, job->out_path, sizeof(job->out_path))) {
        veejay_msg(VEEJAY_MSG_ERROR, "%s cannot create an output file next to %s or in the working directory",
                   MUX_LOG, job->src_file);
        goto done;
    }

    if(!copy) {
        encoder = vj_avcodec_start(&job->tmpl, job->rec_format, job->out_path);
        if(!encoder) {
            veejay_msg(VEEJAY_MSG_ERROR, "%s cannot start the %s encoder", MUX_LOG,
                       vj_avcodec_get_encoder_name(job->rec_format));
            goto done;
        }
        max_size = mux_encoder_max_size(encoder, job->rec_format, &job->tmpl);
    }

    /* enough room for the copied frames and the audio? (an encoded size is
       not known in advance; a write error catches a full disk then) */
    {
        struct statvfs vfs;
        char dir[PATH_MAX];
        char *slash;

        snprintf(dir, sizeof(dir), "%s", job->out_path);
        slash = strrchr(dir, '/');
        if(slash)
            *(slash == dir ? slash + 1 : slash) = '\0';
        else
            snprintf(dir, sizeof(dir), ".");

        if(statvfs(dir, &vfs) == 0) {
            unsigned long long avail = (unsigned long long)vfs.f_bavail * (unsigned long long)vfs.f_frsize;
            unsigned long long need = 65536ULL +
                (unsigned long long)frames * 64ULL +
                (unsigned long long)((double)frames * (double)rate / fps + 1.0) * (unsigned long long)chans * 2ULL;

            if(copy) {
                for(long n = 0; n < frames; n++) {
                    uint64_t e = el->frame_list[n];
                    long sz = lav_frame_size(el->lav_fd[N_EL_FILE(e)], (long)N_EL_FRAME(e));
                    if(sz > 0)
                        need += (unsigned long long)sz;
                }
            }

            if(need > avail) {
                veejay_msg(VEEJAY_MSG_ERROR, "%s not enough disk space for %s: %llu MB needed, %llu MB free",
                           MUX_LOG, job->out_path, need >> 20, avail >> 20);
                goto done;
            }
        }
    }

    out = lav_open_output_file(job->out_path, lav_format, width, height, 0, fps, 16, chans, rate);
    if(!out) {
        veejay_msg(VEEJAY_MSG_ERROR, "%s cannot write %s: %s", MUX_LOG, job->out_path, lav_strerror());
        goto done;
    }

    spf_max = (int)((rate * fps_den) / fps_num) + 2;
    mix = (float*)vj_malloc((size_t)spf_max * (size_t)chans * sizeof(float));
    pcm = (int16_t*)vj_malloc((size_t)spf_max * (size_t)chans * sizeof(int16_t));
    if(has_orig) {
        orig_spf_max = (int)((double)el->audio_rate / fps) + 64;
        araw = (uint8_t*)vj_malloc((size_t)orig_spf_max * (size_t)el->audio_bps);
    }
    if(!mix || !pcm || (has_orig && !araw)) {
        veejay_msg(VEEJAY_MSG_ERROR, "%s out of memory", MUX_LOG);
        goto done;
    }

    /* WAV position of output sample j: wav_pos0 + j * step WAV frames */
    wav_pos0 = job->rq.wav_ms * (double)wav.info.sample_rate / 1000.0;
    step = (double)wav.info.sample_rate / (double)rate;
    direct = (wav.info.sample_rate == rate && fabs(wav_pos0 - floor(wav_pos0 + 0.5)) < 1.0e-6);
    if(direct)
        direct_offset = (long long)floor(wav_pos0 + 0.5);
    fc = MUX_KERNEL_CUTOFF * (step > 1.0 ? 1.0 / step : 1.0);
    half = (int)ceil((double)MUX_KERNEL_ZEROS / fc);
    wav.margin = 2 * half + 8;
    pthread_once(&mux_kernel_once, mux_kernel_init);

    veejay_msg(VEEJAY_MSG_INFO,
               "%s sample %d, %ld frames at %.3f fps: WAV slot %d from %.1f ms (%s%s), %ld Hz %d ch 16-bit, video %s, %s",
               MUX_LOG, job->rq.sample_id, frames, fps, job->rq.slot, job->rq.wav_ms,
               wav.loop ? "looping" : "silence after the end",
               direct ? "" : ", resampled",
               rate, chans, copy ? "copied" : "re-encoded", mux_mode_name(job->rq.mode));
    if(job->rq.keep_frames > 0)
        veejay_msg(VEEJAY_MSG_INFO, "%s the first %ld frames keep their original audio (switch frame)",
                   MUX_LOG, job->rq.keep_frames);

    for(long n = 0; n < frames; n++) {
        long long cum0 = ((long long)n * rate * fps_den) / fps_num;
        long long cum1 = ((long long)(n + 1) * rate * fps_den) / fps_num;
        int ns = (int)(cum1 - cum0);
        int use_wav = (n >= job->rq.keep_frames);
        int use_orig = has_orig && (!use_wav || job->rq.mode == VJ_AUDIO_MUX_MODE_MIX);
        uint64_t entry = el->frame_list[n];

        if(mux_cancelled()) {
            veejay_msg(VEEJAY_MSG_WARNING, "%s cancelled", MUX_LOG);
            goto done;
        }

        /* video */
        if(copy) {
            lav_file_t *in = el->lav_fd[N_EL_FILE(entry)];
            long sz;
            long got;

            lav_lock(in);
            sz = lav_frame_size(in, (long)N_EL_FRAME(entry));
            if(sz > vbuf_len) {
                uint8_t *nb = (uint8_t*)realloc(vbuf, (size_t)sz + 64);
                if(!nb) {
                    lav_unlock(in);
                    veejay_msg(VEEJAY_MSG_ERROR, "%s out of memory", MUX_LOG);
                    goto done;
                }
                vbuf = nb;
                vbuf_len = sz;
            }
            got = -1;
            if(sz > 0 && lav_set_video_position(in, (long)N_EL_FRAME(entry)) >= 0)
                got = lav_read_frame(in, vbuf);
            lav_unlock(in);

            if(got <= 0) {
                veejay_msg(VEEJAY_MSG_ERROR, "%s cannot read frame %ld of sample %d: %s",
                           MUX_LOG, n, job->rq.sample_id, lav_strerror());
                goto done;
            }
            if(lav_write_frame(out, vbuf, got, 1) < 0) {
                veejay_msg(VEEJAY_MSG_ERROR, "%s cannot write frame %ld to %s: %s", MUX_LOG, n, job->out_path,
                           errno == ENOSPC ? "disk full" : lav_strerror());
                goto done;
            }
        }
        else {
            int len;

            if(vj_el_get_video_frame(el, n, planes) < 0) {
                veejay_msg(VEEJAY_MSG_ERROR, "%s cannot decode frame %ld of sample %d", MUX_LOG, n, job->rq.sample_id);
                goto done;
            }
            len = vj_avcodec_encode_frame(encoder, n, job->rec_format, planes,
                                          vj_avcodec_get_buf((vj_encoder*)encoder), max_size, job->pixel_format);
            if(len < 0) {
                veejay_msg(VEEJAY_MSG_ERROR, "%s cannot encode frame %ld", MUX_LOG, n);
                goto done;
            }
            /* 0: a frame threaded encoder holds the frame back; it comes
               out later or at the flush. The audio of a frame does not have
               to follow its video chunk, only the totals must match. */
            if(len > 0) {
                if(lav_write_frame(out, vj_avcodec_get_buf((vj_encoder*)encoder), len, 1) < 0) {
                    veejay_msg(VEEJAY_MSG_ERROR, "%s cannot write frame %ld to %s: %s", MUX_LOG, n, job->out_path,
                               errno == ENOSPC ? "disk full" : lav_strerror());
                    goto done;
                }
                written++;
            }
        }

        /* audio */
        memset(mix, 0, (size_t)ns * (size_t)chans * sizeof(float));

        if(use_orig) {
            int got = vj_el_get_audio_frame(el, (long long)n, araw);
            if(got > orig_spf_max)
                got = orig_spf_max;
            if(got > 0) {
                for(int i = 0; i < ns; i++) {
                    const uint8_t *p = araw + (size_t)(i < got ? i : got - 1) * (size_t)el->audio_bps;
                    for(int c = 0; c < chans; c++)
                        mix[i * chans + c] = mux_pcm_at(p + c * orig_bytes, orig_bytes);
                }
            }
        }

        if(use_wav) {
            float in[VJ_AUDIO_WAV_MAX_CHANNELS];

            for(int i = 0; i < ns; i++) {
                long long j = cum0 + i;

                if(direct) {
                    const int16_t *f = mux_wav_frame(&wav, direct_offset + j);
                    if(!f)
                        continue;
                    for(int c = 0; c < wav.chans; c++)
                        in[c] = (float)f[c] / 32768.0f;
                }
                else {
                    double p = wav_pos0 + (double)j * step;
                    long long base = (long long)floor(p);
                    double frac = p - (double)base;

                    for(int c = 0; c < wav.chans; c++)
                        in[c] = 0.0f;

                    for(int t = -half + 1; t <= half; t++) {
                        const int16_t *f;
                        float wgt = (float)fc * mux_kernel_at(fabs(frac - (double)t) * fc);
                        if(wgt == 0.0f)
                            continue;
                        f = mux_wav_frame(&wav, base + t);
                        if(!f)
                            continue;
                        for(int c = 0; c < wav.chans; c++)
                            in[c] += wgt * (float)f[c] / 32768.0f;
                    }
                }

                mux_map_channels(in, wav.chans, mix + (size_t)i * (size_t)chans, chans, 1.0f);
            }

            if(wav.error) {
                veejay_msg(VEEJAY_MSG_ERROR, "%s cannot read %s", MUX_LOG, job->wav_path);
                goto done;
            }
        }

        if(use_wav && use_orig) {
            for(int i = 0; i < ns * chans; i++)
                pcm[i] = mux_to_s16(mux_soft_clip(mix[i]));
        }
        else {
            for(int i = 0; i < ns * chans; i++)
                pcm[i] = mux_to_s16(mix[i]);
        }

        if(ns > 0 && lav_write_audio(out, (uint8_t*)pcm, ns) < 0) {
            veejay_msg(VEEJAY_MSG_ERROR, "%s cannot write audio of frame %ld to %s: %s", MUX_LOG, n, job->out_path,
                       errno == ENOSPC ? "disk full" : lav_strerror());
            goto done;
        }

        atomic_store_int(&mux_progress, (int)(((long long)(n + 1) * 100LL) / (long long)frames));
    }

    if(!copy && written < frames) {
        if(!mux_encoder_flush(encoder, out, &written, max_size)) {
            veejay_msg(VEEJAY_MSG_ERROR, "%s cannot write the last frames to %s: %s", MUX_LOG, job->out_path,
                       errno == ENOSPC ? "disk full" : lav_strerror());
            goto done;
        }
    }
    if(!copy && written != frames) {
        veejay_msg(VEEJAY_MSG_ERROR, "%s the encoder returned %ld of %ld frames", MUX_LOG, written, frames);
        goto done;
    }

    {
        lav_file_t *f = out;
        out = NULL;
        if(lav_close(f) != 0) {
            veejay_msg(VEEJAY_MSG_ERROR, "%s cannot finish %s: %s", MUX_LOG, job->out_path,
                       errno == ENOSPC ? "disk full" : lav_strerror());
            goto done;
        }
    }

    veejay_msg(VEEJAY_MSG_INFO, "%s wrote %s: %ld frames, %lld audio samples",
               MUX_LOG, job->out_path, frames, ((long long)frames * rate * fps_den) / fps_num);
    ok = 1;

done:
    if(out)
        lav_close(out);
    if(encoder)
        vj_avcodec_stop(encoder, job->rec_format);
    if(!ok && job->out_path[0]) {
        if(unlink(job->out_path) == 0)
            veejay_msg(VEEJAY_MSG_DEBUG, "%s removed %s", MUX_LOG, job->out_path);
    }
    for(int i = 0; i < 3; i++)
        free(planes[i]);
    free(vbuf);
    free(araw);
    free(mix);
    free(pcm);
    if(el)
        vj_el_free(el);
    mux_wav_close(&wav);
    return ok;
}

static void *mux_worker(void *arg)
{
    mux_job_t *job = (mux_job_t*)arg;

#ifdef __linux__
    /* this thread only: the mux must never compete with playback */
    if(setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), MUX_WORKER_NICE) != 0)
        veejay_msg(VEEJAY_MSG_DEBUG, "%s cannot lower worker priority: %s", MUX_LOG, strerror(errno));
#endif

    job->ok = mux_run(job);
    atomic_store_int(&mux_finished, 1);
    return NULL;
}

/* ------------------------------------------------------ control side */

static void mux_job_free(mux_job_t *job)
{
    if(!job)
        return;
    if(job->soft)
        vj_el_free(job->soft);
    free(job);
}

/* names and frames start..end of el, sharing nothing that deleting the
   sample frees: the worker opens its own handles from the names */
static editlist *mux_soft_clone_range(editlist *el, long start, long end)
{
    editlist *soft;
    long count = end - start + 1;

    if(count <= 0 || !el->frame_list)
        return NULL;

    soft = vj_el_soft_clone(el);
    if(!soft)
        return NULL;

    if(soft->frame_list)
        free(soft->frame_list);

    soft->frame_list = (uint64_t*)vj_malloc((size_t)count * sizeof(uint64_t));
    if(!soft->frame_list) {
        vj_el_free(soft);
        return NULL;
    }

    veejay_memcpy(soft->frame_list, el->frame_list + start, (size_t)count * sizeof(uint64_t));
    soft->video_frames = count;
    soft->total_frames = (uint64_t)(count - 1);
    return soft;
}

static int mux_busy(void)
{
    return mux_job != NULL;
}

/* derive: wav_ms and keep_frames come from the sample's anchor pair */
static int mux_begin(veejay_t *info, mux_request_t *rq, int derive)
{
    video_playback_setup *settings = info->settings;
    vj_audio_sync_wav_profile_t *profile;
    editlist *el;
    mux_job_t *job;
    long start, end;
    int source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int bound = 0;
    int smode = SAMPLE_AUDIO_SYNC_OFF;
    long video_anchor = 0;
    long wav_anchor_ms = 0;
    int delta = 0;
    int confidence = 0;
    int have_route;
    char msg[512];

    if(rq->sample_id <= 0 || !sample_exists(rq->sample_id)) {
        if(rq->sample_id > 0 && vj_tag_exists(rq->sample_id))
            snprintf(msg, sizeof(msg), "sample %d does not exist (a stream has that id; streams cannot be muxed)", rq->sample_id);
        else
            snprintf(msg, sizeof(msg), "sample %d does not exist", rq->sample_id);
        mux_fail(msg);
        return 0;
    }

    el = sample_get_editlist(rq->sample_id);
    if(!el || el->is_empty || !el->has_video || el->num_video_files <= 0 || !el->frame_list || el->video_frames <= 0) {
        snprintf(msg, sizeof(msg), "sample %d is not file based", rq->sample_id);
        mux_fail(msg);
        return 0;
    }

    start = sample_get_startFrame(rq->sample_id);
    end = sample_get_endFrame(rq->sample_id);
    if(start < 0)
        start = 0;
    if(end > el->video_frames - 1)
        end = el->video_frames - 1;
    if(end < start) {
        snprintf(msg, sizeof(msg), "sample %d has no frames", rq->sample_id);
        mux_fail(msg);
        return 0;
    }

    have_route = sample_get_audio_sync_profile(rq->sample_id, &source, &bound, &smode,
                                               &video_anchor, &wav_anchor_ms, &delta, &confidence);

    if(rq->slot == 0) {
        if(!have_route || bound <= 0) {
            snprintf(msg, sizeof(msg), "sample %d is not bound to a WAV slot", rq->sample_id);
            mux_fail(msg);
            return 0;
        }
        rq->slot = bound;
    }
    if(rq->slot < 1 || rq->slot > VJ_AUDIO_SYNC_WAV_PROFILES) {
        snprintf(msg, sizeof(msg), "WAV slot %d does not exist (1..%d)", rq->slot, VJ_AUDIO_SYNC_WAV_PROFILES);
        mux_fail(msg);
        return 0;
    }

    profile = &settings->audio_sync_wav_profiles[rq->slot - 1];
    if(!profile->used || profile->path[0] == '\0') {
        snprintf(msg, sizeof(msg), "WAV slot %d is empty", rq->slot);
        mux_fail(msg);
        return 0;
    }

    if(derive) {
        double fps = (double)el->video_fps;

        if(!have_route || fps <= 0.0) {
            snprintf(msg, sizeof(msg), "sample %d has no anchor pair to derive the WAV time from", rq->sample_id);
            mux_fail(msg);
            return 0;
        }

        /* as the engine arms the WAV (veejay_audio_sync_sample_start_ms),
           without rounding to whole milliseconds */
        rq->wav_ms = (double)wav_anchor_ms + (double)(start - video_anchor) * 1000.0 / fps;
        if(smode == SAMPLE_AUDIO_SYNC_TRACK_ALIGN && confidence > 0)
            rq->wav_ms -= (double)delta * 1000.0 / fps;
        rq->keep_frames = (video_anchor > start) ? (video_anchor - start) : 0;

        if(rq->keep_frames > end - start) {
            snprintf(msg, sizeof(msg), "the switch frame %ld of sample %d lies after its end frame %ld",
                     video_anchor, rq->sample_id, end);
            mux_fail(msg);
            return 0;
        }
    }

    job = (mux_job_t*)vj_calloc(sizeof(mux_job_t));
    if(!job) {
        mux_fail("out of memory");
        return 0;
    }

    job->rq = *rq;
    job->soft = mux_soft_clone_range(el, start, end);
    if(!job->soft) {
        mux_job_free(job);
        mux_fail("out of memory");
        return 0;
    }

    {
        int f = (int)N_EL_FILE(job->soft->frame_list[0]);
        const char *src = (f >= 0 && f < MAX_EDIT_LIST_FILES) ? el->video_file_list[f] : NULL;
        snprintf(job->src_file, sizeof(job->src_file), "%s", src ? src : "sample");
    }
    snprintf(job->wav_path, sizeof(job->wav_path), "%s", profile->path);
    job->loop = profile->loop;
    job->rec_format = vj_event_get_video_format();
    job->pixel_format = info->pixel_format;
    if(info->effect_frame1)
        job->tmpl = *info->effect_frame1;
    job->fallback_rate = 0;
#ifdef HAVE_JACK
    job->fallback_rate = vj_jack_get_rate();
#endif
    if(job->fallback_rate <= 0)
        job->fallback_rate = MUX_DEFAULT_RATE;
    job->fallback_chans = MUX_DEFAULT_CHANS;

    atomic_store_int(&mux_cancel, 0);
    atomic_store_int(&mux_finished, 0);
    atomic_store_int(&mux_progress, 0);

    if(pthread_create(&mux_thread, NULL, mux_worker, job) != 0) {
        mux_job_free(job);
        atomic_store_int(&mux_progress, -1);
        mux_fail("cannot start the worker thread");
        return 0;
    }
    mux_job = job;

    veejay_msg(VEEJAY_MSG_INFO, "%s %s mux of sample %d (frames %ld..%ld) with WAV slot %d [%s] from %.1f ms, %s",
               MUX_LOG, rq->automatic ? "automatic" : "started", rq->sample_id, start, end,
               rq->slot, job->wav_path, rq->wav_ms, mux_mode_name(rq->mode));
    return 1;
}

int vj_audio_mux_start(veejay_t *info, int sample_id, int slot, int wav_ms_at_start, int mode)
{
    mux_request_t rq;

    if(mux_busy()) {
        veejay_msg(VEEJAY_MSG_WARNING, "%s a mux of sample %d is running; start again when it has finished",
                   MUX_LOG, mux_job->rq.sample_id);
        return 0;
    }

    if(mode != VJ_AUDIO_MUX_MODE_REPLACE && mode != VJ_AUDIO_MUX_MODE_MIX) {
        veejay_msg(VEEJAY_MSG_ERROR, "%s mode %d is not 0 (replace) or 1 (mix)", MUX_LOG, mode);
        return 0;
    }

    if(sample_id == 0) {
        if(!info->uc || info->uc->playback_mode != VJ_PLAYBACK_MODE_SAMPLE) {
            mux_fail("the current source is not a sample; streams cannot be muxed");
            return 0;
        }
        sample_id = info->uc->sample_id;
    }

    memset(&rq, 0, sizeof(rq));
    rq.sample_id = sample_id;
    rq.slot = slot;
    rq.wav_ms = (double)wav_ms_at_start;
    rq.keep_frames = 0;
    rq.mode = mode;
    rq.automatic = 0;

    return mux_begin(info, &rq, wav_ms_at_start == -1);
}

void vj_audio_mux_poll(veejay_t *info)
{
    if(mux_job && atomic_load_int(&mux_finished)) {
        mux_job_t *job = mux_job;

        pthread_join(mux_thread, NULL);
        mux_job = NULL;
        atomic_store_int(&mux_finished, 0);

        if(job->ok) {
            int id = veejay_edit_addmovie_sample(info, job->out_path, 0);
            if(id > 0) {
                atomic_store_int(&mux_result, id);
                veejay_msg(VEEJAY_MSG_INFO, "%s added %s as new sample %d", MUX_LOG, job->out_path, id);
            }
            else {
                atomic_store_int(&mux_result, -1);
                veejay_msg(VEEJAY_MSG_ERROR, "%s unable to add %s as a sample", MUX_LOG, job->out_path);
            }
        }
        else {
            atomic_store_int(&mux_result, -1);
            veejay_msg(VEEJAY_MSG_ERROR, "%s mux of sample %d with WAV slot %d failed",
                       MUX_LOG, job->rq.sample_id, job->rq.slot);
        }

        atomic_store_int(&mux_progress, -1);
        mux_job_free(job);
    }

    if(!mux_job && mux_queue_len > 0) {
        mux_request_t rq = mux_queue[0];

        mux_queue_len--;
        memmove(mux_queue, mux_queue + 1, (size_t)mux_queue_len * sizeof(mux_request_t));
        mux_begin(info, &rq, 0);
    }
}

void vj_audio_mux_set_auto(int on)
{
    atomic_store_int(&mux_auto, on ? 1 : 0);
    if(!on)
        mux_cap.active = 0;
    veejay_msg(VEEJAY_MSG_INFO, "%s automatic mux of recordings with their WAV %s",
               MUX_LOG, on ? "enabled" : "disabled");
}

int vj_audio_mux_get_auto(void)
{
    return atomic_load_int(&mux_auto);
}

char *vj_audio_mux_status(char *ptr)
{
    ptr = vj_sprintf(ptr, atomic_load_int(&mux_auto));
    ptr = vj_sprintf(ptr, atomic_load_int(&mux_progress));
    ptr = vj_sprintf(ptr, atomic_load_int(&mux_result));
    return ptr;
}

/* frame of the picture the recorder writes now */
static long long mux_recorded_frame(veejay_t *info, int sample_id)
{
    if(info->recording &&
       atomic_load_int(&info->recording->video.valid) &&
       atomic_load_int(&info->recording->video.sample_id) == sample_id)
        return atomic_load_long_long(&info->recording->video.source_frame);
    return atomic_load_long_long(&info->settings->current_frame_num);
}

static void mux_capture_audible(veejay_t *info, int sample_id)
{
#ifdef HAVE_JACK
    video_playback_setup *settings = info->settings;
    int ms = vj_audio_sync_wav_audible_ms(&settings->audio_sync, 250);

    if(ms < 0 ||
       settings->audio_sync_sample_bound_id != sample_id ||
       settings->audio_sync_sample_bound_source != SAMPLE_AUDIO_SYNC_SOURCE_WAV ||
       settings->audio_sync_sample_bound_profile != mux_cap.slot)
        return;

    mux_cap.audible = 1;
    mux_cap.audible_ms = ms;
    mux_cap.audible_expected_ms = mux_cap.wav_ms +
        (double)(mux_recorded_frame(info, sample_id) - mux_cap.first_frame) * 1000.0 / mux_cap.fps;
#else
    (void)info;
    (void)sample_id;
#endif
}

/*
 * The WAV time of the first recorded frame comes from the sample's anchor
 * pair at the frame the recorder writes first, with the Track Align
 * correction where the engine applies it: the same mapping the engine arms
 * the WAV from when the recorder rewinds the sample, so it is the position
 * that plays with that frame, free of the output latency and block size
 * that the audible position (vj_audio_sync_wav_audible_ms) carries. The
 * audible position is still read, to require that the route was heard and
 * to log how far the playing WAV was from the anchors.
 */
static void mux_capture_first(veejay_t *info, int sample_id)
{
    int source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    int profile = 0;
    int smode = SAMPLE_AUDIO_SYNC_OFF;
    long video_anchor = 0;
    long wav_anchor_ms = 0;
    int delta = 0;
    int confidence = 0;
    editlist *el;
    long long frame;
    double fps;

    mux_cap.active = 0;

    if(!sample_get_audio_sync_profile(sample_id, &source, &profile, &smode, &video_anchor,
                                      &wav_anchor_ms, &delta, &confidence) ||
       source != SAMPLE_AUDIO_SYNC_SOURCE_WAV || smode == SAMPLE_AUDIO_SYNC_OFF ||
       profile < 1 || profile > VJ_AUDIO_SYNC_WAV_PROFILES)
        return;

    el = sample_get_editlist(sample_id);
    fps = (el && el->video_fps > 0.0f) ? (double)el->video_fps : 0.0;
    if(fps <= 0.0)
        return;

    frame = mux_recorded_frame(info, sample_id);

    mux_cap.sample_id = sample_id;
    mux_cap.slot = profile;
    mux_cap.fps = fps;
    mux_cap.first_frame = frame;
    mux_cap.wav_ms = (double)wav_anchor_ms + (double)(frame - (long long)video_anchor) * 1000.0 / fps;
    if(smode == SAMPLE_AUDIO_SYNC_TRACK_ALIGN && confidence > 0)
        mux_cap.wav_ms -= (double)delta * 1000.0 / fps;
    mux_cap.keep_frames = (frame < (long long)video_anchor) ? (long)((long long)video_anchor - frame) : 0;
    mux_cap.audible = 0;
    mux_cap.audible_ms = -1;
    mux_cap.written = 0;
    mux_cap.active = 1;
}

void vj_audio_mux_record_frame(veejay_t *info, int sample_id)
{
    long long seq;

    if(!atomic_load_int(&mux_auto) || !info || sample_id <= 0)
        return;

    /* a sequence recording mixes samples: not muxed */
    if(info->seq && info->seq->active && info->seq->rec_id > 0) {
        mux_cap.active = 0;
        return;
    }

    seq = info->recording ? atomic_load_long_long(&info->recording->video.display_seq) : 0;

    /* A new file has nothing written yet. A frame threaded encoder (MJPEG)
       holds the first frames back and writes them later, so the file
       starts with the frame passed at the first call: capture only then,
       not again while the count stays 0. A gap in the presented frames
       means a new recording after one that wrote nothing. */
    if(sample_get_encoded_frames(sample_id) == 0) {
        if(!(mux_cap.active && mux_cap.sample_id == sample_id && !mux_cap.written &&
             seq - mux_cap.last_seq >= 0 && seq - mux_cap.last_seq <= 2))
            mux_capture_first(info, sample_id);
    }
    else if(mux_cap.active && mux_cap.sample_id == sample_id) {
        mux_cap.written = 1;
    }
    mux_cap.last_seq = seq;

    if(mux_cap.active && mux_cap.sample_id == sample_id && !mux_cap.audible)
        mux_capture_audible(info, sample_id);
}

void vj_audio_mux_record_committed(veejay_t *info, int sample_id, int new_sample_id)
{
    mux_request_t rq;

    (void)info;

    if(!mux_cap.active || mux_cap.sample_id != sample_id)
        return;
    mux_cap.active = 0;

    if(!atomic_load_int(&mux_auto))
        return;

    if(!mux_cap.audible) {
        veejay_msg(VEEJAY_MSG_INFO, "%s recording of sample %d not muxed: its WAV route was not audible",
                   MUX_LOG, sample_id);
        return;
    }
    if(new_sample_id <= 0) {
        veejay_msg(VEEJAY_MSG_WARNING, "%s recording of sample %d not muxed: it was not added as a sample",
                   MUX_LOG, sample_id);
        return;
    }
    if(mux_queue_len >= MUX_QUEUE_MAX) {
        mux_fail("too many recordings wait to be muxed; this one is skipped");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "%s recording of sample %d (new sample %d) starts at frame %lld, WAV %.1f ms by the anchor pair; "
               "when first heard the WAV played %+.1f ms from that mapping",
               MUX_LOG, sample_id, new_sample_id, mux_cap.first_frame, mux_cap.wav_ms,
               (double)mux_cap.audible_ms - mux_cap.audible_expected_ms);

    memset(&rq, 0, sizeof(rq));
    rq.sample_id = new_sample_id;
    rq.slot = mux_cap.slot;
    rq.wav_ms = mux_cap.wav_ms;
    rq.keep_frames = mux_cap.keep_frames;
    rq.mode = VJ_AUDIO_MUX_MODE_REPLACE;
    rq.automatic = 1;
    mux_queue[mux_queue_len++] = rq;
}

void vj_audio_mux_shutdown(void)
{
    mux_queue_len = 0;
    mux_cap.active = 0;

    if(mux_job) {
        atomic_store_int(&mux_cancel, 1);
        pthread_join(mux_thread, NULL);
        mux_job_free(mux_job);
        mux_job = NULL;
    }
    atomic_store_int(&mux_progress, -1);
}
