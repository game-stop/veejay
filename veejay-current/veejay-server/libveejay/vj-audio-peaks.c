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
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#endif
#include <veejaycore/defs.h>
#include <veejaycore/vjmem.h>
#include <veejaycore/vj-msg.h>
#include <libel/vj-el.h>
#include <libveejay/vj-audio-wav.h>
#include <libveejay/vj-audio-peaks.h>

#define PEAKS_KIND_SLOT            0
#define PEAKS_KIND_SAMPLE          1

#define PEAKS_WAV_BUCKET_MS        5
#define PEAKS_SAMPLE_SUBBUCKETS    8
#define PEAKS_MAX_SAMPLE_ENTRIES   32
#define PEAKS_WAV_CHUNK_FRAMES     32768
#define PEAKS_WORKER_NICE          10
#define PEAKS_WAV_RECHECK_MS       1000

#define PEAKS_STATE_NONE           0
#define PEAKS_STATE_PENDING        1
#define PEAKS_STATE_READY          2
#define PEAKS_STATE_ERROR          3

typedef struct peaks_entry
{
    int kind;
    int key;
    int state;
    int generation;
    unsigned int token;            /* changes when the entry is reset: a scan
                                      started for an older token is discarded */
    unsigned long long last_used;

    /* WAV slot identity and geometry; the geometry is set by the worker */
    char *path;
    long long checked_ms;          /* last stat of the file */
    int rate;
    int frames_per_bucket;
    long long length_ms;

    /* sample identity */
    const void *el;
    const void *frame_list;
    long el_frames;
    long long range_start;
    long long range_end;

    long long nbuckets;
    int16_t *mm;                   /* min, max per bucket */

    struct peaks_entry *next;
} peaks_entry_t;

typedef struct peaks_job
{
    int kind;
    int key;
    unsigned int token;
    char *path;                    /* WAV slot */
    editlist *soft;                /* sample: names + frame range, no handles of its own */
    struct peaks_job *next;
} peaks_job_t;

static pthread_mutex_t peaks_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  peaks_cond  = PTHREAD_COND_INITIALIZER;
static pthread_t       peaks_thread;
static int             peaks_thread_started = 0;
static int             peaks_stop = 0;
static peaks_entry_t  *peaks_entries = NULL;
static peaks_job_t    *peaks_jobs = NULL;
static unsigned long long peaks_clock = 0;
static unsigned int    peaks_token_seq = 0;

/* ------------------------------------------------------------------ */

static uint32_t peaks_fnv(uint32_t h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t*)data;
    for(size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 16777619U;
    }
    return h;
}

static int peaks_fnv_finish(uint32_t h)
{
    int g = (int)(h & 0x7fffffffU);
    return g == 0 ? 1 : g;
}

int vj_audio_peaks_wav_generation(const char *path)
{
    struct stat st;
    uint32_t h = 2166136261U;
    long long size;
    long long mtime_ns;

    if(!path || !path[0] || stat(path, &st) != 0)
        return 0;

    size = (long long)st.st_size;
    mtime_ns = (long long)st.st_mtim.tv_sec * 1000000000LL + (long long)st.st_mtim.tv_nsec;

    h = peaks_fnv(h, path, strlen(path));
    h = peaks_fnv(h, &size, sizeof(size));
    h = peaks_fnv(h, &mtime_ns, sizeof(mtime_ns));
    return peaks_fnv_finish(h);
}

static int peaks_sample_generation(editlist *el, long long start, long long end)
{
    uint32_t h = 2166136261U;
    long long hdr[6];

    hdr[0] = start;
    hdr[1] = end;
    hdr[2] = (long long)el->audio_rate;
    hdr[3] = (long long)el->audio_chans;
    hdr[4] = (long long)el->audio_bits;
    hdr[5] = (long long)(el->video_fps * 1000.0f);
    h = peaks_fnv(h, hdr, sizeof(hdr));

    for(long i = 0; i < el->num_video_files && i < MAX_EDIT_LIST_FILES; i++) {
        if(el->video_file_list[i])
            h = peaks_fnv(h, el->video_file_list[i], strlen(el->video_file_list[i]) + 1);
    }

    if(el->frame_list && end >= start)
        h = peaks_fnv(h, el->frame_list + start, (size_t)(end - start + 1) * sizeof(uint64_t));

    return peaks_fnv_finish(h);
}

/* ------------------------------------------------------------------ */
/* entries and jobs, peaks_mutex held */

static peaks_entry_t *peaks_find(int kind, int key)
{
    for(peaks_entry_t *e = peaks_entries; e; e = e->next) {
        if(e->kind == kind && e->key == key)
            return e;
    }
    return NULL;
}

static void peaks_job_free(peaks_job_t *job)
{
    if(!job)
        return;
    if(job->path)
        free(job->path);
    if(job->soft)
        vj_el_free(job->soft);
    free(job);
}

static void peaks_cancel_jobs(int kind, int key)
{
    peaks_job_t **pp = &peaks_jobs;

    while(*pp) {
        peaks_job_t *job = *pp;
        if(job->kind == kind && job->key == key) {
            *pp = job->next;
            peaks_job_free(job);
            continue;
        }
        pp = &job->next;
    }
}

static void peaks_entry_reset(peaks_entry_t *e)
{
    if(e->mm)
        free(e->mm);
    e->mm = NULL;
    e->nbuckets = 0;
    e->state = PEAKS_STATE_NONE;
    e->token = ++peaks_token_seq;
    peaks_cancel_jobs(e->kind, e->key);
}

static void peaks_entry_drop(peaks_entry_t *e)
{
    peaks_entry_t **pp = &peaks_entries;

    while(*pp && *pp != e)
        pp = &(*pp)->next;
    if(*pp)
        *pp = e->next;

    peaks_cancel_jobs(e->kind, e->key);
    if(e->mm)
        free(e->mm);
    if(e->path)
        free(e->path);
    free(e);
}

static peaks_entry_t *peaks_create(int kind, int key)
{
    peaks_entry_t *e = (peaks_entry_t*)vj_calloc(sizeof(peaks_entry_t));
    if(!e)
        return NULL;
    e->kind = kind;
    e->key = key;
    e->token = ++peaks_token_seq;
    e->next = peaks_entries;
    peaks_entries = e;
    return e;
}

static void peaks_evict_samples(void)
{
    int count = 0;
    peaks_entry_t *oldest = NULL;

    for(peaks_entry_t *e = peaks_entries; e; e = e->next) {
        if(e->kind != PEAKS_KIND_SAMPLE)
            continue;
        count++;
        if(!oldest || e->last_used < oldest->last_used)
            oldest = e;
    }

    if(count >= PEAKS_MAX_SAMPLE_ENTRIES && oldest)
        peaks_entry_drop(oldest);
}

static int peaks_job_cancelled(const peaks_job_t *job)
{
    int cancelled;
    peaks_entry_t *e;

    pthread_mutex_lock(&peaks_mutex);
    e = peaks_find(job->kind, job->key);
    cancelled = peaks_stop || !e || e->token != job->token;
    pthread_mutex_unlock(&peaks_mutex);
    return cancelled;
}

/* ------------------------------------------------------------------ */
/* scanning, worker thread, no lock held */

static inline int peaks_s16_at(const uint8_t *p)
{
    return (int)(int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static int peaks_scan_wav(const peaks_job_t *job,
                          int16_t **mm_out,
                          long long *nb_out,
                          vj_audio_wav_info_t *info_out)
{
    vj_audio_wav_info_t info;
    FILE *fp;
    uint8_t *raw = NULL;
    uint8_t *pcm = NULL;
    int16_t *mm = NULL;
    long long nb;
    long long frame = 0;
    long long b = 0;
    int fpb;
    int in_bucket = 0;
    int bmin = 32767;
    int bmax = -32768;
    int ok = 0;

    fp = fopen(job->path, "rb");
    if(!fp)
        return 0;

    if(!vj_audio_wav_probe_fp(fp, &info))
        goto done;

    *info_out = info;

#ifdef POSIX_FADV_SEQUENTIAL
    posix_fadvise(fileno(fp), 0, 0, POSIX_FADV_SEQUENTIAL);
#endif

    fpb = (info.sample_rate * PEAKS_WAV_BUCKET_MS) / 1000;
    if(fpb < 1)
        fpb = 1;
    nb = (info.total_frames + fpb - 1) / fpb;
    if(nb <= 0)
        goto done;

    mm = (int16_t*)vj_calloc((size_t)nb * 2 * sizeof(int16_t));
    raw = (uint8_t*)vj_malloc((size_t)PEAKS_WAV_CHUNK_FRAMES * (size_t)info.block_align);
    pcm = (uint8_t*)vj_malloc((size_t)PEAKS_WAV_CHUNK_FRAMES * (size_t)vj_audio_wav_s16_frame_bytes(&info));
    if(!mm || !raw || !pcm)
        goto done;

    while(frame < info.total_frames) {
        long long want = info.total_frames - frame;
        size_t got_bytes;
        int got;

        if(want > PEAKS_WAV_CHUNK_FRAMES)
            want = PEAKS_WAV_CHUNK_FRAMES;

        got_bytes = fread(raw, 1, (size_t)want * (size_t)info.block_align, fp);
        got = (int)(got_bytes / (size_t)info.block_align);
        if(got <= 0)
            break;

        vj_audio_wav_decode_s16(&info, raw, got, pcm);

        for(int f = 0; f < got; f++) {
            const uint8_t *p = pcm + (size_t)f * (size_t)(info.channels * 2);
            int v = peaks_s16_at(p);
            if(info.channels == 2)
                v = (v + peaks_s16_at(p + 2)) / 2;
            if(v < bmin)
                bmin = v;
            if(v > bmax)
                bmax = v;
            if(++in_bucket == fpb) {
                mm[b * 2] = (int16_t)bmin;
                mm[b * 2 + 1] = (int16_t)bmax;
                b++;
                in_bucket = 0;
                bmin = 32767;
                bmax = -32768;
            }
        }

        frame += got;

        if(peaks_job_cancelled(job))
            goto done;
    }

    if(in_bucket > 0 && b < nb) {
        mm[b * 2] = (int16_t)bmin;
        mm[b * 2 + 1] = (int16_t)bmax;
    }

    if(frame < info.total_frames)
        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-PEAKS] WAV '%s' ended after %lld of %lld frames",
                   job->path, frame, info.total_frames);

    *mm_out = mm;
    *nb_out = nb;
    mm = NULL;
    ok = 1;

done:
    if(mm)
        free(mm);
    if(raw)
        free(raw);
    if(pcm)
        free(pcm);
    fclose(fp);
    return ok;
}

static inline int peaks_el_sample_at(const uint8_t *p, int sample_bytes)
{
    switch(sample_bytes) {
        case 1:
            return ((int)p[0] - 128) * 256;
        case 2:
            return peaks_s16_at(p);
        case 3:
            return peaks_s16_at(p + 1);
        case 4:
            return peaks_s16_at(p + 2);
        default:
            return 0;
    }
}

static int peaks_scan_sample(const peaks_job_t *job,
                             int16_t **mm_out,
                             long long *nb_out)
{
    editlist *el;
    uint8_t *buf = NULL;
    int16_t *mm = NULL;
    long long frames;
    long long nb;
    int sample_bytes;
    int spf_max;
    int ok = 0;

    /* reopens the media files: the playback handles are never touched */
    el = vj_el_clone(job->soft);
    if(!el)
        return 0;

    if(!el->has_audio || el->audio_rate <= 0 || el->audio_chans <= 0 ||
       el->audio_bps <= 0 || el->video_fps <= 0.0f || el->video_frames <= 0)
        goto done;

    sample_bytes = el->audio_bps / el->audio_chans;
    if(sample_bytes < 1 || sample_bytes > 4)
        goto done;

    frames = el->video_frames;
    nb = frames * PEAKS_SAMPLE_SUBBUCKETS;
    spf_max = (int)((double)el->audio_rate / (double)el->video_fps) + 64;

    mm = (int16_t*)vj_calloc((size_t)nb * 2 * sizeof(int16_t));
    buf = (uint8_t*)vj_malloc((size_t)spf_max * (size_t)el->audio_bps);
    if(!mm || !buf)
        goto done;

    for(long long n = 0; n < frames; n++) {
        int ns = vj_el_get_audio_frame(el, (long long)n, buf);

        if(ns > spf_max)
            ns = spf_max;

        if(ns > 0) {
            for(int j = 0; j < PEAKS_SAMPLE_SUBBUCKETS; j++) {
                int a = (j * ns) / PEAKS_SAMPLE_SUBBUCKETS;
                int z = ((j + 1) * ns) / PEAKS_SAMPLE_SUBBUCKETS;
                int bmin = 32767;
                int bmax = -32768;

                if(z <= a)
                    z = (a < ns) ? a + 1 : a;

                for(int s = a; s < z; s++) {
                    const uint8_t *p = buf + (size_t)s * (size_t)el->audio_bps;
                    int sum = 0;
                    for(int c = 0; c < el->audio_chans; c++)
                        sum += peaks_el_sample_at(p + c * sample_bytes, sample_bytes);
                    sum /= el->audio_chans;
                    if(sum < bmin)
                        bmin = sum;
                    if(sum > bmax)
                        bmax = sum;
                }

                if(bmin > bmax)
                    bmin = bmax = 0;

                mm[(n * PEAKS_SAMPLE_SUBBUCKETS + j) * 2] = (int16_t)bmin;
                mm[(n * PEAKS_SAMPLE_SUBBUCKETS + j) * 2 + 1] = (int16_t)bmax;
            }
        }

        if((n & 255) == 255 && peaks_job_cancelled(job))
            goto done;
    }

    *mm_out = mm;
    *nb_out = nb;
    mm = NULL;
    ok = 1;

done:
    if(mm)
        free(mm);
    if(buf)
        free(buf);
    vj_el_free(el);
    return ok;
}

static void *peaks_worker(void *arg)
{
    (void)arg;

#ifdef __linux__
    /* this thread only; the scan must never compete with playback */
    if(setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), PEAKS_WORKER_NICE) != 0)
        veejay_msg(VEEJAY_MSG_DEBUG, "[AUDIO-PEAKS] cannot lower worker priority: %s", strerror(errno));
#endif

    pthread_mutex_lock(&peaks_mutex);

    while(!peaks_stop) {
        peaks_job_t *job;
        int16_t *mm = NULL;
        long long nb = 0;
        int ok;
        peaks_entry_t *e;
        vj_audio_wav_info_t info;

        if(!peaks_jobs) {
            pthread_cond_wait(&peaks_cond, &peaks_mutex);
            continue;
        }

        job = peaks_jobs;
        peaks_jobs = job->next;
        job->next = NULL;
        pthread_mutex_unlock(&peaks_mutex);

        memset(&info, 0, sizeof(info));

        if(job->kind == PEAKS_KIND_SLOT)
            ok = peaks_scan_wav(job, &mm, &nb, &info);
        else
            ok = peaks_scan_sample(job, &mm, &nb);

        pthread_mutex_lock(&peaks_mutex);

        e = peaks_find(job->kind, job->key);
        if(e && e->token == job->token && !peaks_stop) {
            if(e->mm)
                free(e->mm);
            e->mm = ok ? mm : NULL;
            e->nbuckets = ok ? nb : 0;
            e->state = ok ? PEAKS_STATE_READY : PEAKS_STATE_ERROR;
            if(ok && job->kind == PEAKS_KIND_SLOT) {
                e->rate = info.sample_rate;
                e->frames_per_bucket = (info.sample_rate * PEAKS_WAV_BUCKET_MS) / 1000;
                if(e->frames_per_bucket < 1)
                    e->frames_per_bucket = 1;
                e->length_ms = info.length_ms;
            }
            mm = NULL;
            veejay_msg(ok ? VEEJAY_MSG_DEBUG : VEEJAY_MSG_WARNING,
                       "[AUDIO-PEAKS] %s %d: %s (%lld buckets)",
                       job->kind == PEAKS_KIND_SLOT ? "WAV slot" : "sample",
                       job->key,
                       ok ? "ready" : "cannot read audio",
                       ok ? nb : 0LL);
        }

        if(mm)
            free(mm);

        /* frees the edit list clone outside the lock */
        pthread_mutex_unlock(&peaks_mutex);
        peaks_job_free(job);
        pthread_mutex_lock(&peaks_mutex);
    }

    pthread_mutex_unlock(&peaks_mutex);
    return NULL;
}

/* peaks_mutex held */
static int peaks_enqueue(peaks_entry_t *e, char *path, editlist *soft)
{
    peaks_job_t *job;
    peaks_job_t **pp;

    if(peaks_stop) {
        if(path)
            free(path);
        if(soft)
            vj_el_free(soft);
        return 0;
    }

    if(!peaks_thread_started) {
        if(pthread_create(&peaks_thread, NULL, peaks_worker, NULL) != 0) {
            veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO-PEAKS] unable to start worker thread");
            if(path)
                free(path);
            if(soft)
                vj_el_free(soft);
            return 0;
        }
        peaks_thread_started = 1;
    }

    job = (peaks_job_t*)vj_calloc(sizeof(peaks_job_t));
    if(!job) {
        if(path)
            free(path);
        if(soft)
            vj_el_free(soft);
        return 0;
    }

    job->kind = e->kind;
    job->key = e->key;
    job->token = e->token;
    job->path = path;
    job->soft = soft;

    pp = &peaks_jobs;
    while(*pp)
        pp = &(*pp)->next;
    *pp = job;

    e->state = PEAKS_STATE_PENDING;
    pthread_cond_signal(&peaks_cond);
    return 1;
}

/* ------------------------------------------------------------------ */
/* serving, peaks_mutex held */

static void peaks_serve(const peaks_entry_t *e,
                        double u0,
                        double u1,
                        int buckets,
                        vj_audio_peaks_result_t *res)
{
    const double span = u1 - u0;

    for(int i = 0; i < buckets; i++) {
        double a = u0 + (span * (double)i) / (double)buckets;
        double z = u0 + (span * (double)(i + 1)) / (double)buckets;
        long long ia = (long long)floor(a);
        long long iz = (long long)ceil(z);
        int mn = 32767;
        int mx = -32768;

        if(ia < 0)
            ia = 0;
        if(ia >= e->nbuckets)
            ia = e->nbuckets - 1;
        if(iz <= ia)
            iz = ia + 1;
        if(iz > e->nbuckets)
            iz = e->nbuckets;

        for(long long k = ia; k < iz; k++) {
            if(e->mm[k * 2] < mn)
                mn = e->mm[k * 2];
            if(e->mm[k * 2 + 1] > mx)
                mx = e->mm[k * 2 + 1];
        }

        if(mn > mx)
            mn = mx = 0;

        /* min rounds down, max rounds up: a signal never vanishes */
        mn = mn >> 8;
        mx = -((-mx) >> 8);
        if(mn < -128) mn = -128;
        if(mn > 127)  mn = 127;
        if(mx < -128) mx = -128;
        if(mx > 127)  mx = 127;

        res->minmax[i * 2] = (int8_t)mn;
        res->minmax[i * 2 + 1] = (int8_t)mx;
    }

    res->buckets = buckets;
}

static int peaks_clamp_buckets(int buckets)
{
    if(buckets < 1)
        return 1;
    if(buckets > VJ_AUDIO_PEAKS_MAX_BUCKETS)
        return VJ_AUDIO_PEAKS_MAX_BUCKETS;
    return buckets;
}

static void peaks_result_init(vj_audio_peaks_result_t *res, long long from, long long to)
{
    res->status = VJ_AUDIO_PEAKS_ERROR;
    res->generation = 0;
    res->from = from;
    res->to = to;
    res->buckets = 0;
}

/* ------------------------------------------------------------------ */

static long long peaks_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + (long long)ts.tv_nsec / 1000000LL;
}

/* peaks_mutex held: the slot entry still describes path, and its file was
   looked at less than PEAKS_WAV_RECHECK_MS ago */
static int peaks_slot_fresh(int slot, const char *path, long long now)
{
    peaks_entry_t *e = peaks_find(PEAKS_KIND_SLOT, slot);

    return e && e->path && strcmp(e->path, path) == 0 &&
           now - e->checked_ms < PEAKS_WAV_RECHECK_MS;
}

void vj_audio_peaks_slot_query(int slot,
                               const char *path,
                               long long from_ms,
                               long long to_ms,
                               int buckets,
                               vj_audio_peaks_result_t *res)
{
    peaks_entry_t *e;
    long long now;
    int fresh;
    int generation = 0;

    if(!res)
        return;

    if(to_ms < from_ms) {
        long long t = to_ms;
        to_ms = from_ms;
        from_ms = t;
    }
    if(from_ms < 0)
        from_ms = 0;
    if(to_ms < 0)
        to_ms = 0;

    peaks_result_init(res, from_ms, to_ms);
    buckets = peaks_clamp_buckets(buckets);

    if(!path || !path[0]) {
        vj_audio_peaks_slot_forget(slot);
        return;
    }

    now = peaks_now_ms();

    pthread_mutex_lock(&peaks_mutex);
    fresh = peaks_slot_fresh(slot, path, now);
    pthread_mutex_unlock(&peaks_mutex);

    /* at most one stat per slot per PEAKS_WAV_RECHECK_MS, never under the
       lock; the header itself is parsed by the worker */
    if(!fresh)
        generation = vj_audio_peaks_wav_generation(path);

    pthread_mutex_lock(&peaks_mutex);

    e = peaks_find(PEAKS_KIND_SLOT, slot);

    if(!fresh) {
        if(e && (e->generation != generation || !e->path || strcmp(e->path, path) != 0)) {
            peaks_entry_drop(e);
            e = NULL;
        }

        if(generation == 0) {
            pthread_mutex_unlock(&peaks_mutex);
            return;
        }

        if(!e) {
            e = peaks_create(PEAKS_KIND_SLOT, slot);
            if(!e) {
                pthread_mutex_unlock(&peaks_mutex);
                return;
            }
            e->generation = generation;
            e->path = vj_strdup(path);
            if(!e->path)
                e->state = PEAKS_STATE_ERROR;
        }

        e->checked_ms = now;
    }
    else if(!e) {
        /* forgotten between the two locks: the next query starts over */
        pthread_mutex_unlock(&peaks_mutex);
        return;
    }

    e->last_used = ++peaks_clock;
    res->generation = e->generation;

    if(e->state == PEAKS_STATE_NONE) {
        char *job_path = vj_strdup(path);
        if(!job_path || !peaks_enqueue(e, job_path, NULL))
            e->state = PEAKS_STATE_ERROR;
    }

    switch(e->state) {
        case PEAKS_STATE_PENDING:
            res->status = VJ_AUDIO_PEAKS_PENDING;
            break;
        case PEAKS_STATE_READY:
            if(res->to > e->length_ms)
                res->to = e->length_ms;
            if(res->from > res->to)
                res->from = res->to;
            if(res->to <= res->from || e->nbuckets <= 0 || e->rate <= 0) {
                res->status = VJ_AUDIO_PEAKS_ERROR;
                break;
            }
            {
                const double per_ms = (double)e->rate / 1000.0 / (double)e->frames_per_bucket;
                peaks_serve(e, (double)res->from * per_ms, (double)res->to * per_ms, buckets, res);
                res->status = VJ_AUDIO_PEAKS_READY;
            }
            break;
        default:
            res->status = VJ_AUDIO_PEAKS_ERROR;
            break;
    }

    pthread_mutex_unlock(&peaks_mutex);
}

void vj_audio_peaks_slot_forget(int slot)
{
    peaks_entry_t *e;

    pthread_mutex_lock(&peaks_mutex);
    e = peaks_find(PEAKS_KIND_SLOT, slot);
    if(e)
        peaks_entry_drop(e);
    pthread_mutex_unlock(&peaks_mutex);
}

/* names and the frame range of el, sharing nothing that a delete of the
   sample could free: the worker opens its own handles from the names */
static editlist *peaks_soft_clone_range(editlist *el, long long start, long long end)
{
    editlist *soft;
    long long count = end - start + 1;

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
    soft->video_frames = (long)count;
    soft->total_frames = (uint64_t)(count - 1);
    return soft;
}

void vj_audio_peaks_sample_query(int sample_id,
                                 editlist *el,
                                 long long range_start,
                                 long long range_end,
                                 long long from,
                                 long long to,
                                 int buckets,
                                 vj_audio_peaks_result_t *res)
{
    peaks_entry_t *e;

    if(!res)
        return;

    if(to < from) {
        long long t = to;
        to = from;
        from = t;
    }

    if(el && el->video_frames > 0) {
        if(range_start < 0)
            range_start = 0;
        if(range_end > (long long)el->video_frames - 1)
            range_end = (long long)el->video_frames - 1;
    }

    if(from < range_start)
        from = range_start;
    if(to > range_end)
        to = range_end;
    if(from > to)
        from = to;

    peaks_result_init(res, from, to);
    buckets = peaks_clamp_buckets(buckets);

    if(!el || el->is_empty || !el->has_audio || !el->frame_list ||
       range_end < range_start || el->audio_bps <= 0)
    {
        vj_audio_peaks_sample_forget(sample_id);
        return;
    }

    pthread_mutex_lock(&peaks_mutex);

    e = peaks_find(PEAKS_KIND_SAMPLE, sample_id);

    if(e && (e->el != (const void*)el ||
             e->frame_list != (const void*)el->frame_list ||
             e->el_frames != el->video_frames ||
             e->range_start != range_start ||
             e->range_end != range_end))
    {
        int generation = peaks_sample_generation(el, range_start, range_end);
        if(generation != e->generation) {
            peaks_entry_reset(e);
            e->generation = generation;
        }
        e->el = el;
        e->frame_list = el->frame_list;
        e->el_frames = el->video_frames;
        e->range_start = range_start;
        e->range_end = range_end;
    }

    if(!e) {
        peaks_evict_samples();
        e = peaks_create(PEAKS_KIND_SAMPLE, sample_id);
        if(!e) {
            pthread_mutex_unlock(&peaks_mutex);
            return;
        }
        e->generation = peaks_sample_generation(el, range_start, range_end);
        e->el = el;
        e->frame_list = el->frame_list;
        e->el_frames = el->video_frames;
        e->range_start = range_start;
        e->range_end = range_end;
    }

    e->last_used = ++peaks_clock;
    res->generation = e->generation;

    if(e->state == PEAKS_STATE_NONE) {
        editlist *soft = peaks_soft_clone_range(el, range_start, range_end);
        if(!soft || !peaks_enqueue(e, NULL, soft))
            e->state = PEAKS_STATE_ERROR;
    }

    switch(e->state) {
        case PEAKS_STATE_PENDING:
            res->status = VJ_AUDIO_PEAKS_PENDING;
            break;
        case PEAKS_STATE_READY:
            if(e->nbuckets <= 0) {
                res->status = VJ_AUDIO_PEAKS_ERROR;
                break;
            }
            peaks_serve(e,
                        (double)((from - range_start) * PEAKS_SAMPLE_SUBBUCKETS),
                        (double)((to + 1 - range_start) * PEAKS_SAMPLE_SUBBUCKETS),
                        buckets,
                        res);
            res->status = VJ_AUDIO_PEAKS_READY;
            break;
        default:
            res->status = VJ_AUDIO_PEAKS_ERROR;
            break;
    }

    pthread_mutex_unlock(&peaks_mutex);
}

void vj_audio_peaks_sample_forget(int sample_id)
{
    peaks_entry_t *e;

    pthread_mutex_lock(&peaks_mutex);
    e = peaks_find(PEAKS_KIND_SAMPLE, sample_id);
    if(e)
        peaks_entry_drop(e);
    pthread_mutex_unlock(&peaks_mutex);
}

size_t vj_audio_peaks_format_size(const vj_audio_peaks_result_t *res)
{
    return 96 + (size_t)(res && res->status == VJ_AUDIO_PEAKS_READY ? res->buckets : 0) * 4;
}

int vj_audio_peaks_format(const vj_audio_peaks_result_t *res, char *dst, size_t dst_len)
{
    static const char hex[] = "0123456789abcdef";
    int n;
    int buckets;

    if(!res || !dst || dst_len < vj_audio_peaks_format_size(res))
        return -1;

    buckets = (res->status == VJ_AUDIO_PEAKS_READY) ? res->buckets : 0;

    n = snprintf(dst, dst_len, "%d %d %lld %lld %d",
                 res->status,
                 res->generation,
                 res->from,
                 res->to,
                 buckets);
    if(n < 0 || (size_t)n >= dst_len)
        return -1;

    if(buckets > 0) {
        char *p = dst + n;
        *p++ = ' ';
        for(int i = 0; i < buckets * 2; i++) {
            unsigned int v = (unsigned int)((int)res->minmax[i] + 128);
            *p++ = hex[(v >> 4) & 0xf];
            *p++ = hex[v & 0xf];
        }
        *p = '\0';
        n = (int)(p - dst);
    }

    return n;
}

void vj_audio_peaks_shutdown(void)
{
    pthread_mutex_lock(&peaks_mutex);
    peaks_stop = 1;
    pthread_cond_broadcast(&peaks_cond);
    pthread_mutex_unlock(&peaks_mutex);

    if(peaks_thread_started) {
        pthread_join(peaks_thread, NULL);
        peaks_thread_started = 0;
    }

    pthread_mutex_lock(&peaks_mutex);
    while(peaks_entries)
        peaks_entry_drop(peaks_entries);
    while(peaks_jobs) {
        peaks_job_t *job = peaks_jobs;
        peaks_jobs = job->next;
        peaks_job_free(job);
    }
    pthread_mutex_unlock(&peaks_mutex);
}
