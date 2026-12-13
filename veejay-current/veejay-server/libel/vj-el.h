/* veejay - Linux VeeJay
 *          (C) 2002-2004 Niels Elburg <nwelburg@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License;
 * if not, write to the Free Software Foundation, Inc.,
 * 675 Mass Ave, Cambridge, MA 02139, USA.
 */
#ifndef VJ_MLT_EL_H
#define VJ_MLT_EL_H

#include <config.h>
#include <stdint.h>
#include <libel/lav_io.h>
#include <libvje/vje.h>
#include <veejaycore/vims.h>

#define EL_FILE_BITS        12ULL
#define EL_FRAME_BITS       52ULL
#define EL_FILE_MASK        0xfffULL
#define EL_FRAME_MASK       0xfffffffffffffULL

#define N_EL_FRAME(x)       ((uint64_t)(x) & EL_FRAME_MASK)
#define N_EL_FILE(x)        ((uint32_t)(((uint64_t)(x) >> EL_FRAME_BITS) & EL_FILE_MASK))
#define EL_ENTRY(file,frame) \
    ((((uint64_t)(file) & EL_FILE_MASK) << EL_FRAME_BITS) | ((uint64_t)(frame) & EL_FRAME_MASK))

/*
 * EDL frame ranges are inclusive: [start, end].
 * Valid frame indices are 0 .. total_frames.
 * Paste destinations are insertion boundaries 0 .. video_frames;
 * destination == video_frames appends after the final frame.
 */

#define VIDEO_MODE_PAL      0
#define VIDEO_MODE_NTSC     1
#define VIDEO_MODE_SECAM    2
#define VIDEO_MODE_AUTO     3

typedef enum
{
    VJ_EL_BACKEND_LEGACY = 0,
    VJ_EL_BACKEND_FFMPEG = 1
} vj_el_backend;

typedef enum
{
    VJ_EL_CHROMA_422 = 0,
    VJ_EL_CHROMA_444 = 1
} vj_el_chroma;

typedef struct
{
    long capacity;
    long usable_capacity;
    long size;
    long owner_count;
    uint64_t requests;
    uint64_t hits;
    uint64_t misses;
    uint64_t admissions;
    uint64_t bypasses;
    uint64_t promotions;
    uint64_t demotions;
    uint64_t evictions;
    uint64_t purges;
    uint64_t purged_frames;
} vj_el_cache_stats;

struct vj_ffmpeg_input;

typedef struct
{
    int has_video;
    int is_empty;
    int video_width;
    int video_height;
    int video_inter;
    float video_fps;
    int video_sar_width;
    int video_sar_height;
    char video_norm;

    int has_audio;
    long audio_rate;
    int audio_chans;
    int audio_bits;
    int audio_bps;

    long video_frames;       /* frame count */
    long num_video_files;
    uint64_t total_frames;   /* last valid frame index: video_frames - 1 */
    long max_frame_size;
    int MJPG_chroma;

    char        *(video_file_list[MAX_EDIT_LIST_FILES]);
    lav_file_t  *(lav_fd[MAX_EDIT_LIST_FILES]);
    struct vj_ffmpeg_input *(ffmpeg_input[MAX_EDIT_LIST_FILES]);
    vj_el_backend backend[MAX_EDIT_LIST_FILES];
    uint64_t     media_id[MAX_EDIT_LIST_FILES];
    int          pixfmt[MAX_EDIT_LIST_FILES];
    void        *ctx[MAX_EDIT_LIST_FILES];
    void        *decoders[MAX_EDIT_LIST_FILES];
    long         num_frames[MAX_EDIT_LIST_FILES];
    long         max_frame_sizes[MAX_EDIT_LIST_FILES];
    uint64_t    *frame_list;
    uint64_t    **retired_frame_lists; /* replaced lists, freed by vj_el_free */
    int         num_retired_frame_lists;

    int last_afile;
    long last_apos;
    int auto_deinter;

    int pixel_format;
    int is_clone;
    void *scaler;
    uint64_t source_hash;
    int no_frame_cache;      /* decode without the shared frame cache: set on
                                a private clone read by a thread other than
                                the renderer */
} editlist;

void el_cache_configure(int t);
void vj_cache_print_status(void);
int vj_cache_get_stats(vj_el_cache_stats *stats);

int test_video_frame(editlist *el, int n, lav_file_t *lav, int out_pix_fmt);

void vj_el_scan_video_file(char *filename, int *dw, int *dh, float *dfps, long *arate);

editlist *vj_el_init_with_args(char **filenames,
                               int n,
                               int flags,
                               int deinter,
                               int force,
                               char norm,
                               int fmt,
                               int w,
                               int h);

void vj_el_init(int out, int sj, int dw, int dh, float fps);

int vj_el_is_dv(editlist *el);
void vj_el_free(editlist *el);


int vj_el_append_video_file(editlist *el, char *filename);

int vj_el_write_editlist(char *filename, long start, long end, editlist *el);

int vj_el_get_video_frame(editlist *el, long nframe, uint8_t *dst[4]);
int vj_el_get_video_frame_ex(editlist *el,
                             long nframe,
                             uint8_t *dst[4],
                             vj_el_chroma requested_chroma,
                             vj_el_chroma *actual_chroma);

int vj_el_get_audio_frame(editlist *el, long long nframe, uint8_t *dst);
/* Install a new frame list of 'count' entries while other threads may read the
   old one: the old list is kept until vj_el_free. */
int vj_el_publish_frame_list(editlist *el, uint64_t *list, uint64_t count);
int vj_el_retarget_audio(editlist *el,
                         long sample_rate,
                         int channels,
                         int bits);

int vj_el_get_file_fourcc(editlist *el, int num, char *buf);

void vj_el_print(editlist *el);

int vj_el_init_420_frame(editlist *el, VJFrame *frame);
int vj_el_init_422_frame(editlist *el, VJFrame *frame);

void vj_el_show_formats(void);

editlist *vj_el_dummy(int flags,
                      int deinterlace,
                      int chroma,
                      char norm,
                      int width,
                      int height,
                      float fps,
                      int fmt);

int vj_el_get_file_entry(editlist *el, long *start_pos, long *end_pos, long entry);

editlist *vj_el_clone(editlist *el);
editlist *vj_el_soft_clone(editlist *el);
editlist *vj_el_soft_clone_range(editlist *el, long n1, long n2);

int vj_el_framelist_clone(editlist *src, editlist *dst);

char *vj_el_write_line_utf8(editlist *el, int *bytes_written);

int get_ffmpeg_pixfmt(int pf);

int open_video_file(char *filename,
                    editlist *el,
                    int preserve_pathname,
                    int deinter,
                    int force,
                    char override_norm,
                    int w,
                    int h,
                    int fmt);

void vj_el_set_caching(int status);

int vj_el_bogus_length(editlist *el, long nframe);
int vj_el_set_bogus_length(editlist *el, long nframe, int len);

int vj_el_pixfmt_to_veejay(int pix_fmt);

int vj_el_get_usec_per_frame(float video_fps);

float vj_el_get_default_framerate(int norm);
char vj_el_get_default_norm(float fps);

int vj_el_auto_detect_scenes(editlist *el,
                             uint8_t *tmp[4],
                             int w,
                             int h,
                             int dl_threshold);

#endif
