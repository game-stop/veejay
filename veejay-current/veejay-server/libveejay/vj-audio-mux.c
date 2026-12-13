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
#include <libveejay/vj-perform.h>
#include <libveejay/vj-audio-sync.h>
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

/* a map entry: the source frame, and the flag that the WAV re-seats there */
#define MUX_MAP_FRAME     0x0fffffff
#define MUX_MAP_LATE      0x30000000
#define MUX_MAP_LATE_SHIFT 28
#define MUX_MAP_LATE_MAX  3
#define MUX_MAP_SEAT      0x40000000

/* a map entry is MUX_MAP_INTS ints: the source frame word above, the
   transport word (speed, frame repeat, the route's audio sync mode, 0 when
   no route played or VJ_WAV_TRANSPORT_OTHER_SOURCE, and 12 bits of the
   Track Align reset counter), the runtime rate as float bits; a re-seat
   the audio thread served since the frame before: the audio block it
   started (low 31 bits; MUX_MAP_NO_SEAT none, MUX_MAP_ARMED where the route
   was armed instead) and the WAV ms it seated; and the transport word and
   rate the audio thread shaped its blocks with, from the block they changed
   at (MUX_MAP_NO_SEAT: unchanged since the frame before; the first frame
   holds the ones in force when the recording began) */
#define MUX_MAP_INTS 8
#define MUX_MAP_NO_SEAT  (-1)
#define MUX_MAP_ARMED    (-2)
#define MUX_BLOCK_MASK   0x7fffffffLL
/* a re-seat placed by its audio block lies at most this many frames from
   the frame that recorded it, else it is placed at that frame */
#define MUX_SEAT_BLOCK_RANGE 50
#define MUX_XPORT(speed, sfd, smode, reset) \
    ((unsigned int)(((speed) + 128) & 0xff) | ((unsigned int)((sfd) & 0xff) << 8) | \
     ((unsigned int)((smode) & 0xf) << 16) | ((unsigned int)((reset) & 0xfff) << 20))
#define MUX_XPORT_SPEED(x) ((int)((x) & 0xff) - 128)
#define MUX_XPORT_SFD(x)   ((int)(((x) >> 8) & 0xff))
#define MUX_XPORT_MODE(x)  ((int)(((x) >> 16) & 0xf))
#define MUX_XPORT_RESET(x) ((int)(((x) >> 20) & 0xfff))

/* the engine's re-seat seam (VJ_AUDIO_SYNC_SEAM_MS, sync_seam_frames) */
#define MUX_SEAM_MS       8
#define MUX_SEAM_MIN      16
#define MUX_SEAM_MAX      512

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
    /* a recording: per output frame MUX_MAP_INTS ints, the source frame
       it showed (with MUX_MAP_SEAT where the engine re-seated the WAV) and
       the transport the audio thread shaped the route's WAV with, and the
       anchor pair to place each run of the WAV by (owned by the request,
       then the job) */
    int *map;
    long map_len;
    long video_anchor;
    long wav_anchor_ms;
    long corr_ms;           /* Track Align correction in force, ms */
    double map_fps;
    void *seed;             /* the playing transport state when the recording
                               began (vj_perform_wav_seed_*) */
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

/* a re-seat at the audio block the engine served it: the output frame
   that block is and the WAV frame; or a change of the transport inputs
   there (word, rate) */
typedef struct
{
    long n;
    double pos;
    unsigned int word;
    float rate;
} mux_lseat_t;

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
    int *map;               /* per recorded frame, see mux_request_t */
    long map_len;
    long map_cap;
    long video_anchor;
    long wav_anchor_ms;
    long corr_ms;
    void *seed;             /* see mux_request_t */
    int last_reseat;        /* re-seat and arm counters at the last frame */
    int last_arm;
    int last_seat_seq;      /* the audio thread's re-seat (vj_perform_wav_last_seat) */
    int last_xport_seq;     /* and its transport inputs (vj_perform_wav_last_xport) */
    long long last_tick;    /* cursor moves at the last frame */
} mux_cap;

/* recorded frames captured so far, read by the audio thread when it takes
   the transport state (vj_audio_mux_captured_frames) */
static volatile long mux_cap_frames = 0;

static void mux_cap_drop_seed(void)
{
    vj_perform_wav_seed_free(mux_cap.seed);
    mux_cap.seed = NULL;
}

static void mux_cap_drop_map(void);

long vj_audio_mux_captured_frames(void)
{
    return atomic_load_long(&mux_cap_frames);
}

/* the engine's re-seat and arm counters, read on the producer thread just
   before it reads the frame it renders (vj_audio_mux_note_transport) */
static int mux_note_reseat = 0;
static int mux_note_arm = 0;

/* every move of the transport cursor, and the frame and move a loop edge
   landed on (vj_audio_mux_note_advance, on the thread that advances the
   transport), with their values when the producer read the frame */
static volatile long long mux_adv_tick = 0;
static volatile long long mux_edge_tick = 0;
static volatile long long mux_edge_frame = -1;
static long long mux_note_tick = 0;
static long long mux_note_edge_tick = 0;
static long long mux_note_edge_frame = -1;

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

/* the WAV reader for the engine's reverse transport, which reads the WAV
   itself (vj_perform.c): the same reader as the mux's */
void *vj_audio_mux_wav_reader_open(const char *path, int loop)
{
    char reason[256];
    mux_wav_t *w = (mux_wav_t*)calloc(1, sizeof(mux_wav_t));

    if(!w)
        return NULL;
    if(!mux_wav_open(w, path, loop, reason, sizeof(reason))) {
        veejay_msg(VEEJAY_MSG_WARNING, "%s cannot read %s backwards: %s", MUX_LOG, path, reason);
        free(w);
        return NULL;
    }
    /* read backwards: a window ends a little past the frame it is read for */
    w->margin = MUX_WAV_WINDOW - 8192;
    return w;
}

void vj_audio_mux_wav_reader_close(void *reader)
{
    mux_wav_t *w = (mux_wav_t*)reader;

    if(!w)
        return;
    mux_wav_close(w);
    free(w);
}

int vj_audio_mux_wav_reader_format(void *reader, int *rate, int *chans)
{
    mux_wav_t *w = (mux_wav_t*)reader;

    if(!w || w->error)
        return 0;
    *rate = w->info.sample_rate;
    *chans = w->chans;
    return 1;
}

const int16_t *vj_audio_mux_wav_reader_frame(void *reader, long long k)
{
    return mux_wav_frame((mux_wav_t*)reader, k);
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
    uint8_t *buf = vj_avcodec_get_buf((vj_encoder*)encoder);
    int len;

    while((len = vj_avcodec_encode_drain(encoder, buf, max_size)) > 0) {
        if(lav_write_frame(out, buf, len, 1) < 0)
            return 0;
        (*written)++;
    }
    return 1;
}

/* ------------------------------------------------------- WAV runs */

/* a run of the WAV: output sample j plays WAV frame pos + (j - j0) * step */
typedef struct
{
    double pos;
    long long j0;
    int direct;             /* same rate, whole frame: copied, not resampled */
    long long offset;       /* WAV frame of output sample j is offset + j */
} mux_seat_t;

static void mux_seat_set(mux_seat_t *s, double pos, long long j0, int same_rate)
{
    s->pos = pos;
    s->j0 = j0;
    s->direct = same_rate && fabs(pos - floor(pos + 0.5)) < 1.0e-6;
    s->offset = s->direct ? (long long)floor(pos + 0.5) - j0 : 0;
}

/* WAV frame of output sample j in the run, in the WAV's channels: with
   the windowed sinc, or (linear) as the engine's monitor renderer
   interpolates the WAV it plays (vj_audio_sync_lerp_s16) */
static void mux_seat_render(mux_wav_t *w, const mux_seat_t *s, long long j,
                            double step, int half, double fc, int linear, float *in)
{
    for(int c = 0; c < w->chans; c++)
        in[c] = 0.0f;

    if(s->direct) {
        const int16_t *f = mux_wav_frame(w, s->offset + j);
        if(f) {
            for(int c = 0; c < w->chans; c++)
                in[c] = (float)f[c] / 32768.0f;
        }
        return;
    }

    if(linear) {
        const double p = s->pos + (double)(j - s->j0) * step;
        const long long base = (long long)floor(p);
        const double frac = p - (double)base;
        const int16_t *f = mux_wav_frame(w, base);
        int a[VJ_AUDIO_WAV_MAX_CHANNELS];

        if(!f)
            return;
        /* the next frame may slide the window under f */
        for(int c = 0; c < w->chans; c++)
            a[c] = f[c];
        f = mux_wav_frame(w, base + 1);
        for(int c = 0; c < w->chans; c++)
            in[c] = (float)vj_audio_sync_lerp_s16(a[c], f ? f[c] : a[c], frac) / 32768.0f;
        return;
    }

    {
        const double p = s->pos + (double)(j - s->j0) * step;
        const long long base = (long long)floor(p);
        const double frac = p - (double)base;

        for(int t = -half + 1; t <= half; t++) {
            const int16_t *f;
            float wgt = (float)fc * mux_kernel_at(fabs(frac - (double)t) * fc);
            if(wgt == 0.0f)
                continue;
            f = mux_wav_frame(w, base + t);
            if(!f)
                continue;
            for(int c = 0; c < w->chans; c++)
                in[c] += wgt * (float)f[c] / 32768.0f;
        }
    }
}

/* WAV time of source frame f by the anchor pair, in whole milliseconds as
   the engine seats the WAV (veejay_audio_sync_sample_start_ms) */
static long mux_map_ms(const mux_request_t *rq, long long f)
{
    const double d = (double)(f - (long long)rq->video_anchor);
    long ms = rq->wav_anchor_ms + (long)((d * 1000.0 / rq->map_fps) + (d >= 0.0 ? 0.5 : -0.5));

    ms -= rq->corr_ms;
    return ms < 0 ? 0 : ms;
}

/* source frame of output frame n, and whether the WAV re-seats there; past
   the map the last run goes on. A re-seat whose landing frame was not
   presented carries the landing frame and how many cursor moves later the
   frame was rendered (late) */
static long long mux_map_frame_late(const mux_request_t *rq, long n, int *seat, int *late)
{
    *late = 0;
    if(n < rq->map_len) {
        const int e = rq->map[MUX_MAP_INTS * n];
        *seat = (e & MUX_MAP_SEAT) ? 1 : 0;
        if(*seat)
            *late = (e & MUX_MAP_LATE) >> MUX_MAP_LATE_SHIFT;
        return (long long)(e & MUX_MAP_FRAME);
    }
    *seat = 0;
    return (long long)(rq->map[MUX_MAP_INTS * (rq->map_len - 1)] & MUX_MAP_FRAME) + (n - rq->map_len + 1);
}

/* the transport word and runtime rate of output frame n (past the map:
   the last one) */
static unsigned int mux_map_xport(const mux_request_t *rq, long n, double *rate)
{
    float r;

    if(n >= rq->map_len)
        n = rq->map_len - 1;
    memcpy(&r, &rq->map[MUX_MAP_INTS * n + 2], sizeof(r));
    *rate = (double)r;
    return (unsigned int)rq->map[MUX_MAP_INTS * n + 1];
}

static long long mux_map_frame(const mux_request_t *rq, long n, int *seat)
{
    int late;
    return mux_map_frame_late(rq, n, seat, &late);
}

/* the output frame of an audio block: the frame the transport state was
   taken at plus the blocks since; a block that lies further than
   MUX_SEAT_BLOCK_RANGE frames from frame n that recorded it is placed at n */
/* the modes whose stage reshapes the stream with the transport, where the
   block a re-seat lands in decides what is heard */
static int mux_xport_shapes(unsigned int x)
{
    const int mode = MUX_XPORT_MODE(x);
    return mode == VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY || mode == VJ_AUDIO_SYNC_MODE_TRACK_ALIGN;
}

static long mux_block_delta(int block, long long b0)
{
    long long d = ((long long)block - (b0 & MUX_BLOCK_MASK)) & MUX_BLOCK_MASK;

    if(d > (MUX_BLOCK_MASK >> 1))
        d -= MUX_BLOCK_MASK + 1;
    return (long)d;
}

static long mux_block_frame(int block, long long b0, long seed_frame, long n)
{
    const long t = seed_frame + mux_block_delta(block, b0);

    if(t > n + MUX_SEAT_BLOCK_RANGE || t < n - MUX_SEAT_BLOCK_RANGE)
        return n;
    return t;
}

/* Which audio block went with which recorded frame is known from one
   moment, the block the transport state was taken at, and that pairing is
   off by a block as often as the audio thread runs a block ahead or behind.
   The engine re-seats at the first block after the loop edge: where most
   re-seats land the same number of frames (at most 2) away from the
   recorded frame that showed the edge, that is the pairing. Returns the
   frames to move the blocks by. */
static long mux_block_pairing(const mux_request_t *rq, long long b0, long seed_frame, long frames)
{
    long votes[5] = { 0, 0, 0, 0, 0 };
    long nv = 0;
    long edge = -1;
    long best = 2;

    for(long n = 0; n < rq->map_len; n++) {
        const int *m = rq->map + (size_t)MUX_MAP_INTS * (size_t)n;
        int seat = 0;
        int late = 0;

        mux_map_frame_late(rq, n, &seat, &late);
        if(seat && m[3] != MUX_MAP_ARMED)
            edge = n;
        if(m[3] >= 0 && edge >= 0 && n - edge <= 3) {
            double r;
            const long t = seed_frame + mux_block_delta(m[3], b0);
            const long k = edge - t;
            if(t > seed_frame && k >= -2 && k <= 2 && mux_xport_shapes(mux_map_xport(rq, edge, &r))) {
                votes[k + 2]++;
                nv++;
            }
            edge = -1;
        }
    }
    for(int i = 0; i < 5; i++)
        if(votes[i] > votes[best])
            best = i;
    if(nv == 0 || votes[best] * 2 <= nv)
        return 0;
    if(seed_frame + (best - 2) < 0 || seed_frame + (best - 2) >= frames)
        return 0;
    return best - 2;
}

/* in block order, stable: as they were served */
static void mux_lseat_sort(mux_lseat_t *v, long n)
{
    for(long a = 1; a < n; a++) {
        mux_lseat_t x = v[a];
        long b = a - 1;
        while(b >= 0 && v[b].n > x.n) {
            v[b + 1] = v[b];
            b--;
        }
        v[b + 1] = x;
    }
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
    mux_seat_t seat;
    float *seam = NULL;
    int seam_len = 0;
    int seam_frames;
    long long seam_j0 = 0;
    int prev_wav = 0;
    long seats = 0;
    long lates = 0;
    void *xsim = NULL;      /* the engine's transport stage, offline */
    long seed_frame = 0;    /* the first frame it renders */
    /* a recording's route played the WAV through the engine's monitor
       renderer: resample it as that does */
    const int linear = (job->rq.map != NULL);
    int by_block = 0;       /* re-seats go where the audio thread served them */
    double seed_pos = -1.0; /* the WAV frame the stream was at in that block */
    mux_lseat_t *lseats = NULL;
    long nlseats = 0;
    long li = 0;
    long bseats = 0;
    unsigned int *xword = NULL;     /* the inputs of each frame's block */
    float *xrate = NULL;
    float *wbuf = NULL;
    int16_t *fresh16 = NULL;
    int16_t *shaped16 = NULL;
    long shaped = 0;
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
    if(job->rq.map) {
        long audible = 0;
        for(long n = 0; n < frames; n++) {
            int seat_flag;
            if(mux_map_frame(&job->rq, n, &seat_flag) >= (long long)job->rq.video_anchor)
                audible++;
        }
        if(audible == 0) {
            veejay_msg(VEEJAY_MSG_ERROR, "%s all %ld frames showed source frames before the switch frame",
                       MUX_LOG, frames);
            goto done;
        }
    }
    else if(job->rq.keep_frames >= frames) {
        veejay_msg(VEEJAY_MSG_ERROR, "%s all %ld frames lie before the switch frame", MUX_LOG, frames);
        goto done;
    }
    wav_len_ms = (double)wav.total * 1000.0 / (double)wav.info.sample_rate;
    if(!wav.loop && !job->rq.map) {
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
    seam = (float*)vj_malloc((size_t)MUX_SEAM_MAX * (size_t)chans * sizeof(float));
    if(job->rq.map && chans <= 2) {
        /* a route plays the WAV through the transport stage of the audio
           thread, which shapes the 1x stream with speed and frame repeat
           in some modes: run the same stage on the 1x stream rebuilt here */
        wbuf = (float*)vj_malloc((size_t)spf_max * (size_t)chans * sizeof(float));
        fresh16 = (int16_t*)vj_malloc((size_t)spf_max * (size_t)chans * sizeof(int16_t));
        shaped16 = (int16_t*)vj_malloc((size_t)spf_max * (size_t)chans * sizeof(int16_t));
        int seeded = 0;
        int cut = 0;
        double lag = 0.0;
        long first_wav = -1;

        for(long n = 0; n < job->rq.map_len && first_wav < 0; n++) {
            int seat_flag = 0;
            if(mux_map_frame(&job->rq, n, &seat_flag) >= (long long)job->rq.video_anchor)
                first_wav = n;
        }
        /* the state was taken at the audio block of a recorded frame: frames
           before it keep their recorded audio. A state taken after the WAV
           was heard is not used. */
        seed_frame = vj_perform_wav_seed_frame(job->rq.seed);
        if(seed_frame < 0 || seed_frame >= frames || (first_wav >= 0 && seed_frame > first_wav + 2))
            seed_frame = -1;
        xsim = vj_perform_wav_transport_new((int)rate, chans, chans * 2, fps,
                                            seed_frame >= 0 ? job->rq.seed : NULL, &seeded, &lag, &cut,
                                            job->wav_path, job->loop);
        if(xsim && seeded == 1)
            veejay_msg(VEEJAY_MSG_INFO, "%s the transport continues as it played from frame %ld: its cursor %.2f s "
                       "behind the newest audio%s", MUX_LOG, seed_frame, lag,
                       cut ? ", the oldest history it reads was gone" : "");
        else if(xsim && job->rq.seed)
            veejay_msg(VEEJAY_MSG_INFO, "%s the transport starts afresh: its state as it played %s", MUX_LOG,
                       seed_frame < 0 ? "was not taken in time" :
                       seeded == -1 ? "was at the JACK rate, not at the rate of the recording's audio" :
                       "read history that was cleared or overwritten since");
        if(seeded != 1)
            seed_frame = 0;
        if(!wbuf || !fresh16 || !shaped16 || !xsim) {
            veejay_msg(VEEJAY_MSG_ERROR, "%s out of memory", MUX_LOG);
            goto done;
        }
        /* The stage reads the 1x stream at its own rate, so where in that
           stream the WAV re-seated decides what it plays from then on. The
           audio thread serves a re-seat at its next block, which is not
           always the block of the recorded frame that showed the edge:
           continue the stream from where it was in the block the state was
           taken at, and re-seat it at the blocks the audio thread did. */
        if(seeded == 1) {
            long long b0 = 0;
            if(vj_perform_wav_seed_block(job->rq.seed, &b0, &seed_pos) && seed_pos >= 0.0) {
                mux_lseat_t *ch = (mux_lseat_t*)vj_malloc((size_t)(job->rq.map_len + 1) * sizeof(mux_lseat_t));
                long nch = 0;
                lseats = (mux_lseat_t*)vj_malloc((size_t)(job->rq.map_len + 1) * sizeof(mux_lseat_t));
                xword = (unsigned int*)vj_malloc((size_t)frames * sizeof(unsigned int));
                xrate = (float*)vj_malloc((size_t)frames * sizeof(float));
                if(!ch || !lseats || !xword || !xrate) {
                    free(ch);
                    veejay_msg(VEEJAY_MSG_ERROR, "%s out of memory", MUX_LOG);
                    goto done;
                }
                by_block = 1;
                {
                    const long k = mux_block_pairing(&job->rq, b0, seed_frame, frames);
                    if(k != 0)
                        veejay_msg(VEEJAY_MSG_INFO, "%s the audio blocks go %ld frame%s %s than the state was taken at: "
                                   "there the engine's re-seats meet the loop edges", MUX_LOG, labs(k),
                                   labs(k) == 1 ? "" : "s", k > 0 ? "later" : "earlier");
                    seed_frame += k;
                }
                for(long n = 0; n < job->rq.map_len; n++) {
                    const int *m = job->rq.map + (size_t)MUX_MAP_INTS * (size_t)n;
                    long t;
                    if(m[3] >= 0) {
                        t = mux_block_frame(m[3], b0, seed_frame, n);
                        /* served in the block the state was taken at, or before */
                        if(t > seed_frame) {
                            lseats[nlseats].n = t;
                            lseats[nlseats].pos = (double)m[4] * (double)wav.info.sample_rate / 1000.0;
                            nlseats++;
                        }
                    }
                    if(m[5] >= 0) {
                        /* the first frame holds the inputs in force before */
                        t = mux_block_frame(m[5], b0, seed_frame, n);
                        ch[nch].n = t;
                        ch[nch].word = (unsigned int)m[6];
                        memcpy(&ch[nch].rate, &m[7], sizeof(float));
                        nch++;
                    }
                }
                mux_lseat_sort(lseats, nlseats);
                mux_lseat_sort(ch, nch);
                /* each frame from the state's on: the inputs of its block,
                   the frame's own until a block's are known */
                for(long n = 0, k = 0, have = 0; n < frames; n++) {
                    double r = 1.0;
                    xword[n] = mux_map_xport(&job->rq, n, &r);
                    xrate[n] = (float)r;
                    for(; k < nch && ch[k].n <= n; k++)
                        have = 1;
                    if(have && n >= seed_frame) {
                        xword[n] = ch[k - 1].word;
                        xrate[n] = ch[k - 1].rate;
                    }
                }
                free(ch);
            }
        }
    }
    if(has_orig) {
        orig_spf_max = (int)((double)el->audio_rate / fps) + 64;
        araw = (uint8_t*)vj_malloc((size_t)orig_spf_max * (size_t)el->audio_bps);
    }
    if(!mix || !pcm || !seam || (has_orig && !araw)) {
        veejay_msg(VEEJAY_MSG_ERROR, "%s out of memory", MUX_LOG);
        goto done;
    }

    /* WAV position of output sample j: wav_pos0 + j * step WAV frames; a
       recording re-seats it where the engine did */
    wav_pos0 = job->rq.wav_ms * (double)wav.info.sample_rate / 1000.0;
    step = (double)wav.info.sample_rate / (double)rate;
    mux_seat_set(&seat, wav_pos0, 0, wav.info.sample_rate == rate);
    seam_frames = (int)(((long long)rate * MUX_SEAM_MS) / 1000LL);
    if(seam_frames < MUX_SEAM_MIN)
        seam_frames = MUX_SEAM_MIN;
    if(seam_frames > MUX_SEAM_MAX)
        seam_frames = MUX_SEAM_MAX;
    fc = MUX_KERNEL_CUTOFF * (step > 1.0 ? 1.0 / step : 1.0);
    half = (int)ceil((double)MUX_KERNEL_ZEROS / fc);
    wav.margin = 2 * half + 8;
    pthread_once(&mux_kernel_once, mux_kernel_init);

    veejay_msg(VEEJAY_MSG_INFO,
               "%s sample %d, %ld frames at %.3f fps: WAV slot %d from %.1f ms (%s%s), %ld Hz %d ch 16-bit, video %s, %s",
               MUX_LOG, job->rq.sample_id, frames, fps, job->rq.slot, job->rq.wav_ms,
               wav.loop ? "looping" : "silence after the end",
               wav.info.sample_rate == rate ? "" : ", resampled",
               rate, chans, copy ? "copied" : "re-encoded", mux_mode_name(job->rq.mode));
    if(job->rq.map)
        veejay_msg(VEEJAY_MSG_INFO, "%s the WAV follows the %ld recorded source frames: switch frame %ld at %ld ms",
                   MUX_LOG, job->rq.map_len, job->rq.video_anchor, job->rq.wav_anchor_ms - job->rq.corr_ms);
    else if(job->rq.keep_frames > 0)
        veejay_msg(VEEJAY_MSG_INFO, "%s the first %ld frames keep their original audio (switch frame)",
                   MUX_LOG, job->rq.keep_frames);

    for(long n = 0; n < frames; n++) {
        long long cum0 = ((long long)n * rate * fps_den) / fps_num;
        long long cum1 = ((long long)(n + 1) * rate * fps_den) / fps_num;
        int ns = (int)(cum1 - cum0);
        int use_wav;
        int use_orig;
        uint64_t entry = el->frame_list[n];

        if(job->rq.map) {
            /* as the engine plays the route: the frames before the switch
               frame keep their audio; the WAV starts at the frame that
               reaches it and re-seats where the transport jumped, the old
               run fading out while the new one fades in */
            int seat_flag = 0;
            int late = 0;
            int seam_ok = 1;
            double pos = -1.0;
            long long src = mux_map_frame_late(&job->rq, n, &seat_flag, &late);

            use_wav = (src >= (long long)job->rq.video_anchor);
            /* where the stage reshapes the stream a re-seat is placed by
               block, only an arm stays at its frame */
            if(by_block && seat_flag && mux_xport_shapes(xword[n]) &&
               !(n < job->rq.map_len && job->rq.map[MUX_MAP_INTS * n + 3] == MUX_MAP_ARMED))
                seat_flag = 0;
            if(use_wav && (!prev_wav || seat_flag)) {
                /* a landing frame rendered late: the WAV was seated at it
                   that many frames before this one */
                pos = ((double)mux_map_ms(&job->rq, src) + (double)late * 1000.0 / job->rq.map_fps) *
                      (double)wav.info.sample_rate / 1000.0;
                if(late > 0)
                    lates++;
            }
            if(by_block && mux_xport_shapes(xword[n])) {
                if(n == seed_frame && use_wav) {
                    pos = seed_pos;
                    seam_ok = 0;
                }
            }
            if(by_block) {
                for(; li < nlseats && lseats[li].n <= n; li++) {
                    if(lseats[li].n == n && use_wav && mux_xport_shapes(xword[n])) {
                        pos = lseats[li].pos;
                        seam_ok = 1;
                        bseats++;
                    }
                }
            }
            if(pos >= 0.0) {
                seam_len = 0;
                if(prev_wav && seam_ok) {
                    float in[VJ_AUDIO_WAV_MAX_CHANNELS];
                    for(int i = 0; i < seam_frames; i++) {
                        float *o = seam + (size_t)i * (size_t)chans;
                        for(int c = 0; c < chans; c++)
                            o[c] = 0.0f;
                        mux_seat_render(&wav, &seat, cum0 + i, step, half, fc, linear, in);
                        mux_map_channels(in, wav.chans, o, chans, 1.0f);
                    }
                    seam_len = seam_frames;
                    seam_j0 = cum0;
                }
                mux_seat_set(&seat, pos, cum0, wav.info.sample_rate == rate);
                seats++;
            }
            if(!use_wav)
                seam_len = 0;
            prev_wav = use_wav;
        }
        else {
            use_wav = (n >= job->rq.keep_frames);
        }
        /* frames before the transport state was taken keep their audio */
        if(xsim && n < seed_frame)
            use_wav = 0;
        use_orig = has_orig && (!use_wav || job->rq.mode == VJ_AUDIO_MUX_MODE_MIX);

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
               out later or at the flush, each frame a chunk of its own. The
               audio of a frame does not have to follow its video chunk, only
               the totals must match. */
            while(len > 0) {
                if(lav_write_frame(out, vj_avcodec_get_buf((vj_encoder*)encoder), len, 1) < 0) {
                    veejay_msg(VEEJAY_MSG_ERROR, "%s cannot write frame %ld to %s: %s", MUX_LOG, n, job->out_path,
                               errno == ENOSPC ? "disk full" : lav_strerror());
                    goto done;
                }
                written++;
                len = vj_avcodec_encode_pending(encoder, vj_avcodec_get_buf((vj_encoder*)encoder), max_size);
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

        /* with the transport stage every frame passes it, as the route's
           stream passes it live, silent before the WAV is heard */
        if(use_wav || (xsim && n >= seed_frame)) {
            float in[VJ_AUDIO_WAV_MAX_CHANNELS];
            float wv[VJ_AUDIO_WAV_MAX_CHANNELS];
            float *acc = xsim ? wbuf : mix;

            if(xsim)
                memset(wbuf, 0, (size_t)ns * (size_t)chans * sizeof(float));

            for(int i = 0; i < ns && use_wav; i++) {
                const long long j = cum0 + i;
                const long long k = j - seam_j0;

                for(int c = 0; c < chans; c++)
                    wv[c] = 0.0f;
                mux_seat_render(&wav, &seat, j, step, half, fc, linear, in);
                mux_map_channels(in, wav.chans, wv, chans, 1.0f);

                /* the engine's seam: raised cosine gains that sum to one */
                if(seam_len > 0 && k >= 0 && k < seam_len) {
                    const double t = ((double)k + 0.5) / (double)seam_len;
                    const float gin = (float)(0.5 - 0.5 * cos(t * M_PI));
                    const float *o = seam + (size_t)k * (size_t)chans;
                    for(int c = 0; c < chans; c++)
                        wv[c] = wv[c] * gin + o[c] * (1.0f - gin);
                }

                for(int c = 0; c < chans; c++)
                    acc[(size_t)i * (size_t)chans + c] += wv[c];
            }

            if(wav.error) {
                veejay_msg(VEEJAY_MSG_ERROR, "%s cannot read %s", MUX_LOG, job->wav_path);
                goto done;
            }

            if(xsim && ns > 0) {
                double xr = 1.0;
                const unsigned int x = by_block ? xword[n] : mux_map_xport(&job->rq, n, &xr);
                const int speed = MUX_XPORT_SPEED(x);
                const int sfd = MUX_XPORT_SFD(x);
                int seat_flag = 0;
                const long long fr = mux_map_frame(&job->rq, n + 1, &seat_flag);
                /* reverse reads the WAV from the frame of the block, as live
                   does: the audio thread renders the block of a recorded frame
                   when the engine is at the next frame */
                const long wav_ms = (fr >= (long long)job->rq.video_anchor) ? mux_map_ms(&job->rq, fr) : -1;
                int stage;

                for(int i = 0; i < ns * chans; i++)
                    fresh16[i] = mux_to_s16(wbuf[i]);

                /* the stream passes the stage as it does live; where the
                   stage returns it unchanged the float samples are kept */
                stage = vj_perform_wav_transport_block(xsim, (uint8_t*)shaped16, (const uint8_t*)fresh16, ns,
                                                       chans * 2, MUX_XPORT_MODE(x), MUX_XPORT_RESET(x),
                                                       speed, sfd, by_block ? (double)xrate[n] : xr,
                                                       (int)rate, wav_ms) > 0 &&
                        memcmp(shaped16, fresh16, (size_t)ns * (size_t)chans * sizeof(int16_t)) != 0;

                if(use_wav) {
                    if(stage) {
                        for(int i = 0; i < ns * chans; i++)
                            mix[i] += (float)shaped16[i] / 32768.0f;
                        shaped++;
                    }
                    else {
                        for(int i = 0; i < ns * chans; i++)
                            mix[i] += wbuf[i];
                    }
                }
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
    if(job->rq.map)
        veejay_msg(VEEJAY_MSG_INFO, "%s the WAV was placed %ld times (%ld at a landing frame that was not presented, "
                   "%ld at the audio block the engine re-seated it); %ld frames shaped with the transport",
                   MUX_LOG, seats, lates, bseats, shaped);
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
    free(seam);
    free(wbuf);
    free(fresh16);
    free(shaped16);
    free(lseats);
    free(xword);
    free(xrate);
    if(xsim)
        vj_perform_wav_transport_free(xsim);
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
    free(job->rq.map);
    vj_perform_wav_seed_free(job->rq.seed);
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
static int mux_begin_job(veejay_t *info, mux_request_t *rq, int derive)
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
    rq->map = NULL;
    rq->seed = NULL;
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

/* takes the map of rq: the job frees it, or it is freed here */
static int mux_begin(veejay_t *info, mux_request_t *rq, int derive)
{
    int ok = mux_begin_job(info, rq, derive);

    free(rq->map);
    rq->map = NULL;
    vj_perform_wav_seed_free(rq->seed);
    rq->seed = NULL;
    return ok;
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
    if(!on) {
        mux_cap.active = 0;
        mux_cap_drop_map();
    }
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
    mux_cap_drop_seed();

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
    mux_cap.video_anchor = video_anchor;
    mux_cap.wav_anchor_ms = wav_anchor_ms;
    mux_cap.corr_ms = 0;
    if(smode == SAMPLE_AUDIO_SYNC_TRACK_ALIGN && confidence > 0 && delta != 0)
        mux_cap.corr_ms = (long)(((double)delta * 1000.0 / fps) + (delta >= 0 ? 0.5 : -0.5));
    mux_cap.wav_ms = (double)wav_anchor_ms + (double)(frame - (long long)video_anchor) * 1000.0 / fps;
    if(smode == SAMPLE_AUDIO_SYNC_TRACK_ALIGN && confidence > 0)
        mux_cap.wav_ms -= (double)delta * 1000.0 / fps;
    mux_cap.keep_frames = (frame < (long long)video_anchor) ? (long)((long long)video_anchor - frame) : 0;
    mux_cap.audible = 0;
    mux_cap.audible_ms = -1;
    mux_cap.written = 0;
    mux_cap.map_len = 0;
    mux_cap.last_reseat = mux_note_reseat;
    mux_cap.last_arm = mux_note_arm;
    mux_cap.last_tick = mux_note_tick;

    /* the audio thread takes its transport state at its next block; the
       re-seats it serves from then on go into the map */
    mux_cap_drop_seed();
    atomic_store_long(&mux_cap_frames, 0);
    {
        long long block;
        int ms;
        mux_cap.last_seat_seq = vj_perform_wav_last_seat(&block, &ms);
    }
    if(el->has_audio && el->audio_chans > 0 && el->audio_chans <= 2) {
        mux_cap.seed = vj_perform_wav_seed_new(el->audio_chans);
        vj_perform_wav_seed_request(mux_cap.seed);
    }
    mux_cap.active = 1;
}

/* the inputs the audio thread shapes a WAV route's stream with
   (vj_perform_queue_audio_chunk_ext): speed, frame repeat, runtime rate and
   the engine's sync mode while it plays a WAV */
static unsigned int mux_xport_pack(int speed, int sfd, int smode, int reset)
{
    if(speed < -127)
        speed = -127;
    else if(speed > 127)
        speed = 127;
    if(sfd < 1)
        sfd = 1;
    else if(sfd > 255)
        sfd = 255;
    if(smode < 0 || smode > 0xf)
        smode = 0;
    return MUX_XPORT(speed, sfd, smode, reset);
}

static unsigned int mux_capture_xport(veejay_t *info, float *rate_out)
{
    int speed = 1;
    int sfd = 1;
    double rate = 1.0;
    int smode = 0;
    int reset = 0;

    vj_perform_audio_transport_inputs(info, &speed, &sfd, &rate);
#ifdef HAVE_JACK
    if(vj_audio_sync_is_enabled(&info->settings->audio_sync)) {
        smode = atomic_load_int(&info->settings->audio_sync.mode);
        reset = atomic_load_int(&info->settings->audio_sync.reset_seq);
        if(atomic_load_int(&info->settings->audio_sync.source) != VJ_AUDIO_SYNC_SOURCE_WAV_FILE)
            smode = VJ_WAV_TRANSPORT_OTHER_SOURCE;
    }
#endif
    *rate_out = (float)rate;
    return mux_xport_pack(speed, sfd, smode, reset);
}

/* the source frame this recorded frame showed; the WAV re-seats there when
   the engine's re-seat or arm counter moved since the frame before */
static void mux_capture_map(veejay_t *info, int sample_id)
{
    long long frame = mux_recorded_frame(info, sample_id);
    int entry;

    if(mux_cap.map_len >= mux_cap.map_cap) {
        long ncap = mux_cap.map_cap > 0 ? mux_cap.map_cap * 2 : 4096;
        int *nm = (int*)realloc(mux_cap.map, (size_t)ncap * MUX_MAP_INTS * sizeof(int));
        if(!nm) {
            veejay_msg(VEEJAY_MSG_ERROR, "%s out of memory; the recording of sample %d will not be muxed",
                       MUX_LOG, sample_id);
            mux_cap.active = 0;
            return;
        }
        mux_cap.map = nm;
        mux_cap.map_cap = ncap;
    }

    if(frame < 0)
        frame = 0;
    if(frame > MUX_MAP_FRAME)
        frame = MUX_MAP_FRAME;
    entry = (int)frame;
    {
        long long block;
        int ms;
        const int seq = vj_perform_wav_last_seat(&block, &ms);
        int *m = mux_cap.map + (size_t)MUX_MAP_INTS * (size_t)mux_cap.map_len;

        m[3] = MUX_MAP_NO_SEAT;
        m[4] = 0;
        if(seq != mux_cap.last_seat_seq) {
            m[3] = (int)(block & MUX_BLOCK_MASK);
            m[4] = ms < 0 ? 0 : ms;
            mux_cap.last_seat_seq = seq;
        }
        else if(mux_cap.map_len > 0 && mux_note_arm != mux_cap.last_arm) {
            m[3] = MUX_MAP_ARMED;
        }
    }
    {
        long long block;
        int speed, sfd, smode, reset;
        float rate;
        const int seq = vj_perform_wav_last_xport(&block, &speed, &sfd, &smode, &reset, &rate);
        int *m = mux_cap.map + (size_t)MUX_MAP_INTS * (size_t)mux_cap.map_len;

        m[5] = MUX_MAP_NO_SEAT;
        m[6] = 0;
        m[7] = 0;
        if(mux_cap.map_len == 0 || seq != mux_cap.last_xport_seq) {
            m[5] = (int)(block & MUX_BLOCK_MASK);
            m[6] = (int)mux_xport_pack(speed, sfd, smode, reset);
            memcpy(&m[7], &rate, sizeof(rate));
            mux_cap.last_xport_seq = seq;
        }
    }
    if(mux_cap.map_len > 0 &&
       (mux_note_reseat != mux_cap.last_reseat || mux_note_arm != mux_cap.last_arm)) {
        /* A loop edge since the last frame whose landing frame this render
           did not show: the producer read the cursor one or more moves
           after it landed. Seat at the landing frame, that many frames
           back, when the cursor can have got here from it. */
        const long long late = mux_note_tick - mux_note_edge_tick;
        const long long dist = frame > mux_note_edge_frame ? frame - mux_note_edge_frame
                                                            : mux_note_edge_frame - frame;
        int speed = 1;
        if(info->recording && atomic_load_int(&info->recording->video.valid))
            speed = abs(atomic_load_int(&info->recording->video.playback_speed));
        if(speed < 1)
            speed = 1;

        entry |= MUX_MAP_SEAT;
        if(mux_note_edge_frame >= 0 && mux_note_edge_frame <= MUX_MAP_FRAME &&
           mux_note_edge_tick > mux_cap.last_tick &&
           late >= 1 && late <= MUX_MAP_LATE_MAX &&
           dist >= 1 && dist <= late * speed)
            entry = (int)mux_note_edge_frame | MUX_MAP_SEAT | (int)(late << MUX_MAP_LATE_SHIFT);
    }
    mux_cap.last_reseat = mux_note_reseat;
    mux_cap.last_arm = mux_note_arm;
    mux_cap.last_tick = mux_note_tick;
    {
        float rate = 1.0f;
        int *m = mux_cap.map + (size_t)MUX_MAP_INTS * (size_t)mux_cap.map_len;
        m[0] = entry;
        m[1] = (int)mux_capture_xport(info, &rate);
        memcpy(&m[2], &rate, sizeof(rate));
    }
    mux_cap.map_len++;
    atomic_store_long(&mux_cap_frames, mux_cap.map_len);
}

void vj_audio_mux_note_transport(veejay_t *info)
{
#ifdef HAVE_JACK
    if(!atomic_load_int(&mux_auto) || !info || !info->settings)
        return;
    mux_note_reseat = atomic_load_int(&info->settings->audio_wav_reseat_seq);
    mux_note_arm = atomic_load_int(&info->settings->audio_wav_arm_seq);
    mux_note_tick = atomic_load_long_long(&mux_adv_tick);
    mux_note_edge_tick = atomic_load_long_long(&mux_edge_tick);
    mux_note_edge_frame = atomic_load_long_long(&mux_edge_frame);
#else
    (void)info;
#endif
}

/* vj_audio_mux_note_transport with the counters as they were right after
   the cursor move the producer presents (the sample clock) */
void vj_audio_mux_note_transport_at(veejay_t *info, int reseat, int arm,
                                    long long tick, long long edge_tick, long long edge_frame)
{
#ifdef HAVE_JACK
    if(!atomic_load_int(&mux_auto) || !info)
        return;
    mux_note_reseat = reseat;
    mux_note_arm = arm;
    mux_note_tick = tick;
    mux_note_edge_tick = edge_tick;
    mux_note_edge_frame = edge_frame;
#else
    (void)info;
    (void)reseat;
    (void)arm;
    (void)tick;
    (void)edge_tick;
    (void)edge_frame;
#endif
}

/* the counters vj_audio_mux_note_advance keeps */
void vj_audio_mux_advance_state(long long *tick, long long *edge_tick, long long *edge_frame)
{
    *tick = atomic_load_long_long(&mux_adv_tick);
    *edge_tick = atomic_load_long_long(&mux_edge_tick);
    *edge_frame = atomic_load_long_long(&mux_edge_frame);
}

void vj_audio_mux_note_advance(long long frame, int edge)
{
    if(!atomic_load_int(&mux_auto))
        return;
    if(edge) {
        atomic_store_long_long(&mux_edge_frame, frame);
        atomic_store_long_long(&mux_edge_tick, atomic_load_long_long(&mux_adv_tick) + 1);
    }
    atomic_add_fetch_old_long_long(&mux_adv_tick, 1);
}

void vj_audio_mux_record_frame(veejay_t *info, int sample_id)
{
    long long seq;

    if(!atomic_load_int(&mux_auto) || !info || sample_id <= 0)
        return;

    /* a sequence recording mixes samples: not muxed */
    if(info->seq && info->seq->active && info->seq->rec_id > 0) {
        mux_cap.active = 0;
        mux_cap_drop_seed();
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

    if(mux_cap.active && mux_cap.sample_id == sample_id)
        mux_capture_map(info, sample_id);

    if(mux_cap.active && mux_cap.sample_id == sample_id && !mux_cap.audible)
        mux_capture_audible(info, sample_id);
}

/* is new_sample_id the sample made of the file the recorder of sample_id
   finished? (the commit may return the id of a stream, which can also be
   that of an unrelated sample) */
static int mux_committed_is_sample(int sample_id, int new_sample_id)
{
    char path[PATH_MAX];
    editlist *el;
    struct stat a, b;

    if(new_sample_id <= 0 || !sample_exists(new_sample_id))
        return 0;
    if(sample_get_encoded_file(sample_id, path) <= 0)
        return 0;

    el = sample_get_editlist(new_sample_id);
    if(!el || el->num_video_files <= 0 || !el->video_file_list[0])
        return 0;
    if(strcmp(el->video_file_list[0], path) == 0)
        return 1;
    return stat(path, &a) == 0 && stat(el->video_file_list[0], &b) == 0 &&
           a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

static void mux_cap_drop_map(void)
{
    free(mux_cap.map);
    mux_cap.map = NULL;
    mux_cap.map_len = 0;
    mux_cap.map_cap = 0;
    mux_cap_drop_seed();
}

void vj_audio_mux_record_committed(veejay_t *info, int sample_id, int new_sample_id)
{
    mux_request_t rq;

    if(!mux_cap.active || mux_cap.sample_id != sample_id)
        return;
    mux_cap.active = 0;

    if(!atomic_load_int(&mux_auto)) {
        mux_cap_drop_map();
        return;
    }

    if(!mux_cap.audible) {
        veejay_msg(VEEJAY_MSG_INFO, "%s recording of sample %d not muxed: its WAV route was not audible",
                   MUX_LOG, sample_id);
        mux_cap_drop_map();
        return;
    }
    {
        const int df = vj_event_get_video_format();
        if(df == ENCODER_YUV4MPEG || df == ENCODER_YUV4MPEG420) {
            veejay_msg(VEEJAY_MSG_INFO, "%s recording of sample %d not muxed: a YUV4MPEG recording becomes a stream",
                       MUX_LOG, sample_id);
            mux_cap_drop_map();
            return;
        }
    }
    if(!mux_committed_is_sample(sample_id, new_sample_id)) {
        veejay_msg(VEEJAY_MSG_WARNING, "%s recording of sample %d not muxed: it was not added as a sample",
                   MUX_LOG, sample_id);
        mux_cap_drop_map();
        return;
    }
    if(mux_queue_len >= MUX_QUEUE_MAX) {
        mux_fail("too many recordings wait to be muxed; this one is skipped");
        mux_cap_drop_map();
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
    if(mux_cap.map_len > 0) {
        rq.map = mux_cap.map;
        rq.map_len = mux_cap.map_len;
        rq.video_anchor = mux_cap.video_anchor;
        rq.wav_anchor_ms = mux_cap.wav_anchor_ms;
        rq.corr_ms = mux_cap.corr_ms;
        rq.map_fps = mux_cap.fps;
        mux_cap.map = NULL;
        if(mux_cap.seed && vj_perform_wav_seed_withdraw(mux_cap.seed)) {
            /* a cursor that runs backwards reads history from before the
               recording, as far back as the recording is long; the mux
               worker copies it */
            for(long n = 0; n < rq.map_len; n++) {
                if(MUX_XPORT_SPEED((unsigned int)rq.map[MUX_MAP_INTS * n + 1]) < 0) {
                    vj_perform_wav_seed_reach_back(mux_cap.seed, (double)rq.map_len / mux_cap.fps + 2.0);
                    break;
                }
            }
            rq.seed = mux_cap.seed;
            mux_cap.seed = NULL;
        }
    }
    mux_cap_drop_map();
    mux_queue[mux_queue_len++] = rq;

}

void vj_audio_mux_shutdown(void)
{
    for(int i = 0; i < mux_queue_len; i++) {
        free(mux_queue[i].map);
        vj_perform_wav_seed_free(mux_queue[i].seed);
    }
    mux_queue_len = 0;
    mux_cap.active = 0;
    mux_cap_drop_map();

    if(mux_job) {
        atomic_store_int(&mux_cancel, 1);
        pthread_join(mux_thread, NULL);
        mux_job_free(mux_job);
        mux_job = NULL;
    }
    atomic_store_int(&mux_progress, -1);
}
