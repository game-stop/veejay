/* 
 * Linux VeeJay
 *
 * Copyright(C)2002-2004 Niels Elburg <nwelburg@gmail.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License , or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 */
#include <config.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>
#include <veejaycore/defs.h>
#include <veejaycore/avcommon.h>
#include <libstream/vj-tag.h>
#include <libstream/vj-cali.h>
#include <veejaycore/hash.h>
#include <libvje/vje.h>
#include <libveejay/vjkf.h>
#include <libveejay/vj-shm.h>
#define VIDEO_PALETTE_YUV420P 15
#define VIDEO_PALETTE_YUV422P 13

#ifdef USE_GDK_PIXBUF
#include <libel/pixbuf.h>
#endif

#ifdef SUPPORT_READ_DV2
#include <libstream/vj-dv1394.h>
#endif
#include <libsubsample/subsample.h>
#include <veejaycore/vj-msg.h>
#include <libel/vj-avcodec.h>
#include <veejaycore/vj-client.h>
#include <veejaycore/vims.h>
#include <libveejay/vj-lib.h>
#include <libveejay/vj-misc.h>
#include <veejaycore/vjmem.h>
#include <libvje/internal.h>
#include <libstream/vj-net.h>
#include <libstream/vj-avformat.h>
#include <libstream/vj-ndi.h>
#include <pthread.h>
#ifdef HAVE_V4L2
#include <libstream/v4l2utils.h>
#endif
#include <veejaycore/libvevo.h>
#include <libveejay/vj-misc.h>
#ifdef HAVE_FREETYPE
#include <libveejay/vj-font.h>
#endif
#include <libvjxml/vj-xml.h>
#include <libveejay/vj-macro.h>
#define SOURCE_NAME_LEN 255

#include <libplugger/plugload.h>
#include <libvje/libvje.h>

static int recount_hash = 1;
static unsigned int sample_count = 0;
static veejay_t *_tag_info = NULL;
static hash_t *TagHash = NULL;
static int this_tag_id = 0;
static vj_tag_data *vj_tag_input;
static int avail_tag[SAMPLE_MAX_SAMPLES];
static int avail_head = 0;
static int avail_tail = 0;
static int last_added_tag = 0;
static int video_driver_  = -1; // V4lUtils
//forward decl
static int no_v4l2_threads_ = 0;

static void *tag_cache[SAMPLE_MAX_SAMPLES];

static vj_tag_info_t *vj_tag_info_new(void)
{
    vj_tag_info_t *info = (vj_tag_info_t*) vj_calloc(sizeof(vj_tag_info_t));
    if(!info)
        return NULL;

    pthread_mutex_init(&info->mutex, NULL);
    info->mode = VJ_TAG_TRICKPLAY_LIVE;
    info->speed = 1;
    info->direction = 1;
    info->slow = 1;
    return info;
}

static void vj_tag_info_release(vj_tag *tag)
{
    if(!tag || !tag->info)
        return;

    pthread_mutex_lock(&tag->info->mutex);
    if(tag->info->frame_buffer) {
        free(tag->info->frame_buffer);
        tag->info->frame_buffer = NULL;
    }
    pthread_mutex_unlock(&tag->info->mutex);
    pthread_mutex_destroy(&tag->info->mutex);
    free(tag->info);
    tag->info = NULL;
}

typedef struct {
    void *slave;
    VJFrame *transport_frame;
    VJFrame *output_frame;
    uint8_t *transport_buffer;
    uint8_t *output_buffer;
    void *converter;
    int capacity[4];
    uint64_t sequence;
    int key;
} vj_tag_shm_state;

static void vj_tag_shm_state_free(vj_tag_shm_state *state)
{
    if(!state)
        return;
    if(state->converter)
        yuv_free_swscaler(state->converter);
    if(state->output_frame && state->output_frame != state->transport_frame)
        free(state->output_frame);
    if(state->output_buffer)
        free(state->output_buffer);
    if(state->transport_frame)
        free(state->transport_frame);
    if(state->transport_buffer)
        free(state->transport_buffer);
    if(state->slave)
        vj_shm_free_slave(state->slave);
    free(state);
}

static int vj_tag_shm_source_format(const vj_shm_frame_info *source)
{
    if(!source || source->width <= 0 || source->height <= 0 ||
       source->width > 32768 || source->height > 32768 ||
       source->plane_size[0] <= 0 || source->plane_size[1] <= 0 ||
       source->plane_size[2] != source->plane_size[1])
        return -1;

    const size_t y_len = (size_t)source->width * (size_t)source->height;
    if(y_len > INT_MAX || (size_t)source->plane_size[0] != y_len)
        return -1;
    if((size_t)source->plane_size[1] == y_len)
        return PIX_FMT_YUV444P;
    if((size_t)source->plane_size[1] * 2u == y_len)
        return PIX_FMT_YUV422P;
    if((size_t)source->plane_size[1] * 4u == y_len)
        return PIX_FMT_YUV420P;
    return -1;
}

static vj_tag_shm_state *vj_tag_shm_state_new(int key, int width, int height, int pix_fmt)
{
    vj_tag_shm_state *state = (vj_tag_shm_state*)vj_calloc(sizeof(vj_tag_shm_state));
    if(!state)
        return NULL;

    state->key = key;
    state->sequence = UINT64_MAX;
    state->slave = vj_shm_new_slave(key);
    if(!state->slave)
        goto fail;

    vj_shm_frame_info source;
    if(!vj_shm_get_frame_info(state->slave, &source) ||
       source.protocol_version != VJ_SHM_PROTOCOL_VERSION)
        goto fail;

    const int source_format = vj_tag_shm_source_format(&source);
    const int output_format = get_ffmpeg_pixfmt(pix_fmt);
    if(source_format < 0 || output_format < 0)
        goto fail;

    state->transport_frame = yuv_yuv_template(NULL, NULL, NULL,
                                              source.width, source.height,
                                              source_format);
    if(!state->transport_frame ||
       state->transport_frame->len != source.plane_size[0] ||
       state->transport_frame->uv_len != source.plane_size[1])
        goto fail;

    const size_t y_bytes = (size_t)source.plane_size[0];
    const size_t uv_bytes = (size_t)source.plane_size[1];
    if(uv_bytes > (SIZE_MAX - y_bytes) / 2u)
        goto fail;
    const size_t transport_bytes = y_bytes + uv_bytes * 2u;
    state->transport_buffer = (uint8_t*)vj_malloc(transport_bytes);
    if(!state->transport_buffer)
        goto fail;

    state->transport_frame->data[0] = state->transport_buffer;
    state->transport_frame->data[1] = state->transport_frame->data[0] + source.plane_size[0];
    state->transport_frame->data[2] = state->transport_frame->data[1] + source.plane_size[1];
    state->transport_frame->data[3] = NULL;
    state->capacity[0] = source.plane_size[0];
    state->capacity[1] = source.plane_size[1];
    state->capacity[2] = source.plane_size[2];
    state->capacity[3] = 0;

    if(source.width == width && source.height == height && source_format == output_format) {
        state->output_frame = state->transport_frame;
    } else {
        state->output_frame = yuv_yuv_template(NULL, NULL, NULL,
                                               width, height, output_format);
        if(!state->output_frame)
            goto fail;
        const size_t output_y_bytes = (size_t)state->output_frame->len;
        const size_t output_uv_bytes = (size_t)state->output_frame->uv_len;
        if(output_uv_bytes > (SIZE_MAX - output_y_bytes) / 2u)
            goto fail;
        const size_t output_bytes = output_y_bytes + output_uv_bytes * 2u;
        state->output_buffer = (uint8_t*)vj_malloc(output_bytes);
        if(!state->output_buffer)
            goto fail;
        state->output_frame->data[0] = state->output_buffer;
        state->output_frame->data[1] = state->output_frame->data[0] + state->output_frame->len;
        state->output_frame->data[2] = state->output_frame->data[1] + state->output_frame->uv_len;
        state->output_frame->data[3] = NULL;

        sws_template templ;
        veejay_memset(&templ, 0, sizeof(templ));
        templ.flags = yuv_which_scaler();
        state->converter = yuv_init_swscaler(state->transport_frame,
                                             state->output_frame,
                                             &templ,
                                             yuv_sws_get_cpu_flags());
        if(!state->converter)
            goto fail;
    }

    veejay_memset(state->transport_frame->data[0], 0, state->transport_frame->len);
    veejay_memset(state->transport_frame->data[1], 128, state->transport_frame->uv_len);
    veejay_memset(state->transport_frame->data[2], 128, state->transport_frame->uv_len);
    if(state->output_frame != state->transport_frame) {
        veejay_memset(state->output_frame->data[0], 0, state->output_frame->len);
        veejay_memset(state->output_frame->data[1], 128, state->output_frame->uv_len);
        veejay_memset(state->output_frame->data[2], 128, state->output_frame->uv_len);
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "Attached native SHM input key %d (%dx%d %s)",
               key, source.width, source.height,
               yuv_get_pixfmt_description(source_format));
    return state;

fail:
    vj_tag_shm_state_free(state);
    return NULL;
}


static int vj_tag_buffer_supported_type(int type)
{
    switch(type) {
        case VJ_TAG_TYPE_V4L:
        case VJ_TAG_TYPE_CALI:
        case VJ_TAG_TYPE_PICTURE:
        case VJ_TAG_TYPE_MCAST:
        case VJ_TAG_TYPE_NET:
        case VJ_TAG_TYPE_SHM:
        case VJ_TAG_TYPE_YUV4MPEG:
        case VJ_TAG_TYPE_DV1394:
        case VJ_TAG_TYPE_AVFORMAT:
        case VJ_TAG_TYPE_GENERATOR:
        case VJ_TAG_TYPE_COLOR:
        case VJ_TAG_TYPE_CLONE:
            return 1;
        default:
            break;
    }
    return 0;
}


int vj_tag_buffer_supported(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return 0;
    return vj_tag_buffer_supported_type(tag->source_type);
}

static int vj_tag_buffer_state_locked(vj_tag *tag)
{
    if(!tag || !vj_tag_buffer_supported_type(tag->source_type))
        return VJ_TAG_BUFFER_STATE_UNSUPPORTED;

    vj_tag_info_t *info = tag->info;
    if(!info || !info->frame_buffer || info->buffer_length <= 0)
        return VJ_TAG_BUFFER_STATE_OFF;

    if(info->buffer_fill <= 0)
        return VJ_TAG_BUFFER_STATE_EMPTY;

    if(info->mode != VJ_TAG_TRICKPLAY_BUFFER)
        return VJ_TAG_BUFFER_STATE_LIVE;

    if(info->speed == 0)
        return VJ_TAG_BUFFER_STATE_PAUSED;

    return VJ_TAG_BUFFER_STATE_PLAYING;
}

int vj_tag_buffer_state(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return VJ_TAG_BUFFER_STATE_UNSUPPORTED;

    pthread_mutex_lock(&tag->info->mutex);
    int state = vj_tag_buffer_state_locked(tag);
    pthread_mutex_unlock(&tag->info->mutex);
    return state;
}

static inline int vj_tag_buffer_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

#define VJ_TAG_BUFFER_MIB (1024ULL * 1024ULL)
#define VJ_TAG_BUFFER_AUTO_MIN_BYTES (64ULL * VJ_TAG_BUFFER_MIB)
#define VJ_TAG_BUFFER_AUTO_MAX_BYTES (512ULL * VJ_TAG_BUFFER_MIB)
#define VJ_TAG_BUFFER_HEADROOM_MIN_BYTES (128ULL * VJ_TAG_BUFFER_MIB)
#define VJ_TAG_BUFFER_HEADROOM_MAX_BYTES (1024ULL * VJ_TAG_BUFFER_MIB)

static int vj_tag_buffer_env_status = 0;
static size_t vj_tag_buffer_env_bytes = 0;
static pthread_once_t vj_tag_buffer_env_once = PTHREAD_ONCE_INIT;

static void vj_tag_buffer_env_initialize(void)
{
    vj_tag_buffer_env_status =
        vj_mem_parse_env_mb("VEEJAY_STREAM_BUFFER_MAX_MB",
                            &vj_tag_buffer_env_bytes);
    if(vj_tag_buffer_env_status < 0) {
        const char *setting = getenv("VEEJAY_STREAM_BUFFER_MAX_MB");
        veejay_msg(VEEJAY_MSG_WARNING,
                   "Ignoring invalid VEEJAY_STREAM_BUFFER_MAX_MB='%s' (expected auto, off, or MiB)",
                   setting ? setting : "");
        vj_tag_buffer_env_status = 0;
    }
}

static size_t vj_tag_buffer_budget(const char **policy)
{
    vj_mem_info_t memory;
    const int have_memory = vj_mem_get_info(&memory);
    uint64_t ceiling = 0;

    pthread_once(&vj_tag_buffer_env_once, vj_tag_buffer_env_initialize);

    if(vj_tag_buffer_env_status > 0) {
        *policy = "environment";
        ceiling = (uint64_t)vj_tag_buffer_env_bytes;
    }
    else if(have_memory) {
        *policy = "auto";
        ceiling = memory.total_bytes / 8u;
        if(ceiling < VJ_TAG_BUFFER_AUTO_MIN_BYTES)
            ceiling = VJ_TAG_BUFFER_AUTO_MIN_BYTES;
        if(ceiling > VJ_TAG_BUFFER_AUTO_MAX_BYTES)
            ceiling = VJ_TAG_BUFFER_AUTO_MAX_BYTES;
    }
    else {
        *policy = "unavailable";
        return 0;
    }

    if(have_memory) {
        uint64_t headroom = memory.total_bytes / 8u;
        if(headroom < VJ_TAG_BUFFER_HEADROOM_MIN_BYTES)
            headroom = VJ_TAG_BUFFER_HEADROOM_MIN_BYTES;
        if(headroom > VJ_TAG_BUFFER_HEADROOM_MAX_BYTES)
            headroom = VJ_TAG_BUFFER_HEADROOM_MAX_BYTES;

        const uint64_t usable = memory.available_bytes > headroom ?
                                memory.available_bytes - headroom : 0;
        if(ceiling > usable)
            ceiling = usable;
    }

    if(ceiling > SIZE_MAX)
        ceiling = SIZE_MAX;
    return (size_t)ceiling;
}

static inline int vj_tag_buffer_oldest_slot(vj_tag_info_t *info)
{
    if(info->buffer_fill < info->buffer_length)
        return 0;
    return info->write_index;
}

static inline int vj_tag_buffer_slot_for(vj_tag_info_t *info, int logical)
{
    if(info->buffer_length <= 0)
        return 0;
    return (vj_tag_buffer_oldest_slot(info) + logical) % info->buffer_length;
}

static void vj_tag_buffer_capture_frame(vj_tag *tag, uint8_t **planes, int len, int uv_len)
{
    if(!tag || !tag->info || !planes || !planes[0] || !planes[1] || !planes[2])
        return;

    vj_tag_info_t *info = tag->info;
    pthread_mutex_lock(&info->mutex);

    if(!info->frame_buffer || info->buffer_length <= 0 || info->frame_size <= 0 ||
       info->y_len != len || info->uv_len != uv_len) {
        pthread_mutex_unlock(&info->mutex);
        return;
    }

    const int follow_newest =
        (info->mode == VJ_TAG_TRICKPLAY_LIVE) ||
        (info->direction > 0 && info->playhead >= (info->buffer_fill - 1));

    uint8_t *dst = info->frame_buffer + ((size_t)info->write_index * info->frame_size);
    veejay_memcpy(dst, planes[0], len);
    veejay_memcpy(dst + len, planes[1], uv_len);
    veejay_memcpy(dst + len + uv_len, planes[2], uv_len);

    if(info->buffer_fill < info->buffer_length) {
        info->buffer_fill++;
    } else if(info->playhead > 0) {
        info->playhead--;
    }

    info->write_index++;
    if(info->write_index >= info->buffer_length)
        info->write_index = 0;

    if(follow_newest || info->buffer_fill <= 1)
        info->playhead = info->buffer_fill - 1;

    info->playhead = vj_tag_buffer_clampi(info->playhead, 0, info->buffer_fill - 1);
    info->capture_seq++;

    pthread_mutex_unlock(&info->mutex);
}

static int vj_tag_buffer_render_frame(vj_tag *tag, VJFrame *dst)
{
    if(!tag || !tag->info || !dst || !dst->data[0] || !dst->data[1] || !dst->data[2])
        return 0;

    vj_tag_info_t *info = tag->info;
    pthread_mutex_lock(&info->mutex);

    if(!info->frame_buffer || info->buffer_length <= 0 || info->buffer_fill <= 0 ||
       info->mode != VJ_TAG_TRICKPLAY_BUFFER) {
        pthread_mutex_unlock(&info->mutex);
        return 0;
    }

    int transport_owner = 0;
    if(_tag_info && _tag_info->uc && _tag_info->settings &&
       _tag_info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG &&
       _tag_info->uc->sample_id == tag->id) {
        long long cur = _tag_info->settings->current_frame_num;
        if(cur < 0)
            cur = 0;
        if(cur > (long long)(info->buffer_fill - 1))
            cur = (long long)(info->buffer_fill - 1);
        info->playhead = (int)cur;
        transport_owner = 1;
    }

    info->playhead = vj_tag_buffer_clampi(info->playhead, 0, info->buffer_fill - 1);
    int slot = vj_tag_buffer_slot_for(info, info->playhead);
    uint8_t *src = info->frame_buffer + ((size_t)slot * info->frame_size);

    veejay_memcpy(dst->data[0], src, info->y_len);
    veejay_memcpy(dst->data[1], src + info->y_len, info->uv_len);
    veejay_memcpy(dst->data[2], src + info->y_len + info->uv_len, info->uv_len);

    if(!transport_owner && info->speed != 0) {
        info->slow_count++;
        if(info->slow_count >= info->slow) {
            int step = info->speed < 0 ? -info->speed : info->speed;
            if(step < 1)
                step = 1;
            info->slow_count = 0;
            info->playhead += info->direction * step;
            info->playhead = vj_tag_buffer_clampi(info->playhead, 0, info->buffer_fill - 1);
        }
    }

    pthread_mutex_unlock(&info->mutex);
    return 1;
}

int vj_tag_set_buffer_length(int t1, int n_frames)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return 0;

    if(!vj_tag_buffer_supported_type(tag->source_type)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Stream %d type %d does not support trickplay buffering", t1, tag->source_type);
        return 0;
    }

    if(n_frames < 0)
        n_frames = 0;
    if(n_frames > 2160000)
        n_frames = 2160000;
    const int requested_frames = n_frames;

    vj_tag_info_t *info = tag->info;
    pthread_mutex_lock(&info->mutex);

    if(info->frame_buffer) {
        free(info->frame_buffer);
        info->frame_buffer = NULL;
    }

    info->buffer_length = 0;
    info->buffer_fill = 0;
    info->write_index = 0;
    info->playhead = 0;
    info->mode = VJ_TAG_TRICKPLAY_LIVE;
    info->speed = 1;
    info->direction = 1;
    info->slow = 1;
    info->slow_count = 0;
    info->capture_seq = 0;

    if(n_frames > 0) {
        const int width = vj_tag_input ? vj_tag_input->width : 0;
        const int height = vj_tag_input ? vj_tag_input->height : 0;
        if(width <= 0 || height <= 0 || width > INT_MAX / height) {
            pthread_mutex_unlock(&info->mutex);
            return 0;
        }
        int len = width * height;
        int uv_len = vj_tag_input ? vj_tag_input->uv_len : 0;

        if(uv_len <= 0 ||
           (size_t)uv_len > (SIZE_MAX - (size_t)len) / 2u) {
            pthread_mutex_unlock(&info->mutex);
            return 0;
        }
        size_t frame_size = (size_t)len + (2u * (size_t)uv_len);

        const char *policy = NULL;
        const size_t budget = vj_tag_buffer_budget(&policy);
        size_t permitted_frames = budget / frame_size;
        if(permitted_frames > 2160000u)
            permitted_frames = 2160000u;
        if((size_t)n_frames > permitted_frames) {
            n_frames = (int)permitted_frames;
            veejay_msg(VEEJAY_MSG_WARNING,
                       "Stream %d trickplay buffer requested %d frames; clamped to %d (policy=%s budget=%.2fMB frame=%.2fMB)",
                       t1,
                       requested_frames,
                       n_frames,
                       policy,
                       (double)budget / (1024.0 * 1024.0),
                       (double)frame_size / (1024.0 * 1024.0));
        }

        if(n_frames == 0) {
            pthread_mutex_unlock(&info->mutex);
            return 1;
        }

        if((size_t)n_frames > SIZE_MAX / frame_size) {
            pthread_mutex_unlock(&info->mutex);
            return 0;
        }
        const size_t total = frame_size * (size_t)n_frames;

        info->frame_buffer = (uint8_t*) vj_malloc(total);
        if(!info->frame_buffer) {
            pthread_mutex_unlock(&info->mutex);
            return 0;
        }

        info->frame_size = frame_size;
        info->y_len = len;
        info->uv_len = uv_len;
        info->buffer_length = n_frames;
    }

    pthread_mutex_unlock(&info->mutex);
    return 1;
}

int vj_tag_get_buffer_length(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return 0;
    pthread_mutex_lock(&tag->info->mutex);
    int v = tag->info->buffer_length;
    pthread_mutex_unlock(&tag->info->mutex);
    return v;
}

int vj_tag_get_buffer_duration(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return 0;
    pthread_mutex_lock(&tag->info->mutex);
    int v = tag->info->buffer_fill;
    pthread_mutex_unlock(&tag->info->mutex);
    return v;
}

int vj_tag_get_buffer_position(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return 0;
    pthread_mutex_lock(&tag->info->mutex);
    int v = tag->info->playhead;
    pthread_mutex_unlock(&tag->info->mutex);
    return v;
}

int vj_tag_get_buffer_speed(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return 0;
    pthread_mutex_lock(&tag->info->mutex);
    int v = tag->info->speed;
    pthread_mutex_unlock(&tag->info->mutex);
    return v;
}

int vj_tag_get_buffer_direction(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return 0;
    pthread_mutex_lock(&tag->info->mutex);
    int v = tag->info->direction;
    pthread_mutex_unlock(&tag->info->mutex);
    return v;
}

int vj_tag_get_buffer_mode(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return VJ_TAG_TRICKPLAY_LIVE;
    pthread_mutex_lock(&tag->info->mutex);
    int v = tag->info->mode;
    pthread_mutex_unlock(&tag->info->mutex);
    return v;
}

int vj_tag_get_buffer_slow(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return 1;
    pthread_mutex_lock(&tag->info->mutex);
    int v = tag->info->slow;
    pthread_mutex_unlock(&tag->info->mutex);
    return v < 1 ? 1 : v;
}

int vj_tag_buffer_active(int t1)
{
    return vj_tag_get_buffer_length(t1) > 0;
}

int vj_tag_buffer_set_speed(int t1, int speed)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return 0;

    if(speed > MAX_SPEED)
        speed = MAX_SPEED;
    else if(speed < -MAX_SPEED)
        speed = -MAX_SPEED;

    pthread_mutex_lock(&tag->info->mutex);
    if(!tag->info->frame_buffer || tag->info->buffer_length <= 0) {
        pthread_mutex_unlock(&tag->info->mutex);
        return 0;
    }

    tag->info->mode = VJ_TAG_TRICKPLAY_BUFFER;
    tag->info->speed = speed;
    if(speed < 0)
        tag->info->direction = -1;
    else if(speed > 0)
        tag->info->direction = 1;
    tag->info->slow_count = 0;
    if(tag->info->buffer_fill > 0)
        tag->info->playhead = vj_tag_buffer_clampi(tag->info->playhead, 0, tag->info->buffer_fill - 1);
    pthread_mutex_unlock(&tag->info->mutex);
    return 1;
}

int vj_tag_buffer_play_forward(int t1)
{
    int speed = vj_tag_get_buffer_speed(t1);
    if(speed < 0)
        speed = -speed;
    if(speed == 0)
        speed = 1;
    return vj_tag_buffer_set_speed(t1, speed);
}

int vj_tag_buffer_play_reverse(int t1)
{
    int speed = vj_tag_get_buffer_speed(t1);
    if(speed > 0)
        speed = -speed;
    if(speed == 0)
        speed = -1;
    return vj_tag_buffer_set_speed(t1, speed);
}

int vj_tag_buffer_stop(int t1)
{
    return vj_tag_buffer_set_speed(t1, 0);
}

int vj_tag_buffer_set_slow(int t1, int slow)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return 0;
    if(slow < 1)
        slow = 1;
    if(slow > 999)
        slow = 999;
    pthread_mutex_lock(&tag->info->mutex);
    if(!tag->info->frame_buffer || tag->info->buffer_length <= 0) {
        pthread_mutex_unlock(&tag->info->mutex);
        return 0;
    }
    tag->info->slow = slow;
    tag->info->slow_count = 0;
    pthread_mutex_unlock(&tag->info->mutex);
    return 1;
}

int vj_tag_buffer_goto(int t1, int frame)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return 0;
    pthread_mutex_lock(&tag->info->mutex);
    if(!tag->info->frame_buffer || tag->info->buffer_fill <= 0) {
        pthread_mutex_unlock(&tag->info->mutex);
        return 0;
    }
    tag->info->mode = VJ_TAG_TRICKPLAY_BUFFER;
    tag->info->playhead = vj_tag_buffer_clampi(frame, 0, tag->info->buffer_fill - 1);
    tag->info->slow_count = 0;
    pthread_mutex_unlock(&tag->info->mutex);
    return 1;
}

int vj_tag_buffer_skip(int t1, int frames)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->info)
        return 0;
    pthread_mutex_lock(&tag->info->mutex);
    if(!tag->info->frame_buffer || tag->info->buffer_fill <= 0) {
        pthread_mutex_unlock(&tag->info->mutex);
        return 0;
    }
    tag->info->mode = VJ_TAG_TRICKPLAY_BUFFER;
    tag->info->playhead = vj_tag_buffer_clampi(tag->info->playhead + frames, 0, tag->info->buffer_fill - 1);
    tag->info->slow_count = 0;
    pthread_mutex_unlock(&tag->info->mutex);
    return 1;
}

int vj_tag_buffer_get_status(int t1, int *enabled, int *capacity, int *filled, int *position, int *speed, int *direction, int *mode, int *state)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) {
        if(state) *state = VJ_TAG_BUFFER_STATE_UNSUPPORTED;
        return 0;
    }
    if(!tag->info) {
        if(state) *state = vj_tag_buffer_supported_type(tag->source_type) ? VJ_TAG_BUFFER_STATE_OFF : VJ_TAG_BUFFER_STATE_UNSUPPORTED;
        return 0;
    }

    pthread_mutex_lock(&tag->info->mutex);
    if(_tag_info && _tag_info->uc && _tag_info->settings &&
       _tag_info->uc->playback_mode == VJ_PLAYBACK_MODE_TAG &&
       _tag_info->uc->sample_id == tag->id &&
       tag->info->buffer_fill > 0) {
        long long cur = _tag_info->settings->current_frame_num;
        if(cur < 0)
            cur = 0;
        if(cur > (long long)(tag->info->buffer_fill - 1))
            cur = (long long)(tag->info->buffer_fill - 1);
        tag->info->playhead = (int)cur;
    }
    if(enabled) *enabled = tag->info->frame_buffer ? 1 : 0;
    if(capacity) *capacity = tag->info->buffer_length;
    if(filled) *filled = tag->info->buffer_fill;
    if(position) *position = tag->info->playhead;
    if(speed) *speed = tag->info->speed;
    if(direction) *direction = tag->info->direction;
    if(mode) *mode = tag->info->mode;
    if(state) *state = vj_tag_buffer_state_locked(tag);
    pthread_mutex_unlock(&tag->info->mutex);
    return 1;
}

int _vj_tag_new_net(vj_tag *tag, int stream_nr, int w, int h,int f, char *host, int port, int p, int ty );
int _vj_tag_new_yuv4mpeg(vj_tag * tag, int stream_nr, int w, int h, float fps);


extern int  frei0r_get_param_count( void *port);
extern void dummy_rgb_apply(VJFrame *frame, int r, int g, int b);

static uint8_t *_temp_buffer[4]={NULL,NULL,NULL,NULL};
static VJFrame _tmp;
void    vj_tag_free(void)
{
    int i;
    for( i = 0; i < 3 ; i ++ )
    {
        if( _temp_buffer[i] )
            free( _temp_buffer[i] );
        _temp_buffer[i] = NULL;
    }
    
    vj_tag_close_all();

    if( vj_tag_input)
        free(vj_tag_input);

    if( TagHash ) {
        hash_destroy( TagHash );
        TagHash = NULL;
    }
}

static inline void *tag_key(int id) {
    return (void*)(uintptr_t) id;
}


int vj_tag_get_last_tag(void) {
    return last_added_tag;
}

void vj_tag_set_last_tag(int id)
{
    if(id > 0 && vj_tag_exists(id))
        last_added_tag = id;
}

int vj_tag_highest(void)
{
    return this_tag_id;
}

int vj_tag_highest_valid_id(void)
{
    int id = this_tag_id;
    while(!vj_tag_exists(id) ) { // stops at first found
        id --;
        if( id < 1 )
           break;
    }

    return id;
}

unsigned int vj_tag_size(void)
{
    if(recount_hash) {
        sample_count = (unsigned int) hash_count( TagHash );
        recount_hash = 0;
    }
    return sample_count;
}

void vj_tag_set_veejay_t(void *info) {
    _tag_info = (veejay_t*)info;
}

static hash_val_t int_tag_hash(const void *key)
{
    return (hash_val_t)(uintptr_t) key;
}

static int int_tag_compare(const void *key1, const void *key2)
{
    uintptr_t a = (uintptr_t)key1;
    uintptr_t b = (uintptr_t)key2;

    if( a < b ) return -1;
    if( a > b ) return 1;

    return 0;
}

vj_tag *vj_tag_get(int id)
{
    if (id <= 0 || id > this_tag_id) {
        return NULL;
    }

    vj_tag *tag = (vj_tag *) tag_cache[id];

    if (tag && tag->id != id) {
        // silently fix stale cache
        tag_cache[id] = NULL;
        tag = NULL;
    }

    if (!tag) {
        hnode_t *node = hash_lookup(TagHash, tag_key(id));
        if (!node)
            return NULL;

        tag = (vj_tag *) hnode_get(node);

        tag_cache[id] = tag;
    }

    return tag;
}

int vj_tag_put(vj_tag *tag)
{
    if (!tag)
        return 0;

    hnode_t *node = hash_lookup(TagHash, tag_key(tag->id));

    if (!node) {
        node = hnode_create(tag);
        if (!node)
            return -1;

        hash_insert(TagHash, node, tag_key(tag->id));
    } else {
        hnode_put(node, tag);
    }

    return 1;
}

int vj_tag_num_devices(void)
{
#ifdef HAVE_V4L2
    return v4l2_num_devices();
#else
    return 0;
#endif
}

char *vj_tag_scan_devices(void)
{
    const char *default_str = "000000";
    int i;
    int total_len = 0;
    char **device_list = NULL;

#ifdef HAVE_V4L2
    device_list = v4l2_get_device_list();
#endif

    if (device_list == NULL)
        return strdup(default_str);

    for (i = 0; device_list[i] != NULL; i++)
        total_len += strlen(device_list[i]);

    char *n = (char *)vj_calloc(total_len + 6 + 1); // plus null terminate
    if (!n) {
        for (i = 0; device_list[i] != NULL; i++) 
            free(device_list[i]);
        free(device_list);
        return strdup(default_str);
    }

    char header[7];
    snprintf(header, sizeof(header), "%06d", total_len);

    memcpy(n, header, 6);

    char *p = n + 6;
    for (i = 0; device_list[i] != NULL; i++)
    {
        int str_len = strlen(device_list[i]);
        memcpy(p, device_list[i], str_len);
        p += str_len;
        
        free(device_list[i]);
    }
    
    *p = '\0';

    free(device_list);
    return n;
}

int vj_tag_get_width(void) {
    return vj_tag_input->width;
}
int vj_tag_get_height(void) {
    return vj_tag_input->height;
}
int vj_tag_get_uvlen(void) {
    return vj_tag_input->uv_len;
}

static void vj_tag_init_cleanup(void)
{
    for(int i = 0; i < 3; i++) {
        if(_temp_buffer[i]) {
            free(_temp_buffer[i]);
            _temp_buffer[i] = NULL;
        }
    }

    if(vj_tag_input) {
        free(vj_tag_input);
        vj_tag_input = NULL;
    }

    if(TagHash) {
        hash_destroy(TagHash);
        TagHash = NULL;
    }
}

int vj_tag_init(int width, int height, int pix_fmt, int video_driver)
{
    TagHash = hash_create(HASHCOUNT_T_MAX, int_tag_compare, int_tag_hash);
    if(!TagHash) {
        return -1;
    }

    if (width <= 0 || height <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "No video dimensions setup");
        vj_tag_init_cleanup();
        return -1;
    }
    
    vj_tag_input = (vj_tag_data *) vj_calloc(sizeof(vj_tag_data));

    if (vj_tag_input == NULL) {
        veejay_msg(VEEJAY_MSG_ERROR, "Error Allocating Memory for stream data\n");
        vj_tag_init_cleanup();
        return -1;
    }

    int format = get_ffmpeg_pixfmt(pix_fmt);

    VJFrame *tmp = yuv_yuv_template( NULL,NULL,NULL, width,height, format );
    if( tmp == NULL ) {
        vj_tag_init_cleanup();
        return -1;
    }

    vj_tag_input->width = tmp->width;
    vj_tag_input->height = tmp->height;
    vj_tag_input->depth = 3;
    vj_tag_input->pix_fmt = pix_fmt; 

    video_driver_ = video_driver;

    vj_tag_input->uv_len = tmp->uv_len;

    veejay_memset( &_tmp, 0, sizeof(VJFrame));
    
    veejay_memcpy( &_tmp, tmp, sizeof(VJFrame));
    
   _temp_buffer[0] = (uint8_t*) vj_calloc(tmp->len);
   _temp_buffer[1] = (uint8_t*) vj_calloc(tmp->len);
   _temp_buffer[2] = (uint8_t*) vj_calloc(tmp->len);
    if(!_temp_buffer[0] || !_temp_buffer[1] || !_temp_buffer[2]) {
        veejay_msg(VEEJAY_MSG_ERROR, "Error Allocating Memory for stream temp buffers");
        free(tmp);
        vj_tag_init_cleanup();
        return -1;
    }

    veejay_memset( tag_cache,0,sizeof(tag_cache));
    veejay_memset( avail_tag, 0, sizeof(avail_tag));

    char *v4l2threading = getenv( "VEEJAY_V4L2_NO_THREADING" );
    if( v4l2threading ) {
        no_v4l2_threads_ = atoi(v4l2threading);
    }
    else {
        veejay_msg(VEEJAY_MSG_DEBUG, "env VEEJAY_V4L2_NO_THREADING=[0|1] not set");
    }

    free(tmp);

    return 0;
}

void vj_tag_record_init(int w, int h)
{
    /* stream recorders are set up per stream when recording starts; nothing to prepare here */
}

static vj_tag *vj_tag_clone_root(int which_id)
{
    vj_tag *source = vj_tag_get(which_id);
    int guard = 0;

    while(source && source->source_type == VJ_TAG_TYPE_CLONE) {
        if(source->video_channel <= 0 || source->video_channel == source->id)
            return NULL;
        if(++guard >= SAMPLE_MAX_SAMPLES)
            return NULL;
        source = vj_tag_get(source->video_channel);
    }

    return source;
}

static int vj_tag_clone_source_supported(vj_tag *source)
{
    if(!source)
        return 0;

    switch(source->source_type) {
        case VJ_TAG_TYPE_V4L:
        case VJ_TAG_TYPE_VLOOPBACK:
            return 0;
        default:
            return 1;
    }
}

static int _vj_tag_new_clone(vj_tag *tag, int which_id )
{
    vj_tag *source = vj_tag_clone_root(which_id);
    if(!source) {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to resolve clone source stream %d", which_id);
        return 0;
    }

    if(!vj_tag_clone_source_supported(source)) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Stream %d uses capture source type %d and cannot be cloned",
                   source->id,
                   source->source_type);
        return 0;
    }

    char tmp[128];
    snprintf(tmp, sizeof(tmp), "T%d", source->id);
    tag->extra = strdup(tmp);
    if(!tag->extra)
        return 0;

    source->clone++;

    tag->active = 1;
    tag->video_channel = source->id;
    return 1;
}

int _vj_tag_new_net(vj_tag *tag, int stream_nr, int w, int h,int f, char *host, int port, int p, int type )
{
    char tmp[1024];
    if( !host  ) {
        veejay_msg(0, "No hostname given");
        return 0;
    }
    if( port <= 0 ) {
        veejay_msg(0, "Port number %d invalid", port );
        return 0;
    }
    if(stream_nr < 0 || stream_nr > VJ_TAG_MAX_STREAM_IN)
    {
        veejay_msg(0, "Unable to create more network streams (%d reached)",
            VJ_TAG_MAX_STREAM_IN );
         return 0;
    }

    snprintf(tmp,sizeof(tmp), "%s %d", host, port );
    tag->extra = (void*) strdup(tmp);

    return 1;
}

static int _vj_tag_new_v4l2( vj_tag * tag, int stream_nr, int width, int height, int device_num,
            char norm, int palette,int pixfmt, int freq, int channel, int has_composite, int driver)
{
    char refname[100];
    if (stream_nr < 0 || stream_nr > vj_tag_num_devices())
    {
        return 0;
    }
    
    snprintf(refname,sizeof(refname), "/dev/video%d",device_num ); // freq->device_num
#ifdef HAVE_V4L2
    if(  no_v4l2_threads_ ) {
        vj_tag_input->v4l2[stream_nr] = v4l2open( refname, channel, palette,width,height,_tag_info->dummy->fps,_tag_info->dummy->norm );
    } else {
        vj_tag_input->v4l2[stream_nr] = v4l2_thread_new( refname, channel,palette,width,height,_tag_info->dummy->fps,_tag_info->dummy->norm );
    }
    if( !vj_tag_input->v4l2[stream_nr] ) {
        veejay_msg(0, "Unable to open device %d (%s)",device_num, refname );
        return 0;
    }
    snprintf(refname,sizeof(refname), "%d", channel );
    tag->extra = strdup(refname);
    return 1;
#else
    return 0;
#endif
}

#ifdef USE_GDK_PIXBUF
static int _vj_tag_new_picture( vj_tag *tag, int stream_nr, int width, int height, float fps)
{
    if(stream_nr < 0 || stream_nr > VJ_TAG_MAX_STREAM_IN) return 0;
    vj_picture *p = NULL;

    if( vj_picture_probe( tag->source_name ) == 0 )
        return 0;

    p = (vj_picture*) vj_malloc(sizeof(vj_picture));
    if(!p)
        return 0;
    memset(p, 0, sizeof(vj_picture));

    vj_tag_input->picture[stream_nr] = p;

    veejay_msg(VEEJAY_MSG_INFO, "Opened [%s] , %d x %d @ %2.2f fps ",
            tag->source_name,
            width, height, fps );

    return 1;
}
#endif

int _vj_tag_new_yuv4mpeg(vj_tag * tag, int stream_nr, int w, int h, float fps)
{
    if (stream_nr < 0 || stream_nr > VJ_TAG_MAX_STREAM_IN)
        return 0;
    vj_tag_input->stream[stream_nr] = vj_yuv4mpeg_alloc(w, h, fps, _tag_info->pixel_format);

    if(vj_tag_input->stream[stream_nr] == NULL) 
        return 0;

    if(vj_yuv_stream_start_read(vj_tag_input->stream[stream_nr],tag->source_name,w,h ) != 0 )
    {
    veejay_msg(VEEJAY_MSG_ERROR,"Unable to read from %s",tag->source_name);
    vj_yuv4mpeg_free( vj_tag_input->stream[stream_nr] );
    return 0;
    }
    return 1;
}

#ifdef SUPPORT_READ_DV2
int _vj_tag_new_dv1394(vj_tag *tag, int stream_nr, int channel,int quality, editlist *el)
{
   vj_tag_input->dv1394[stream_nr] = vj_dv1394_init( (void*) el, channel,quality);
   if(vj_tag_input->dv1394[stream_nr])
   {
    veejay_msg(VEEJAY_MSG_INFO, "DV1394 ready for capture");
//  vj_dv_decoder_set_audio( vj_tag_input->dv1394[stream_nr], el->has_audio);
    return 1;
   } 
   return 0;
}
#endif

void    *vj_tag_get_dict( int t1 )
{
#ifdef HAVE_FREETYPE
    vj_tag *tag = vj_tag_get(t1);
    if(tag)
        return tag->dict;
#endif
    return NULL;
}

int vj_tag_set_stream_layout( int t1, int stream_id_g, int screen_no_b, int value )
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return 0;

    if( screen_no_b >= 0 ) {
        tag->color_b = screen_no_b;
    }

    if( stream_id_g > 0 ) {
        if( vj_tag_exists(stream_id_g) ) {
            tag->color_g = stream_id_g;
        }
    }

    if( value >= 0 ) {
        if( value > 7 )
            value = 7;
        tag->color_r = value;
    }
    return 1;
}

int vj_tag_generator_set_arg(int t1, int *values)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !values)
        return 0;
    if(tag->generator) {
        int i;
#pragma omp simd
	for( i = 0; i < 16; i ++ ) {
            tag->genargs[i] = values[i];
        }
        return 1;
    }
    return 0;
}

int vj_tag_stream_set_arg(int t1, int *values)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !values)
        return 0;

    if(tag->generator)
        return vj_tag_generator_set_arg(t1, values);

    return vj_cali_set_args(tag, values);
}

int vj_tag_get_transition_shape(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return 0;
    return tag->transition_shape;
}

int vj_tag_get_transition_length(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return 0;

    int transition_length = tag->transition_length;
    if( transition_length > tag->n_frames )
        transition_length = tag->n_frames;

    return transition_length;
}

int vj_tag_get_transition_active(int t1) 
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return 0;
    return tag->transition_active;
}

void vj_tag_set_transition_shape(int t1, int shape) 
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return;
    tag->transition_shape = shape;
}

void vj_tag_set_transition_length(int t1, int length) 
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return;

    int transition_length = length;
    if( transition_length < 0)
        transition_length = 0;

    if( transition_length > tag->n_frames ) {
        transition_length = tag->n_frames;
    }

    tag->transition_length = transition_length;
}

void vj_tag_set_transition_active(int t1, int status)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return;
    tag->transition_active = status;

    if( tag->transition_active == 1 ) {
        if( tag->transition_length <= 0 || tag->transition_length > tag->n_frames ) {
            vj_tag_set_transition_length( t1, tag->n_frames );
        }
    }
}

int vj_tag_generator_get_args(int t1, int *args, int *n_args, int *fx_id)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return 0;
    if(tag->generator) {
        vevo_property_get(tag->generator, "HOST_id", 0, fx_id );
        int i;
        int n = plug_instance_get_num_parameters( tag->generator );
        for( i = 0; i < n; i ++ ) {
            args[i] = tag->genargs[i];
        }
        *n_args = n;

        return 1;
    }
    return 0;
}

int vj_tag_stream_get_args(int t1, int *args, int *n_args, int *fx_id)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return 0;

    if(tag->generator)
        return vj_tag_generator_get_args(t1, args, n_args, fx_id);

    return vj_cali_get_args(tag, args, n_args, fx_id);
}

void    *vj_tag_get_macro(int t1) {
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return NULL;
    return tag->macro;
}   

int vj_tag_set_stream_color(int t1, int r, int g, int b)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return 0;
    
    tag->color_r = r;
    tag->color_g = g;
    tag->color_b = b;
/*
    if( tag->generator ) {
        plug_set_parameter( tag->generator, 0,1,&r );
        plug_set_parameter( tag->generator, 1,1,&g );
        plug_set_parameter( tag->generator, 2,1,&b );
    }
*/
    return 1;
}

int vj_tag_get_stream_color(int t1, int *r, int *g, int *b )
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return 0;
    if(tag->source_type != VJ_TAG_TYPE_COLOR)
        return 0;

    *r = tag->color_r;
    *g = tag->color_g;
    *b = tag->color_b;

    return 1;
}

static void _recyle_id(int id) {
    int next_tail = avail_tail + 1;
    if (next_tail >= SAMPLE_MAX_SAMPLES) {
        next_tail = 0;
    }

    if (next_tail != avail_head) {
        avail_tag[avail_tail] = id;
        avail_tail = next_tail;
    }
}

static int _new_id(void)
{
    int id;
    if (avail_head != avail_tail)
    {
        id = avail_tag[avail_head++];

        if (avail_head >= SAMPLE_MAX_SAMPLES)
            avail_head = 0;
    }
    else
    {
        if (!this_tag_id)
            this_tag_id = 1;

        id = this_tag_id++;
    }
    return id;
}

// for network, filename /channel is passed as host/port num
int vj_tag_new(int type, char *filename, int stream_nr, editlist * el, int pix_fmt, int channel , int extra , int has_composite)
{
    int i, j;
    int palette;
    int id = 0;
    int n;
    int w = _tag_info->effect_frame1->width;
    int h = _tag_info->effect_frame1->height;
    float fps = _tag_info->effect_frame1->fps;

    vj_tag *tag;
    
    if( this_tag_id == 0)
    {
        this_tag_id = 1; // first tag
    }
    n = this_tag_id;
    /* see if we are already using the source */
    if( type == VJ_TAG_TYPE_NET || type == VJ_TAG_TYPE_MCAST )
    {
    if(net_already_opened( filename,n, channel ))
    {
        veejay_msg(0, "There is already a unicast connection to %s: %d", filename, channel );
        return -1;
    }
    }
    tag = (vj_tag *) vj_calloc(sizeof(vj_tag));
    if(!tag)
    {
        veejay_msg(0, "Memory allocation error");
        return -1;
    }

    tag->source_name = (char *) vj_calloc(sizeof(char) * SOURCE_NAME_LEN);
    if (!tag->source_name)
    {
        free(tag);
        veejay_msg(0, "Memory allocation error");
        return -1;
    }

    sample_eff_chain *fx_chain = (sample_eff_chain*) vj_calloc(sizeof(sample_eff_chain) * SAMPLE_MAX_EFFECTS );
    if(!fx_chain) {
        free(tag->source_name);
        free(tag);
        return -1;
    }

    id = _new_id();
    tag->main_fx = fx_chain;
    tag->id = id;
    tag->extra = NULL;
    tag->next_id = 0;
    tag->nframes = 0;
    tag->video_channel = channel;
    tag->source_type = type;
    tag->index = stream_nr;
    tag->active = 0;
    tag->n_frames = 50;
    tag->loop_stat_stop = 1;
    tag->sequence_num = 0;
    tag->encoder_format = 0;
    tag->encoder_active = 0;
    tag->encoder_max_size = 0;
    tag->encoder_width = 0;
    tag->encoder_height = 0;
    tag->method_filename = (filename == NULL ? NULL :strdup(filename));
    tag->encoder_total_frames_recorded = 0;
    tag->encoder_frames_recorded = 0;
    tag->encoder_frames_to_record = 0;
    tag->source = 0;
    tag->fader_active = SAMPLE_FADER_OFF;
    tag->fader_val = 0.0;
    tag->fade_method = 0;
    tag->fade_alpha = 0;
    tag->fade_entry = -1;
    tag->fade_kf = NULL;
    tag->fade_kf_status = 0;
    tag->fade_kf_type = 0;
    tag->fade_kf_audio_mode = VJ_CHAIN_FADE_AUDIO_OFF;
    tag->fade_kf_audio_source = VJ_CHAIN_FADE_AUDIO_LEVEL;
    tag->fade_kf_audio_amount = 0;
    vj_fx_transport_init(&tag->fx_transport);
    tag->fader_inc = 0.0;
    tag->fader_direction = 0;
    tag->selected_entry = 0;
    tag->depth = 0;
    tag->effect_toggle = 1; /* same as for samples */
    tag->color_r = 0;
    tag->color_g = 0;
    tag->color_b = 0;
    tag->opacity = 0;
    tag->priv = NULL;
    tag->subrender = 1;
    tag->transition_length = 25;
    vj_cali_default_args(tag->genargs);
    tag->info = vj_tag_info_new();
    if(!tag->info)
        goto TAG_NEW_FAILED;

    if(type == VJ_TAG_TYPE_AVFORMAT )
        tag->priv = avformat_thread_allocate(_tag_info->effect_frame1);

    palette = get_ffmpeg_pixfmt( pix_fmt );
    
    switch (type) {
        case VJ_TAG_TYPE_V4L:
            snprintf(tag->source_name,SOURCE_NAME_LEN, "%s", filename );
        
            if (!_vj_tag_new_v4l2( tag,
                     stream_nr,w,h,
                     extra, // device num
                     el->video_norm,
                     palette,
                     pix_fmt,
                     0,
                     channel,
                     has_composite,
                     video_driver_ ))
            {
                veejay_msg(0, "Unable to open capture stream '%dx%d' (norm=%c,format=%x,device=%d,channel=%d)", w,h,el->video_norm, pix_fmt, extra,channel );
                goto TAG_NEW_FAILED;
            }
            break;
        case VJ_TAG_TYPE_MCAST:
        case VJ_TAG_TYPE_NET:
            snprintf(tag->source_name,SOURCE_NAME_LEN, "%s", filename );
            if( _vj_tag_new_net( tag,stream_nr, w,h,pix_fmt, filename, channel ,palette,type) != 1 ) {
                goto TAG_NEW_FAILED;
            }
    break;
    case VJ_TAG_TYPE_SHM:
        snprintf(tag->source_name, SOURCE_NAME_LEN, "Shared Memory %d", channel);
        tag->priv = vj_tag_shm_state_new(channel, w, h, pix_fmt);
        if(!tag->priv) {
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to attach shared-memory source %d", channel);
            goto TAG_NEW_FAILED;
        }
        tag->active = 1;
        break;
    case VJ_TAG_TYPE_AVFORMAT:
        snprintf(tag->source_name,SOURCE_NAME_LEN, "%s", filename );
        if(!avformat_thread_start(tag, _tag_info->effect_frame1)) {
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to start thread");
            goto TAG_NEW_FAILED;
        }
        break;
    case VJ_TAG_TYPE_NDI:
        snprintf(tag->source_name, SOURCE_NAME_LEN, "%s", filename ? filename : "");
        {
            /* NDI audio is delivered as 16-bit PCM in the format audio playback was opened with */
            int ndi_arate = (_tag_info->dummy && _tag_info->dummy->arate > 0) ? _tag_info->dummy->arate : 48000;
            int ndi_achans = (_tag_info->dummy && _tag_info->dummy->achans > 0) ? _tag_info->dummy->achans : 2;
            if(el && el->has_audio && el->audio_rate > 0 && el->audio_chans > 0) {
                ndi_arate = (int) el->audio_rate;
                ndi_achans = el->audio_chans;
                if(el->audio_bits != 16)
                    veejay_msg(VEEJAY_MSG_WARNING,
                               "NDI audio is 16-bit, project audio is %d-bit; NDI audio will not play correctly",
                               el->audio_bits);
            }
            tag->priv = vj_ndi_receiver_create(tag->source_name, w, h, fps, ndi_arate, ndi_achans);
        }
        if(!tag->priv) {
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to open NDI source '%s'", tag->source_name);
            goto TAG_NEW_FAILED;
        }
        tag->active = 1;
        break;
    case VJ_TAG_TYPE_DV1394:
#ifdef SUPPORT_READ_DV2
    snprintf(tag->source_name, SOURCE_NAME_LEN,"dv1394 %d", channel);
    if( _vj_tag_new_dv1394( tag, stream_nr,channel,1,el ) == 0 )
    {
        veejay_msg(VEEJAY_MSG_ERROR, "error opening dv1394 %d", channel);
        goto TAG_NEW_FAILED;
    }
    tag->active = 1;
    break;
#else
    veejay_msg(VEEJAY_MSG_DEBUG, "libdv not enabled at compile time");
    goto TAG_NEW_FAILED;
#endif
#ifdef USE_GDK_PIXBUF
    case VJ_TAG_TYPE_PICTURE:
    snprintf(tag->source_name,SOURCE_NAME_LEN, "%s", filename);
    if( _vj_tag_new_picture(tag, stream_nr, w, h, fps) != 1 ) {
        goto TAG_NEW_FAILED;
    }
    break;
#endif
    case VJ_TAG_TYPE_CALI:
    snprintf(tag->source_name,SOURCE_NAME_LEN,"%s",filename);
    if(vj_cali_tag_new( tag,stream_nr,w,h) != 1 ) {
        goto TAG_NEW_FAILED;
    }
    break;
    case VJ_TAG_TYPE_YUV4MPEG:
    snprintf(tag->source_name,SOURCE_NAME_LEN, "%s", filename);
    if (_vj_tag_new_yuv4mpeg(tag, stream_nr, w,h,fps) != 1)
    {
        goto TAG_NEW_FAILED;
    }
    tag->active = 1;
    break;
    case VJ_TAG_TYPE_GENERATOR:

    snprintf(tag->source_name,SOURCE_NAME_LEN, "[GEN %d]", channel);

    if( channel == -1 && filename == NULL ) {
        int total = 0;
        int agen = plug_find_generator_plugins( &total, 0 );
        
        if( agen >= 0 ) {
            channel = agen;
        }
    }

    if(channel >= 0 || filename != NULL)  {
        if( filename != NULL ) {
            channel = plug_get_idx_by_so_name( filename );
            if( channel == -1 ) {
                channel = plug_get_idx_by_name( filename );
                if( channel == - 1) {
                    veejay_msg(0, "'%s' not found",filename );
                    goto TAG_NEW_FAILED;
                }
            }
        }

        int foo_arg  = vj_shm_get_id();

        if( extra != 0 ) //@ vj_shm_set_id is a hack 
            vj_shm_set_id( extra );

        tag->generator = plug_activate(channel);
        if( tag->generator == NULL ) {
            veejay_msg(0, "Unable to load selected generator");
            goto TAG_NEW_FAILED;
        }

        int vj_plug_id = 500 + channel; 
        vevo_property_set(tag->generator, "HOST_id",VEVO_ATOM_TYPE_INT, 1, &vj_plug_id );

        if(tag->generator != NULL) {
            vj_shm_set_id( foo_arg );

            if( plug_get_num_input_channels( channel ) > 0 ||
                plug_get_num_output_channels( channel ) == 0 ) {
                    veejay_msg(0, "Plug '%s' is not a generator", filename);
                    plug_deactivate(tag->generator);
                    free(tag->source_name);
                    if(tag->method_filename) 
                        free(tag->method_filename);
                    vj_tag_info_release(tag);
                    free(tag);
                    free(fx_chain);
                    return -1;
            }
            int tmp = 0;
            
            plug_get_parameters( tag->generator, tag->genargs, &tmp);   
            
            if (filename != NULL) {
                snprintf(tag->source_name, SOURCE_NAME_LEN, "%s", filename);
            }
        }
        else {
            goto TAG_NEW_FAILED;
        }
    }
    break;

    case VJ_TAG_TYPE_COLOR:

    snprintf(tag->source_name, SOURCE_NAME_LEN, "[solid %d]", tag->id );
/*  
    if( channel == -1 ) {
        int total = 0;
        int agen = plug_find_generator_plugins( &total, 0 );
        
        if( agen >= 0 ) {
            char *plugname = plug_get_name( agen );
            channel = agen;
            veejay_msg(VEEJAY_MSG_DEBUG, "first available generator '%s' at index %d",plugname, agen );
            free(plugname);
        }
        else {
            veejay_msg(VEEJAY_MSG_WARNING, "No generator plugins found. Using built-in");
        }
    }
    
    if( channel >= 0 ) {
        tag->generator = plug_activate( channel );
        if( tag->generator ) {
            char *plugname = plug_get_name( channel );
            if( plug_get_num_input_channels( channel ) > 0 ||
                plug_get_num_output_channels( channel ) != 1 ) {
                veejay_msg(0, "Plug '%s' is not a generator", plugname);
                plug_deactivate(tag->generator);
                free(tag->source_name );
                free(tag);
                return -1;
            }
            veejay_msg(VEEJAY_MSG_DEBUG, "Using plug '%s' to generate frames for this stream",plugname);
            strcpy( tag->source_name, plugname );
            free(plugname);
        } else {
            veejay_msg(VEEJAY_MSG_ERROR, "Failed to initialize generator");
            free(tag->source_name);
            vj_tag_info_release(tag);
            free(tag);
            return -1;
        }
    }*/

    tag->active = 1;
    break;
    case VJ_TAG_TYPE_CLONE:
        if(_vj_tag_new_clone(tag, channel) == 0) {
            goto TAG_NEW_FAILED;
        }
        snprintf(tag->source_name, SOURCE_NAME_LEN, "[clone of %d]", tag->video_channel);
        break;
    default:
        veejay_msg(0, "Stream type %d invalid", type );
        goto TAG_NEW_FAILED;
    }

    vj_tag_get_by_type( tag->id, tag->source_type, tag->descr);

    for (i = 0; i < SAMPLE_MAX_EFFECTS; i++)
    {
        tag->effect_chain[i] = &fx_chain[i];
        tag->effect_chain[i]->effect_id = -1;
        tag->effect_chain[i]->e_flag = 0;
        tag->effect_chain[i]->beat_flag = 0;
        tag->effect_chain[i]->beat_param_mask = SAMPLE_BEAT_PARAM_MASK_ALL;
        tag->effect_chain[i]->speed = INT_MAX;
        tag->effect_chain[i]->volume = 0;
        tag->effect_chain[i]->a_flag = 0;
        tag->effect_chain[i]->channel = 0;
        tag->effect_chain[i]->source_type = 1;
        tag->effect_chain[i]->is_rendering = 0; 
        for (j = 0; j < SAMPLE_MAX_PARAMETERS; j++) {
            tag->effect_chain[i]->arg[j] = 0;
        }
        tag->effect_chain[i]->kf_status = 0;
        tag->effect_chain[i]->kf_type = 0;
        tag->effect_chain[i]->is_rendering = 1;
        tag->effect_chain[i]->kf = vpn( VEVO_ANONYMOUS_PORT );
    }
    if (vj_tag_put(tag) <= 0)   
    {
        veejay_msg(0, "Unable to store stream %d - Internal Error", tag->id);
        goto TAG_NEW_FAILED;
    }
    last_added_tag = tag->id; 
    this_tag_id++;

#ifdef HAVE_FREETYPE
    tag->dict = vpn(VEVO_ANONYMOUS_PORT );
#endif

    tag->macro = vj_macro_new();

    tag_cache[ tag->id ] = (void*) tag;
    recount_hash = 1;

   return (int)(tag->id);

TAG_NEW_FAILED:

    veejay_msg(0, "Failed to open stream");

    if(tag->source_type == VJ_TAG_TYPE_CLONE && tag->video_channel > 0) {
        vj_tag *source = vj_tag_get(tag->video_channel);
        if(source && source->clone > 0)
            source->clone--;
    }

    if(tag->source_type == VJ_TAG_TYPE_NDI && tag->priv) {
        vj_ndi_receiver_destroy((vj_ndi_receiver*)tag->priv);
        tag->priv = NULL;
    }
    if(tag->source_type == VJ_TAG_TYPE_SHM && tag->priv) {
        vj_tag_shm_state_free((vj_tag_shm_state*)tag->priv);
        tag->priv = NULL;
    }

    if(tag->extra) {
        free(tag->extra);
        tag->extra = NULL;
    }

    if(tag->source_name)
        free(tag->source_name);
    if(tag->method_filename) 
        free(tag->method_filename);
    
    // TODO: add guards on close path/refactor streams and merge into libsample            
    // the tag node was created before and now, creating the stream failed ...
    // should actually use vj_tag_del, but that needs a bunch of NULL guards on the various stream types
    hnode_t *node = hash_lookup(TagHash, tag_key(id));
    if (node) {
        hash_delete(TagHash, node);
        hnode_destroy(node);
    }

    tag_cache[id] = NULL;

    _recyle_id(id);

    vj_tag_info_release(tag);

    free(fx_chain);

    free(tag);
                
    return -1;
}

int vj_tag_exists(int id)
{
    if (id <= 0)
        return 0;
    if (!vj_tag_get(id))
        return 0;
    return 1;
}

int vj_tag_clear_chain(int id)
{
    int i = 0;
    for (i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
    if (vj_tag_chain_remove(id, i) == -1)
        return -1;
    }
    return 1;
}

int vj_tag_verify_delete(int id, int type )
{
    int i,j;
    int n = vj_tag_highest();

    for( i = 1; i <= n; i ++ )
    {
        vj_tag *s = vj_tag_get(i);

        if(s)
        {
            for( j = 0 ; j < SAMPLE_MAX_EFFECTS; j ++ )
            {
                if(s->effect_chain[j]->channel == id &&
                   s->effect_chain[j]->source_type == type )
                {
                    s->effect_chain[j]->channel = i;
                    s->effect_chain[j]->source_type = 1;
                }
            }
        }
    }

    n = sample_highest();
    for( i = 1; i <= n; i ++ )
    {
        sample_info *s = sample_get(i);
        if(s)
        {
            for( j = 0 ; j < SAMPLE_MAX_EFFECTS; j ++ )
            {
                if(s->effect_chain[j]->channel == id &&
                   s->effect_chain[j]->source_type == type )
                {
                    s->effect_chain[j]->channel = i;
                    s->effect_chain[j]->source_type = 0;
                }
            }
        }
    }

    return 1;
}

static void vj_tag_close_encoder_resources(vj_tag *tag);

static int vj_tag_del_internal_ex(vj_tag *tag, int skip_cleanup, int recycle_id)
{
    if(!tag)
        return 0;

    int old_id = tag->id;

#ifdef HAVE_FREETYPE
    vj_font_dictionary_destroy(_tag_info->font ,tag->dict);
    tag->dict = NULL;
#endif
    
    /* stop streaming in first */
    switch(tag->source_type) {
    case VJ_TAG_TYPE_CLONE:
        {
            int t2 = tag->video_channel;
            vj_tag *tag2 = vj_tag_get( t2 );
            if( tag2 ) {
                if(tag2->clone > 0 )
                    tag2->clone --;
            }
        }
        break;
    case VJ_TAG_TYPE_V4L: 
#ifdef HAVE_V4L2
        if( no_v4l2_threads_ ) {
            v4l2_close( vj_tag_input->v4l2[tag->index]);
        } else {
            v4l2_thread_stop( v4l2_thread_info_get(vj_tag_input->v4l2[tag->index]));
        }
        vj_tag_input->v4l2[tag->index] = NULL;
#endif
    
        break;
     case VJ_TAG_TYPE_YUV4MPEG: 
        veejay_msg(VEEJAY_MSG_INFO,"Closing yuv4mpeg file %s (Stream %d)",
            tag->source_name,tag->id);
        vj_yuv_stream_stop_read(vj_tag_input->stream[tag->index]);
//      vj_yuv4mpeg_free( vj_tag_input->stream[tag->index]);
        vj_tag_input->stream[tag->index] = NULL;
     break;
     case VJ_TAG_TYPE_AVFORMAT:
        avformat_thread_stop(tag);
     break;
     case VJ_TAG_TYPE_NDI:
        vj_ndi_receiver_destroy((vj_ndi_receiver*)tag->priv);
        tag->priv = NULL;
     break;
     case VJ_TAG_TYPE_SHM:
        vj_tag_shm_state_free((vj_tag_shm_state*)tag->priv);
        tag->priv = NULL;
     break;
#ifdef SUPPORT_READ_DV2
      case VJ_TAG_TYPE_DV1394:
        vj_dv1394_close( vj_tag_input->dv1394[tag->index] );
        vj_tag_input->dv1394[tag->index] = NULL;
        break;
#endif
#ifdef USE_GDK_PIXBUF
    case VJ_TAG_TYPE_PICTURE:
        veejay_msg(VEEJAY_MSG_INFO, "Closing picture stream %s", tag->source_name);
        vj_picture *pic = vj_tag_input->picture[tag->index];
        if(pic)
        {
            vj_picture_cleanup( pic->pic );
            free( pic );
        }
        vj_tag_input->picture[tag->index] = NULL;
        break;
#endif
    case VJ_TAG_TYPE_CALI:
        vj_cali_tag_free(tag->index);
        break;
    case VJ_TAG_TYPE_MCAST:
    case VJ_TAG_TYPE_NET:
        net_thread_stop(tag);
        break;
    case VJ_TAG_TYPE_COLOR:
        break;
    case VJ_TAG_TYPE_GENERATOR:
        if( tag->generator ) {
            plug_deactivate( tag->generator );
        }
        tag->generator = NULL;
        break;
    }
  
    vj_tag_chain_free(old_id, 1);

    vj_cali_free_capture(tag);
    if(tag->extra) free(tag->extra);

    tag->extra = NULL;

    if(!skip_cleanup && (tag->encoder || tag->encoder_file))
        vj_tag_close_encoder_resources(tag);

    if(tag->source_name) {
        free(tag->source_name);
        tag->source_name = NULL;
    }
    
    if(tag->method_filename) 
    {
        free(tag->method_filename);
        tag->method_filename = NULL;
    }

    for (int i = 0; i < SAMPLE_MAX_EFFECTS; i++)  {
        if(tag->effect_chain[i] && tag->effect_chain[i]->kf) {
            vpf(tag->effect_chain[i]->kf);
            tag->effect_chain[i]->kf = NULL;
        }
    }

    if(tag->fade_kf) {
       vpf(tag->fade_kf);
       tag->fade_kf = NULL;
    }

    if(tag->main_fx) {
       free(tag->main_fx);
       tag->main_fx = NULL;
    }

    if(tag->macro) {
        vj_macro_free(tag->macro);
        tag->macro = NULL;
    }

    vj_tag_info_release(tag);

    tag->id = 0;

    if(old_id >= 0 && old_id < SAMPLE_MAX_SAMPLES)
        tag_cache[old_id] = NULL;

    if(recycle_id && old_id > 0 && old_id < SAMPLE_MAX_SAMPLES)
        _recyle_id(old_id);
    
    free(tag);
   

    return 1;
}

int vj_tag_del_internal(vj_tag *tag, int skip_cleanup)
{
    return vj_tag_del_internal_ex(tag, skip_cleanup, 1);
}

void vj_tag_sanity_scan(void) {
    
    hscan_t hs;
    hnode_t *node;

    hash_scan_begin(&hs, TagHash);

    while ((node = hash_scan_next(&hs))) {
        vj_tag *tag = (vj_tag*) hnode_get(node);
        if(!tag)
            continue;

        for(int i = 0; i < SAMPLE_MAX_EFFECTS; i ++ ) {
            if (!tag->effect_chain[i])
                continue;
            int pm = tag->effect_chain[i]->source_type;
            int using_id = tag->effect_chain[i]->channel;
            
            if( pm == 0 ) {
                if(!sample_exists(using_id)) {
                    tag->effect_chain[i]->channel = tag->id;
                }
            }
            else {
                if(!vj_tag_exists(using_id)) {
                    int any_tag = vj_tag_get_last_tag();
                    if(any_tag == 0) {
                        tag->effect_chain[i]->source_type = 0;
                        tag->effect_chain[i]->channel = tag->id;
                    }
                    else {
                        tag->effect_chain[i]->channel = any_tag;
                    }
                }
            }

        }    
    }
}

void vj_tag_find_refs_and_delete(int source_type, int id) {
    
    hscan_t hs;
    hnode_t *node;

    hash_scan_begin(&hs, TagHash);

    while ((node = hash_scan_next(&hs))) {
        vj_tag *tag = (vj_tag *) hnode_get(node);
        if(!tag)
           continue; // safety

        for(int i = 0; i < SAMPLE_MAX_EFFECTS; i ++ ) {
            if (!tag->effect_chain[i])
                continue;
            int pm = tag->effect_chain[i]->source_type;
            int using_id = tag->effect_chain[i]->channel; // FIXME
            if( pm == source_type && using_id == id ) {
                tag->effect_chain[i]->channel = tag->id; // point to self!
            }
        }
    }
}

int vj_tag_del(int id, int skip_cleanup)
{
    vj_tag *tag = vj_tag_get(id);
    if (!tag)
        return 0;

    if(tag->clone > 0) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "Cannot delete stream %d while %d clone%s depend on it",
                   id,
                   tag->clone,
                   tag->clone == 1 ? "" : "s");
        return 0;
    }

    vj_tag_find_refs_and_delete(1, id);
    sample_find_refs_and_delete(1, id);

    hnode_t *node = hash_lookup(TagHash, tag_key(id));
    if (node) {
        hash_delete(TagHash, node);
        hnode_destroy(node);
    }

    vj_tag_del_internal_ex(tag, skip_cleanup, 1);

    recount_hash = 1;

    return 1;
}

void vj_tag_close_all(void)
{
    if (!TagHash)
        return;

    hscan_t hs;
    hnode_t *node;

    hash_scan_begin(&hs, TagHash);

    while ((node = hash_scan_next(&hs))) {
        vj_tag *tag = (vj_tag *) hnode_get(node);
        hash_scan_delete(TagHash, node);

        vj_tag_del_internal_ex(tag, 0, 0);

        hnode_destroy(node);
    }

    veejay_memset(avail_tag, 0, sizeof(avail_tag));
    veejay_memset(tag_cache, 0, sizeof(tag_cache));
    avail_head = 0;
    avail_tail = 0;
    this_tag_id = 0;
    last_added_tag = 0;

    hash_free_nodes(TagHash);

    recount_hash = 1;
}

int vj_tag_get_n_frames(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return 0;
    return tag->n_frames;   
}

int vj_tag_set_n_frames( int t1, int n )
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return 0;
    tag->n_frames = n;
    return 1;
}

sample_eff_chain    **vj_tag_get_effect_chain(int t1)
{
    vj_tag * tag = vj_tag_get(t1);
    if(tag == NULL)
        return NULL;
    return tag->effect_chain;
}

int vj_tag_get_effect(int t1, int position)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    if (tag->effect_chain[position]->e_flag == 0)
        return -1;
    return tag->effect_chain[position]->effect_id;
}
void *vj_tag_get_plugin(int t1, int position, void *instance)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return NULL;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return NULL;

    if( instance != NULL )
        tag->effect_chain[position]->fx_instance = instance;

    return tag->effect_chain[position]->fx_instance;
}


float vj_tag_get_fader_val(int t1) {
   vj_tag *tag = vj_tag_get(t1);
   if(!tag) return -1;
   return tag->fader_val;
}
void vj_tag_set_fade_method(int t1, int method)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return;
    tag->fade_method = method;
}
void vj_tag_set_fade_alpha(int t1, int alpha)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return;
    tag->fade_alpha = alpha;
}

void vj_tag_set_fade_entry(int t1, int entry)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return;
    tag->fade_entry = entry;
}


int vj_tag_set_description(int t1, char *description)
{
    if(!description)
        return 0;

    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return 0;

    if(description[0] == '\0')
        snprintf(tag->descr, TAG_MAX_DESCR_LEN, "%s", "Untitled");
    else
        snprintf(tag->descr, TAG_MAX_DESCR_LEN, "%s", description);

    return 1;
}

int vj_tag_get_description( int t1, char *description )
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return 0;
    snprintf( description ,TAG_MAX_DESCR_LEN, "%s", tag->descr );
    return 1;
}
int vj_tag_get_fade_alpha( int t1, int alpha)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return 0;
    return tag->fade_alpha;
}

int vj_tag_set_manual_fader(int t1, int value )
{
  vj_tag *tag = vj_tag_get(t1);
  if(!tag) return -1;
  tag->fader_active = SAMPLE_FADER_MANUAL;
  tag->fader_inc = 0.0;
  tag->fader_val = (float)value;
  if(tag->effect_toggle == 0) 
      tag->effect_toggle = 1;
  return 1;
}

float vj_tag_get_fader_inc(int t1) {
  vj_tag *tag = vj_tag_get(t1);
  if(!tag) return -1;
  return (tag->fader_inc);
}

int vj_tag_reset_fader(int t1) {
  vj_tag *tag = vj_tag_get(t1);
  if(!tag) return -1;
  tag->fader_active = SAMPLE_FADER_OFF;
  tag->fader_inc = 0.0;
  return 1;
}

int vj_tag_set_fader_val(int t1, float val) {
  vj_tag *tag = vj_tag_get(t1);
  if(!tag) return -1;
  tag->fader_val = val;
  return 1;
}

int vj_tag_get_fader_active(int t1) {
   vj_tag *tag = vj_tag_get(t1);
   if(!tag) return -1;
   return (tag->fader_active);
}
int vj_tag_get_fade_entry(int t1) {
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    return tag->fade_entry;
}

int vj_tag_get_fade_method(int t1) {
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    return tag->fade_method;
}
int vj_tag_get_fader_direction(int t1) {
   vj_tag *tag = vj_tag_get(t1);
   if(!tag) return -1;
   if( tag->fader_active == 0 )
       return 0; // no direction
   return (tag->fader_direction);
}

int vj_tag_apply_fader_inc(int t1) {
  vj_tag *tag = vj_tag_get(t1);
  if(!tag) return -1;
  tag->fader_val += tag->fader_inc;
  if(tag->fader_val > 255.0f ) tag->fader_val = 255.0f;
  if(tag->fader_val < 0.0f) tag->fader_val = 0.0f;
  return (int) tag->fader_val;
}

int vj_tag_set_fader_active(int t1, int nframes , int direction) {
  vj_tag *tag = vj_tag_get(t1);
  if(!tag) return -1;
  if(nframes <= 0) return -1;
  tag->fader_active = SAMPLE_FADER_LINEAR;
  if(direction<0)
    tag->fader_val = 255.0f;
  else
    tag->fader_val = 0.0f;
  tag->fader_inc = (float) (255.0f / (float)nframes );
  tag->fader_direction = direction;
  tag->fader_inc *= direction;
  if(tag->effect_toggle == 0 )
    tag->effect_toggle = 1;
  return 1;
}

static int vj_tag_chain_fade_clamp255(int v)
{
    if(v < 0) return 0;
    if(v > 255) return 255;
    return v;
}

void *vj_tag_chain_fade_alloc_kf(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return NULL;
    if(!tag->fade_kf)
        tag->fade_kf = vpn(VEVO_ANONYMOUS_PORT);
    return tag->fade_kf;
}

vj_fx_transport_t *vj_tag_get_fx_transport(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return NULL;
    return &tag->fx_transport;
}

long long vj_tag_fx_frame(int t1, long long n_frame)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return n_frame;
    return vj_fx_transport_frame(&tag->fx_transport, n_frame);
}

int vj_tag_fx_transport_range(int t1, long long *start, long long *end)
{
    int length;
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return 0;
    length = vj_tag_buffer_active(t1) ? vj_tag_get_buffer_duration(t1) : tag->n_frames;
    if(length < 1)
        length = 1;
    *start = 0;
    *end = (long long) (length - 1);
    return 1;
}

void *vj_tag_get_chain_fade_kf_port(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return NULL;
    return tag->fade_kf;
}

int vj_tag_chain_fade_set_kf_status(int t1, int status, int type)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;

    if(status) {
        if(!tag->fade_kf)
            tag->fade_kf = vpn(VEVO_ANONYMOUS_PORT);
        tag->fade_kf_status = 1;
        tag->fade_kf_type = type;
        tag->fader_active = SAMPLE_FADER_CURVE;
        tag->fader_inc = 0.0f;
        if(tag->effect_toggle == 0)
            tag->effect_toggle = 1;
    } else {
        tag->fade_kf_status = 0;
        if(tag->fader_active == SAMPLE_FADER_CURVE)
            tag->fader_active = SAMPLE_FADER_OFF;
    }

    return 1;
}

int vj_tag_chain_fade_get_kf_status(int t1, int *type)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return 0;
    if(type) *type = tag->fade_kf_type;
    return tag->fade_kf_status;
}

int vj_tag_chain_fade_clear_kf(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    if(tag->fade_kf) {
        vpf(tag->fade_kf);
        tag->fade_kf = NULL;
    }
    tag->fade_kf_status = 0;
    tag->fade_kf_type = 0;
    if(tag->fader_active == SAMPLE_FADER_CURVE)
        tag->fader_active = SAMPLE_FADER_OFF;
    return 1;
}

int vj_tag_chain_fade_get_value(int t1, long long n_frame, int *value)
{
    int tmp = 0;
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !value || !tag->fade_kf || !tag->fade_kf_status)
        return 0;
    if(!get_keyframe_value(tag->fade_kf, n_frame, VJ_KF_PARAM_CHAIN_OPACITY, &tmp))
        return 0;
    *value = vj_tag_chain_fade_clamp255(tmp);
    return 1;
}

unsigned char *vj_tag_chain_fade_get_kfs(int t1, int *len)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !tag->fade_kf)
        return NULL;
    return keyframe_pack(tag->fade_kf, VJ_KF_PARAM_CHAIN_OPACITY, VJ_KF_ENTRY_CHAIN_FADE, len);
}

int vj_tag_chain_fade_audio(int t1, int mode, int source, int amount)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;

    if(mode < VJ_CHAIN_FADE_AUDIO_OFF || mode > VJ_CHAIN_FADE_AUDIO_GATE)
        mode = VJ_CHAIN_FADE_AUDIO_OFF;
    if(source < VJ_CHAIN_FADE_AUDIO_LEVEL || source > VJ_CHAIN_FADE_AUDIO_GATE_SRC)
        source = VJ_CHAIN_FADE_AUDIO_LEVEL;
    amount = vj_tag_chain_fade_clamp255(amount);

    tag->fade_kf_audio_mode = mode;
    tag->fade_kf_audio_source = source;
    tag->fade_kf_audio_amount = amount;
    return 1;
}

int vj_tag_chain_fade_audio_get(int t1, int *mode, int *source, int *amount)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return 0;
    if(mode) *mode = tag->fade_kf_audio_mode;
    if(source) *source = tag->fade_kf_audio_source;
    if(amount) *amount = tag->fade_kf_audio_amount;
    return 1;
}

static void vj_tag_close_encoder_resources(vj_tag *tag)
{
    if(!tag)
        return;

    if(tag->encoder) {
        /* the frames the encoder still holds */
        if(tag->encoder_file) {
            int len;
            while((len = vj_avcodec_encode_drain(tag->encoder, vj_avcodec_get_buf(tag->encoder), tag->encoder_max_size)) > 0) {
                if(lav_write_frame(tag->encoder_file, vj_avcodec_get_buf(tag->encoder), len, 1) < 0)
                    break;
            }
        }
        vj_avcodec_stop(tag->encoder, tag->encoder_format);
        tag->encoder = NULL;
    }

    if(tag->encoder_file) {
        lav_close(tag->encoder_file);
        tag->encoder_file = NULL;
    }

    tag->encoder_active = 0;
}

int vj_tag_stop_encoder(int t1) {
   vj_tag *tag = vj_tag_get(t1);
   if(!tag)
   {
        veejay_msg(VEEJAY_MSG_ERROR, "Tag %d does not exist", t1);
        return 0;
   }

    if(!tag->encoder_active && !tag->encoder && !tag->encoder_file)
        return 0;

    vj_tag_close_encoder_resources(tag);

    return 1;
}

void vj_tag_reset_encoder(int t1)
{
   vj_tag *tag = vj_tag_get(t1);
   if(!tag) return;

   vj_tag_close_encoder_resources(tag);

   tag->encoder_format = 0;
   tag->encoder_width = 0;
   tag->encoder_height = 0;
   tag->encoder_max_size = 0;
   tag->encoder_total_frames_recorded = 0;
   tag->encoder_frames_to_record = 0;
   tag->encoder_frames_recorded = 0;
}

int vj_tag_get_encoded_file(int t1, char *description)
{
    vj_tag *tag = vj_tag_get(t1);

    if(!description)
        return 0;

    description[0] = '\0';

    if(!tag || !tag->encoder_destination[0] || tag->encoder_total_frames_recorded <= 0)
        return 0;

    snprintf(description, sizeof(tag->encoder_destination), "%s", tag->encoder_destination );
    return 1;
}

int vj_tag_get_num_encoded_files(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    return tag->sequence_num;
}

int vj_tag_get_encoder_format(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    return tag->encoder_format;
}

int vj_tag_get_sequenced_file(int t1, char *descr, int num, char *ext)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    snprintf(descr, PATH_MAX, "%s-%05d.%s", tag->encoder_destination, num, ext );
    return 1;
}


int vj_tag_try_filename(int t1, char *filename, int format)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) 
    {
        return 0;
    }
    if(filename != NULL)
    {
        snprintf(tag->encoder_base, sizeof(tag->encoder_base), "%s", filename);
    }
    char ext[5];
    switch(format)
    {
        case ENCODER_QUICKTIME_DV:
        case ENCODER_QUICKTIME_MJPEG:
            snprintf(ext, sizeof(ext), "mov");
            break;
        case ENCODER_YUV4MPEG:
            snprintf(ext, sizeof(ext), "yuv");
            break;
        case ENCODER_DVVIDEO:
            snprintf(ext, sizeof(ext),"dv");
            break;
        default:
            snprintf(ext, sizeof(ext),"avi");
            break;
    }   
    
    snprintf(tag->encoder_destination,sizeof(tag->encoder_destination), "%s-%04d.%s", tag->encoder_base, (int)tag->sequence_num, ext);
    return 1;
}



static int vj_tag_start_encoder(vj_tag *tag, int format, long nframes)
{
    char cformat = vj_avcodec_find_lav( format );
    
    tag->encoder =  vj_avcodec_start( _tag_info->effect_frame1, format, tag->encoder_destination );
    if(!tag->encoder)
    {
        veejay_msg(0, "Unable to use selected encoder, please choose another");
        return 0;
    }
    tag->encoder_active = 1;
    tag->encoder_format = format;

    int tmp = _tag_info->effect_frame1->len;

    if(format==ENCODER_DVVIDEO)
        tag->encoder_max_size = ( _tag_info->video_output_height == 480 ? 120000: 144000);
    else
        switch(format)
        {
            case ENCODER_YUV420:
            case ENCODER_YUV420F:
            tag->encoder_max_size = 2048 + tmp + (tmp/4) + (tmp/4);break;
            case ENCODER_YUV422:
            case ENCODER_YUV422F:
            case ENCODER_YUV4MPEG:
            tag->encoder_max_size = 2048 + tmp + (tmp/2) + (tmp/2);break;
            case ENCODER_LZO:
            tag->encoder_max_size = tmp * 3; break;
            case ENCODER_QOI:
            tag->encoder_max_size = 2048 + tmp; break;
            default:
            tag->encoder_max_size = vj_avcodec_get_buf_size(tag->encoder);
            break;
        }

    tag->encoder_frames_to_record = nframes;
    tag->encoder_frames_recorded = 0;
    tag->encoder_total_frames_recorded = 0;

    if( cformat != 'S' ) {
        tag->encoder_file = lav_open_output_file(
            tag->encoder_destination,
            cformat,
            _tag_info->effect_frame1->width,
            _tag_info->effect_frame1->height,
            0,
            _tag_info->effect_frame1->fps,
            0,
            0,
            0
        );


        if(!tag->encoder_file)
        {
            veejay_msg(VEEJAY_MSG_ERROR,"Cannot write to %s (No permissions?)",tag->encoder_destination);
            vj_tag_close_encoder_resources(tag);
            return 0;
        }
    }

    veejay_msg(VEEJAY_MSG_INFO, "Recording to file [%s] %ldx%ld@%2.2f %d/%d/%d >%09ld<",
            tag->encoder_destination, 
            _tag_info->effect_frame1->width,
            _tag_info->effect_frame1->height,
            (float) _tag_info->effect_frame1->fps,
            0,0,0,
            (long)( tag->encoder_frames_to_record)
        );


    tag->encoder_width = _tag_info->effect_frame1->width;
    tag->encoder_height = _tag_info->effect_frame1->height;
    
    return 1;
}


int vj_tag_init_encoder(int t1, char *filename, int format, long nframes ) {
  vj_tag *tag = vj_tag_get(t1);
  if(!tag) return 0;

  if(tag->encoder_active)
  {
    veejay_msg(VEEJAY_MSG_ERROR, "Already recording Stream %d to [%s]",t1, tag->encoder_destination);
  return 0;
  }

  if(!vj_tag_try_filename( t1,filename,format))
  {
    return 0;
  }
  if(nframes <= 0)
  {
    veejay_msg(VEEJAY_MSG_ERROR, "It makes no sense to encode for %ld frames", nframes);
    return 0;
  }

  return vj_tag_start_encoder( tag,format, nframes );
}

int vj_tag_continue_record( int t1 )
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;

    if(tag->encoder_frames_to_record > 0 &&
       tag->encoder_total_frames_recorded >= tag->encoder_frames_to_record)
    {
        veejay_msg(VEEJAY_MSG_INFO, "Recorded %ld frames",
            tag->encoder_total_frames_recorded );
        return 1;
    }

    long bytesRemaining = tag->encoder_file ? lav_bytes_remain(tag->encoder_file) : -1;
    if( bytesRemaining >= 0 && bytesRemaining < (512 * 1024) ) {
        tag->sequence_num ++;
        if(tag->encoder_frames_to_record > 0)
            veejay_msg(VEEJAY_MSG_WARNING,
                "Auto splitting file, %ld frames left to record",
                (tag->encoder_frames_to_record - tag->encoder_total_frames_recorded ));
        else
            veejay_msg(VEEJAY_MSG_WARNING,
                "Auto splitting continuous recording" );
        tag->encoder_frames_recorded=0;

        return 2;
    }

    return 0;

}

int vj_tag_set_brightness(int t1, int value)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return 0;
    if(value < 0 || value > 65535)
    {
        veejay_msg(VEEJAY_MSG_ERROR,"Brightness valid range is 0 - 65535");
        return 0;
    }
#ifdef HAVE_V4L2
    v4l2_set_brightness( vj_tag_input->v4l2[tag->index],0,value);
#endif
    return 1;
}
int vj_tag_set_white(int t1, int value)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    if(value < 0 || value > 65535)
    {
        veejay_msg(VEEJAY_MSG_ERROR,"White valid range is 0 - 65535");
        return -1;
    }
#ifdef HAVE_V4L2
    v4l2_set_whiteness( vj_tag_input->v4l2[tag->index],0,value);
#endif
    return 1;
}

int vj_tag_set_hue(int t1, int value)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    if(value < 0 || value > 65535)
    {
        veejay_msg(VEEJAY_MSG_ERROR,"Hue valid range is 0 - 65535");
        return -1;
    }
#ifdef HAVE_V4L2
    v4l2_set_hue( vj_tag_input->v4l2[tag->index],0,value );     
#endif
    return 1;
}
int vj_tag_set_contrast(int t1,int value)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    if(value < 0 || value > 65535)
    {
        veejay_msg(VEEJAY_MSG_ERROR,"Contrast valid range is 0 - 65535");
        return -1;
    }
#ifdef HAVE_V4L2
    v4l2_set_contrast( vj_tag_input->v4l2[tag->index], 0,value );
#endif
    return 1;
}
int vj_tag_set_color(int t1, int value)
{
    vj_tag *tag = vj_tag_get(t1);

    if(!tag) return -1;
    if(value < 0 || value > 65535)
    {
        veejay_msg(VEEJAY_MSG_ERROR,"Color valid range is 0 - 65535");
        return -1;
    }
#ifdef HAVE_V4L2
    v4l2_set_saturation( vj_tag_input->v4l2[tag->index], 0,value );
#endif
    return 1;
}

int vj_tag_set_saturation(int t1, int value)
{
    vj_tag *tag = vj_tag_get(t1);

    if(!tag) return -1;
    if(value < 0 || value > 65535)
    {
        veejay_msg(VEEJAY_MSG_ERROR,"Saturation valid range is 0 - 65535");
        return -1;
    }
#ifdef HAVE_V4L2
    v4l2_set_saturation( vj_tag_input->v4l2[tag->index], 0,value );
#endif
    return 1;
}


int vj_tag_get_v4l_properties(int t1, int *values )
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    if(tag->source_type!=VJ_TAG_TYPE_V4L)
    {
        return 0;
    }
    
#ifdef HAVE_V4L2
    values[0] = v4l2_get_brightness(  vj_tag_input->v4l2[tag->index] );
    values[1] = v4l2_get_contrast( vj_tag_input->v4l2[tag->index] );
    values[2] = v4l2_get_hue( vj_tag_input->v4l2[tag->index] );
    values[3] = v4l2_get_saturation( vj_tag_input->v4l2[tag->index] );
    values[4] = v4l2_get_temperature( vj_tag_input->v4l2[tag->index] );
    values[5] = v4l2_get_gamma( vj_tag_input->v4l2[tag->index] );
    values[6] = v4l2_get_sharpness( vj_tag_input->v4l2[tag->index] );
    values[7] = v4l2_get_gain( vj_tag_input->v4l2[tag->index] );
    values[8] = v4l2_get_red_balance( vj_tag_input->v4l2[tag->index] );
    values[9] = v4l2_get_blue_balance( vj_tag_input->v4l2[tag->index] );
    values[10]= -1;
    values[11]= v4l2_get_gain(vj_tag_input->v4l2[tag->index]);
    values[12]= v4l2_get_backlight_compensation( vj_tag_input->v4l2[tag->index] );
    values[13]= v4l2_get_whiteness( vj_tag_input->v4l2[tag->index] );
    values[14]= v4l2_get_black_level( vj_tag_input->v4l2[tag->index]);
    values[15]= v4l2_get_exposure(vj_tag_input->v4l2[tag->index] );
    values[16]= v4l2_get_auto_white_balance( vj_tag_input->v4l2[tag->index] );
    values[17]= v4l2_get_autogain( vj_tag_input->v4l2[tag->index] );
    values[18]= v4l2_get_hue_auto(vj_tag_input->v4l2[tag->index] );
    values[19]= v4l2_get_hflip(vj_tag_input->v4l2[tag->index] );
    values[20]= v4l2_get_vflip(vj_tag_input->v4l2[tag->index]);
 
    return 1;   
#else

    return 0;
#endif
}

int vj_tag_v4l_set_exposure(int t1, int value)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || tag->source_type != VJ_TAG_TYPE_V4L || value < 0 || value > 65535)
        return 0;
#ifdef HAVE_V4L2
    v4l2_set_exposure(vj_tag_input->v4l2[tag->index], 0, value);
#endif
    return 1;
}

int vj_tag_v4l_set_control( int t1, uint32_t id, int value )
{
    vj_tag *tag = vj_tag_get(t1);
    if(tag == NULL)
        return 0;
    if(tag->source_type != VJ_TAG_TYPE_V4L )
        return 0;
#ifdef HAVE_V4L2
    v4l2_set_control( vj_tag_input->v4l2[tag->index], id, value );
#endif
    return 1;   
}

int vj_tag_get_effect_any(int t1, int position) {
    vj_tag *tag = vj_tag_get(t1);
    if(!tag )
       return 0;
    if(position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return 0;
    return tag->effect_chain[position]->effect_id;
}

int vj_tag_chain_free(int t1, int global)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) {
        return 0;
    }

    int i=0;
    int sum = 0;
   
    for(i=0; i < SAMPLE_MAX_EFFECTS; i++)
    {
        if( tag->effect_chain[i]->effect_id == -1 )
            continue;

        vjert_del_fx( tag->effect_chain[i],0,i,0);
        sum++;
            
        if( tag->effect_chain[i]->source_type == 1 && 
            vj_tag_get_active( tag->effect_chain[i]->channel ) && 
            vj_tag_get_type( tag->effect_chain[i]->channel ) == VJ_TAG_TYPE_NET ) { //FIXME: check if this behaviour is correct
            vj_tag_disable( tag->effect_chain[i]->channel );
        
        }   
    } 

    return sum;
}

int vj_tag_chain_reset_kf( int s1, int entry )
{
    vj_tag *tag = vj_tag_get(s1);
    if (!tag) return -1;
    if(entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
        return -1;
    tag->effect_chain[entry]->kf_status = 0;
    tag->effect_chain[entry]->kf_type = 0;
    if(tag->effect_chain[entry]->kf)
        vpf( tag->effect_chain[entry]->kf);
    tag->effect_chain[entry]->kf = vpn( VEVO_ANONYMOUS_PORT );
    return 1;
}

int vj_tag_get_kf_status(int s1, int entry, int *type )
{
    vj_tag *tag = vj_tag_get(s1);
    if (!tag)
        return 0;
    if(entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
        return 0;
    if(type != NULL)
        *type = tag->effect_chain[entry]->kf_type;

   return tag->effect_chain[entry]->kf_status;
}

void    vj_tag_set_kf_type(int s1, int entry, int type )
{
    vj_tag *tag = vj_tag_get(s1);
    if (!tag)
        return;
    if(entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
        return;
    tag->effect_chain[entry]->kf_type = type;
}

int vj_tag_chain_set_kf_status( int s1, int entry, int status )
{
    vj_tag *tag = vj_tag_get(s1);
    if (!tag) return -1;
    if(entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
        return -1;
    tag->effect_chain[entry]->kf_status = status;
    return 1;
}

unsigned char *vj_tag_chain_get_kfs( int s1, int entry, int parameter_id, int *len )
{
   vj_tag *tag = vj_tag_get(s1);
   if (!tag)
    return NULL;
   if ( entry < 0 || entry >= SAMPLE_MAX_EFFECTS )
        return NULL;
   if(keyframe_is_chain_opacity_parameter(parameter_id))
       return vj_tag_chain_fade_get_kfs(s1, len);
   if( parameter_id < 0 || parameter_id > 99 )
    return NULL;

   unsigned char *data = keyframe_pack( tag->effect_chain[entry]->kf, parameter_id,entry, len );
   if( data )
    return data;
   return NULL;
}

void    *vj_tag_get_kf_port( int s1, int entry )
{
    vj_tag *tag = vj_tag_get(s1);
    if(!tag) return NULL;
    if(entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
        return NULL;
    return tag->effect_chain[entry]->kf;
}


int vj_tag_chain_set_kfs( int s1, int len, unsigned char *data )
{
    vj_tag *tag = vj_tag_get(s1);
    if (!tag)  return -1;

    int entry = 0;
    return keyframe_unpack( data, len, &entry,s1,0);
}

int vj_tag_set_effect(int t1, int position, int effect_id, int is_enabled)
{
    int params, i;
    vj_tag *tag = vj_tag_get(t1);

    if (!tag) {
        return 0;
    }
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS) {
        return 0;
    }
    if (!vje_is_valid(effect_id)) {
        return 0;
    }

    if( tag->effect_chain[position]->effect_id == -1 ) {
        tag->effect_chain[position]->effect_id = effect_id;
    }
    else if( tag->effect_chain[position]->effect_id != effect_id ) {
        vjert_del_fx( tag->effect_chain[position],0,position,1);
        tag->effect_chain[position]->effect_id = effect_id;
    }

    if( tag->effect_chain[position]->source_type == 1 && 
        vj_tag_get_active( tag->effect_chain[position]->channel ) && 
        tag->effect_chain[position]->channel != t1 &&
        vj_tag_get_type( tag->effect_chain[position]->channel ) == VJ_TAG_TYPE_NET ) 
    { //FIXME: test if this behaviour is correct
            vj_tag_disable( tag->effect_chain[position]->channel );
    }

    params = vje_get_num_params(effect_id);
    for (i = 0; i < params; i++) {
        tag->effect_chain[position]->arg[i] = vje_get_param_default(effect_id, i);
    }
    tag->effect_chain[position]->e_flag = is_enabled; 
    tag->effect_chain[position]->kf_status = 0;
    tag->effect_chain[position]->kf_type = 0;
    
    if (vje_get_extra_frame(effect_id))
    {
        if(tag->effect_chain[position]->source_type < 0)
            tag->effect_chain[position]->source_type = 1;
        if(tag->effect_chain[position]->channel <= 0 )
            tag->effect_chain[position]->channel = t1;
    }
    else 
    {
        if( position == tag->fade_entry) { 
            if( tag->fade_method == 4 ) 
                tag->fade_method = 2; /* auto switch */
            else if(tag->fade_method == 3 ) 
                tag->fade_method = 1;
        }
    }
    return 1;
}

int vj_tag_get_chain_status(int t1, int position)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    return tag->effect_chain[position]->e_flag;
}

int vj_tag_set_chain_status(int t1, int position, int status)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    tag->effect_chain[position]->e_flag = status;
    return 1;
}

int vj_tag_get_all_effect_args(sample_eff_chain *entry, int *args, int arg_len, int n_frame)
{
    if( entry->kf )
    {
     for( int i = 0; i < arg_len; i ++ )
     {
        if( entry->kf_status ) {
            int tmp = 0;
            if(get_keyframe_value( entry->kf, n_frame, i, &tmp )) {
                args[i] = tmp;
            }
            else {
                args[i] = entry->arg[i];
            }
        }
        else {
            args[i] = entry->arg[i];
        }
     }
    }
    else
    {
#pragma omp simd
     for (int i = 0; i < arg_len; i++) {
        args[i] = entry->arg[i];
        }
    }
    return 1;
}

int vj_tag_get_effect_arg(int t1, int position, int argnr)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    if (argnr < 0 || argnr >= SAMPLE_MAX_PARAMETERS)
        return -1;

    return tag->effect_chain[position]->arg[argnr];
}

int vj_tag_set_effect_arg(int t1, int position, int argnr, int value)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    if (argnr < 0 || argnr >= SAMPLE_MAX_PARAMETERS)
        return -1;

    tag->effect_chain[position]->arg[argnr] = value;
    return 1;
}

int vj_tag_get_type(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    return tag->source_type;
}

int vj_tag_get_logical_index(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    return tag->index;
}

int vj_tag_set_logical_index(int t1, int stream_nr)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    tag->index = stream_nr;
    return 1;
}

int vj_tag_get_depth(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    return tag->index;
}

int vj_tag_disable(int t1) {
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    if(tag->active == 0)
    {
        veejay_msg(VEEJAY_MSG_INFO, "Already inactive");
        return 1;
    }
    if(tag->source_type == VJ_TAG_TYPE_NET || tag->source_type == VJ_TAG_TYPE_MCAST)
    {
        net_thread_stop( tag );
    }

    if(tag->source_type == VJ_TAG_TYPE_AVFORMAT ) {
        avformat_thread_set_state( tag,0 );
    }

    if(tag->source_type == VJ_TAG_TYPE_NDI) {
        vj_ndi_receiver_set_tally((vj_ndi_receiver*)tag->priv, 0, 0);
        vj_ndi_receiver_set_active((vj_ndi_receiver*)tag->priv, 0);
    }

    if(tag->source_type == VJ_TAG_TYPE_V4L && !tag->clone )
    {
#ifdef HAVE_V4L2
       if( no_v4l2_threads_ ) {
           v4l2_set_status( vj_tag_input->v4l2[tag->index],1);
       } else {
           v4l2_thread_set_status( v4l2_thread_info_get(vj_tag_input->v4l2[tag->index]),0 );
       }
#endif
    }

#ifdef USE_GDK_PIXBUF
    if(tag->source_type == VJ_TAG_TYPE_PICTURE )
    {
        vj_picture *pic = vj_tag_input->picture[tag->index];
        if(pic)
        {
            vj_picture_cleanup( pic->pic );
        }
        vj_tag_input->picture[tag->index] = pic;
    }
#endif
    tag->active = 0;
    return 1;
}

int vj_tag_enable(int t1) {
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return -1;
    if( tag->source_type == VJ_TAG_TYPE_V4L && !tag->active)
    {
#ifdef HAVE_V4L2
        if( no_v4l2_threads_ ) {
            v4l2_set_status( vj_tag_input->v4l2[tag->index],1);
        } else {
            v4l2_thread_set_status( v4l2_thread_info_get( vj_tag_input->v4l2[tag->index] ), 1 );
        }
        tag->active = 1;
#endif
        return 1;
    }

    if( (tag->source_type == VJ_TAG_TYPE_NET || tag->source_type == VJ_TAG_TYPE_MCAST) && !tag->active )
    {
        if(!net_thread_start(tag, _tag_info->effect_frame1))
        {
            veejay_msg(VEEJAY_MSG_ERROR,
                    "Unable to start thread");
            return -1;
        }
    }

    if(tag->source_type == VJ_TAG_TYPE_AVFORMAT && !tag->active)
    {
        if(!avformat_thread_set_state(tag,1)) {
            veejay_msg(VEEJAY_MSG_ERROR, "Stream is not yet ready to start playing");
            return -1;
        }
        tag->active = 1;
    }

    if(tag->source_type == VJ_TAG_TYPE_NDI && !tag->active) {
        if(!vj_ndi_receiver_set_active((vj_ndi_receiver*)tag->priv, 1))
            return -1;
        tag->active = 1;
    }

#ifdef USE_GDK_PIXBUF
    if( tag->source_type == VJ_TAG_TYPE_PICTURE && !tag->active )
    {
        vj_picture *p = vj_tag_input->picture[ tag->index ];
        p->pic = vj_picture_open( tag->source_name, 
            vj_tag_input->width, vj_tag_input->height,
            vj_tag_input->pix_fmt );

        if(!p->pic)
            return -1;

        vj_tag_input->picture[tag->index] = p;
        tag->active = 1;
        veejay_msg(VEEJAY_MSG_DEBUG, "Streaming from picture '%s'", tag->source_name );
    }
#endif

    if( tag->source_type == VJ_TAG_TYPE_GENERATOR || tag->source_type == VJ_TAG_TYPE_COLOR ||
        tag->source_type == VJ_TAG_TYPE_CALI || tag->source_type == VJ_TAG_TYPE_CLONE ||
        tag->source_type == VJ_TAG_TYPE_SHM ) {
        tag->active = 1;
    }

    if( tag->source_type == VJ_TAG_TYPE_YUV4MPEG || tag->source_type == VJ_TAG_TYPE_DV1394 )
        tag->active = 1;

    return 1;
}

int vj_tag_set_depth(int t1, int depth)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    tag->depth = depth;
    return 1;
}


int vj_tag_set_active(int t1, int active)
{
    vj_tag *tag;
    tag  = vj_tag_get(t1);
    if (!tag)
        return -1;

    if(active == tag->active)
        return 1;
    
    switch (tag->source_type) {
       case VJ_TAG_TYPE_V4L:

#ifdef HAVE_V4L2
        if( no_v4l2_threads_ ) {
            v4l2_set_status( vj_tag_input->v4l2[tag->index],active);
        } else {
            v4l2_thread_set_status( v4l2_thread_info_get( vj_tag_input->v4l2[tag->index]), active );
        }
        tag->active = active;
#endif
        break;
    case VJ_TAG_TYPE_YUV4MPEG:
         if(active==0)
        {
             tag->active = 0;
             vj_yuv_stream_stop_read( vj_tag_input->stream[tag->index]);
        }
    break;
    case VJ_TAG_TYPE_AVFORMAT:
    case VJ_TAG_TYPE_MCAST:
    case VJ_TAG_TYPE_NET:
    case VJ_TAG_TYPE_PICTURE:
    case VJ_TAG_TYPE_NDI:
        if(active == 1 )
            vj_tag_enable( t1 );
        else
            vj_tag_disable( t1 );
        break;
    default:
    tag->active = active;
    break;
    }

    return 1;
}

int vj_tag_get_active(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    return tag->active;
}

int vj_tag_get_subrender(int t1, int position, int *do_subrender)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return -1;
    if(position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    *do_subrender = tag->effect_chain[position]->is_rendering;
    return tag->subrender;
}

void    vj_tag_set_subrender(int t1, int status)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return;
    tag->subrender = status;
}

void    vj_tag_entry_set_is_rendering(int t1, int position, int state)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return;

    tag->effect_chain[position]->is_rendering = state;
}

int    vj_tag_entry_is_rendering(int t1, int position)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;

    return tag->effect_chain[position]->is_rendering;
}

int vj_tag_set_chain_channel(int t1, int position, int channel)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;

    if( tag->effect_chain[position]->source_type == 1 && 
    vj_tag_get_active( tag->effect_chain[position]->channel ) && 
    tag->effect_chain[position]->channel != t1 &&
    vj_tag_get_type( tag->effect_chain[position]->channel ) == VJ_TAG_TYPE_NET ) {
    vj_tag_disable( tag->effect_chain[position]->channel );
    }


    tag->effect_chain[position]->channel = channel;

    return 1;
}

int vj_tag_get_chain_channel(int t1, int position)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    return tag->effect_chain[position]->channel;
}
int vj_tag_set_chain_source(int t1, int position, int source)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;

    if( tag->effect_chain[position]->source_type == 1 && 
        vj_tag_get_active( tag->effect_chain[position]->channel ) && 
        tag->effect_chain[position]->channel != t1 &&
        vj_tag_get_type( tag->effect_chain[position]->channel ) == VJ_TAG_TYPE_NET ) {
        vj_tag_disable( tag->effect_chain[position]->channel );
    }

    tag->effect_chain[position]->source_type = source;
    return 1;
}

int vj_tag_get_chain_source(int t1, int position)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    return tag->effect_chain[position]->source_type;
}

int vj_tag_chain_size(int t1)
{
    int i;
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    for (i = SAMPLE_MAX_EFFECTS - 1; i != 0; i--) {
    if (tag->effect_chain[i]->effect_id != -1)
        return i;
    }
    return 0;
}

int vj_tag_get_effect_status(int t1) {
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    return tag->effect_toggle;  
}
int vj_tag_get_selected_entry(int t1) {
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    return tag->selected_entry;
}

int vj_tag_set_effect_status(int t1, int status)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    if(status==1 || status==0) 
    {
        tag->effect_toggle = status;
    }
    return 1;
}

int vj_tag_set_selected_entry(int t1, int position) 
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return -1;
    if(position < 0 || position >= SAMPLE_MAX_EFFECTS) return -1;
    tag->selected_entry = position;
    return 1;
}

int vj_tag_chain_remove(int t1, int index)
{
    vj_tag *tag = vj_tag_get(t1);
    if (!tag)
        return -1;
    if(index < 0 || index >= SAMPLE_MAX_EFFECTS)
        return -1;

    if( tag->effect_chain[index]->effect_id != -1 ) {
        vjert_del_fx( tag->effect_chain[index],0,index,1);
    }
    
    tag->effect_chain[index]->e_flag = 0;
    tag->effect_chain[index]->is_rendering = 1;

    if( tag->effect_chain[index]->source_type == 1 && 
        vj_tag_get_active( tag->effect_chain[index]->channel ) && 
        tag->effect_chain[index]->channel != t1 &&
        vj_tag_get_type( tag->effect_chain[index]->channel ) == VJ_TAG_TYPE_NET )
    { //FIXME test if this behaviour is correct
        vj_tag_disable( tag->effect_chain[index]->channel );
    }

    tag->effect_chain[index]->source_type = 1;
    tag->effect_chain[index]->channel     = t1; //set to self

    int j;
    for (j = 0; j < SAMPLE_MAX_PARAMETERS; j++) {
        tag->effect_chain[index]->arg[j] = 0;
    }

    if( index == tag->fade_entry )
        tag->fade_entry = -1;

    return 1;
}

void    vj_tag_set_chain_paused(int t1, int paused)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return;
    int entry;
    for( entry = 0; entry < SAMPLE_MAX_EFFECTS; entry ++ ) {
        if( tag->effect_chain[entry]->source_type != 0 ||
                tag->effect_chain[entry]->channel <= 0 )
            continue;

        if( paused == 1 ) {
            int speed = sample_get_speed( tag->effect_chain[entry]->channel );
            if( speed != 0) {
                tag->effect_chain[entry]->speed = speed;
                sample_set_speed( tag->effect_chain[entry]->channel, 0 );
            }
        } 
        else {
            if( tag->effect_chain[entry]->speed == 0 ) {
                tag->effect_chain[entry]->speed = sample_get_speed( tag->effect_chain[entry]->channel );
                if( tag->effect_chain[entry]->speed == 0 ) {
                    veejay_msg(VEEJAY_MSG_DEBUG, "Sample %d on mixing entry %d is paused. Please set speed manually",
                            tag->effect_chain[entry]->channel, entry);
                }   
            }


            if( tag->effect_chain[entry]->speed != INT_MAX ) {
                sample_set_speed( tag->effect_chain[entry]->channel, tag->effect_chain[entry]->speed );
                veejay_msg(VEEJAY_MSG_DEBUG, "Restoring speed %d for sample %d on mixing entry %d",
                    tag->effect_chain[entry]->speed, tag->effect_chain[entry]->channel, entry );
            }
        }
    }
}

int vj_tag_get_loop_stat_stop(int s1) {
    vj_tag *tag = vj_tag_get(s1);
        if (!tag) return 0;
    return tag->loop_stat_stop;
}
void    vj_tag_set_loop_stat_stop(int s1, int loop_stop) {
    vj_tag *tag = vj_tag_get(s1);
    if(!tag) return;
    if(loop_stop < 1)
        loop_stop = 1;

    tag->loop_stat_stop = loop_stop;
}

int vj_tag_get_loop_stats(int s1) {
    vj_tag *tag = vj_tag_get(s1);
        if (!tag) return 0;
    return tag->loop_stat;
}
void    vj_tag_set_loop_stats(int s1, int loops) {
    vj_tag *tag = vj_tag_get(s1);
    if(!tag) return;
    if( loops == -1) {
        tag->loop_stat = (tag->loop_stat_stop > 0 ? (tag->loop_stat + 1 ) % tag->loop_stat_stop : tag->loop_stat + 1);
    }
    else
        tag->loop_stat = loops;
}

int     vj_tag_get_loops(int t1) {
    vj_tag *tag = vj_tag_get(t1);
    if(tag) {
        return tag->loops;
    }
    return 0;
}

void     vj_tag_set_loops(int t1, int loops) {
    vj_tag *tag = vj_tag_get(t1);
    if(tag) {
        if(loops == -1) {
            tag->loops = tag->loop_stat_stop;
            return;
        }
        tag->loops = loops;
    }
}


int     vj_tag_loop_dec(int t1) {
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return 0;

    if(tag->loops > 0)
        tag->loops --;

    return (tag->loops == 0 ? 1 : 0);
}

int     vj_tag_at_next_loop(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return 0;
    int lo = tag->loops;

    if(lo > 0)
        lo --;

    return (lo == 0 ? 1: 0);
}

void vj_tag_get_source_name(int t1, char *dst, size_t dst_size)
{
    if (!dst || dst_size == 0) return;

    dst[0] = '\0';
    vj_tag *tag = vj_tag_get(t1);
    if (tag) {
        snprintf(dst, dst_size, "%s", tag->source_name);
    }
}

void    vj_tag_get_by_type(int id,int type, char *description )
{
    switch (type) {
    case VJ_TAG_TYPE_GENERATOR:
    snprintf(description, TAG_MAX_DESCR_LEN, "Generator");
    break;
    case VJ_TAG_TYPE_COLOR:
    snprintf(description, TAG_MAX_DESCR_LEN, "Solid" );
    break;
    case VJ_TAG_TYPE_NONE:
    snprintf(description, TAG_MAX_DESCR_LEN, "%s", "EditList");
    break;
    case VJ_TAG_TYPE_MCAST:
    snprintf(description, TAG_MAX_DESCR_LEN, "%s", "Multicast");
    break;
    case VJ_TAG_TYPE_NET:
    snprintf(description, TAG_MAX_DESCR_LEN, "%s", "Unicast");
    break;
    case VJ_TAG_TYPE_SHM:
    snprintf(description, TAG_MAX_DESCR_LEN, "%s", "Shared Memory");
    break;
    case VJ_TAG_TYPE_AVFORMAT:
    snprintf(description, TAG_MAX_DESCR_LEN, "%s", "AVFormat stream reader");
    break;
    case VJ_TAG_TYPE_NDI:
    snprintf(description, TAG_MAX_DESCR_LEN, "%s", "NDI network source");
    break;
#ifdef USE_GDK_PIXBUF
    case VJ_TAG_TYPE_PICTURE:
    snprintf(description, TAG_MAX_DESCR_LEN, "%s", "GdkPixbuf");
    break;
#endif
    case VJ_TAG_TYPE_V4L:
    snprintf(description, TAG_MAX_DESCR_LEN, "%s", "Video4Linux");
    break;
#ifdef SUPPORT_READ_DV2
    case VJ_TAG_TYPE_DV1394:
    snprintf(description, TAG_MAX_DESCR_LEN, "%s", "DV1394");
    break;
#endif
    case VJ_TAG_TYPE_YUV4MPEG:
    snprintf(description, TAG_MAX_DESCR_LEN, "%s", "YUV4MPEG");
    break;
    case VJ_TAG_TYPE_CALI:
    snprintf(description, TAG_MAX_DESCR_LEN, "%s", "Image Calibration");
    break;
    case VJ_TAG_TYPE_CLONE:
    snprintf(description, TAG_MAX_DESCR_LEN, "%s", "Clone" );
    break;
    default:
    snprintf(description, TAG_MAX_DESCR_LEN,"T%d", id );
    break;
    }
}

void vj_tag_get_descriptive(int id, char *description)
{
    vj_tag *tag = vj_tag_get(id);
    if(!tag)
    {
        snprintf(description, TAG_MAX_DESCR_LEN, "invalid");
    }
    else    
    {
        vj_tag_get_by_type( id, tag->source_type, description );
    }
}

/* this method tries to find a tag of given type */
int vj_tag_by_type(int type)
{
    int min;
    for (min = 1; min < this_tag_id; ++min) {
    if (vj_tag_get_type(min) == type)
        return min;
    }
    return 0;
}

long vj_tag_get_encoded_frames(int s1) {
  vj_tag *si = vj_tag_get(s1);
  if(!si) return -1;
  return ( si->encoder_total_frames_recorded );
}


long vj_tag_get_total_frames( int s1 )
{
  vj_tag *si = vj_tag_get(s1);
  if(!si) return -1;
  return ( si->encoder_frames_to_record );
}

int vj_tag_reset_autosplit(int s1)
{
  vj_tag *si = vj_tag_get(s1);
  if(!si) return -1;
  veejay_memset( si->encoder_base, 0,sizeof(si->encoder_base) );
  veejay_memset( si->encoder_destination,0 , sizeof(si->encoder_destination) );
  si->sequence_num = 0;
  return 1;
}

long vj_tag_get_frames_left(int s1)
{
    vj_tag *si= vj_tag_get(s1);
    long left;
    if(!si) return 0;
    if(si->encoder_frames_to_record <= 0)
        return 0;
    left = si->encoder_frames_to_record - si->encoder_total_frames_recorded;
    return left > 0 ? left : 0;
}

int vj_tag_encoder_active(int s1)
{
    vj_tag *si = vj_tag_get(s1);
    if(!si)return 0;
    return si->encoder_active;
}

int vj_tag_var(int t1, int *type, int *fader, int *fx_sta , int *rec_sta, int *active, int *method, int *entry, int *alpha )
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag) return 0;
    *fader  = tag->fader_active;
    *fx_sta = tag->effect_toggle;
    *rec_sta = tag->encoder_active;
    *type = tag->source_type;
    *active = tag->active;
    *method = tag->fade_method;
    *entry = tag->fade_entry;
    *alpha = tag->fade_alpha;
    return 1;
}

int vj_tag_record_frame(int t1, uint8_t *buffer[4], uint8_t *abuff, int audio_size,int pixel_format) {
   vj_tag *tag = vj_tag_get(t1);
   int ret = 0;
   if(!tag) return -1;

   if(!tag->encoder_active) return -1;

    long nframe = tag->encoder_frames_recorded; 

    ret =    vj_avcodec_encode_frame( tag->encoder, nframe, tag->encoder_format, buffer,vj_avcodec_get_buf(tag->encoder), tag->encoder_max_size, pixel_format);
    if(ret < 0 ) {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to encode frame" ); 
        return -1;
    }

    /* a frame the encoder holds back comes out later, each frame a chunk of
       its own; the audio of every frame is written with its call */
    while(ret > 0 && tag->encoder_file) {
        if(lav_write_frame(tag->encoder_file, vj_avcodec_get_buf(tag->encoder), ret,1) < 0)
        {
            veejay_msg(VEEJAY_MSG_ERROR, "%s", lav_strerror());
            if( tag->encoder_frames_recorded > 1 ) {
                veejay_msg(VEEJAY_MSG_WARNING, "Recorded only %ld frames", tag->encoder_frames_recorded);
                return 1; //@ auto commit sample even if it did not write all frames
            }
            return -1;
        }
        ret = vj_avcodec_encode_pending(tag->encoder, vj_avcodec_get_buf(tag->encoder), tag->encoder_max_size);
    }

    if(tag->encoder_file && audio_size > 0 && abuff)
    {
        if(lav_write_audio(tag->encoder_file, abuff, audio_size))
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Error writing output audio [%s]",lav_strerror());
        }
    }
    /* write OK */
    tag->encoder_frames_recorded ++;
    tag->encoder_total_frames_recorded ++;


    return (vj_tag_continue_record(t1));
}

int vj_tag_get_audio_frame(int t1, uint8_t *dst_buffer)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || !dst_buffer || !tag->active || tag->source_type != VJ_TAG_TYPE_NDI)
        return 0;
    return vj_ndi_receiver_get_audio((vj_ndi_receiver*)tag->priv, dst_buffer);
}

int vj_tag_has_audio(int t1)
{
    vj_tag *tag = vj_tag_get(t1);
    return tag && tag->source_type == VJ_TAG_TYPE_NDI && tag->priv != NULL;
}

int vj_tag_get_audio_format(int t1, int *rate, int *channels, int *bits, int *bytes_per_frame)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || tag->source_type != VJ_TAG_TYPE_NDI)
        return 0;
    return vj_ndi_receiver_get_audio_format((vj_ndi_receiver*)tag->priv, rate, channels, bits, bytes_per_frame);
}

int vj_tag_set_ndi_tally(int t1, int program, int preview)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || tag->source_type != VJ_TAG_TYPE_NDI)
        return 0;
    return vj_ndi_receiver_set_tally((vj_ndi_receiver*)tag->priv, program, preview);
}

int vj_tag_get_ndi_stats(int t1, void *stats)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || tag->source_type != VJ_TAG_TYPE_NDI || !stats)
        return 0;
    vj_ndi_receiver_get_stats((vj_ndi_receiver*)tag->priv, (vj_ndi_stats*)stats);
    return 1;
}

int vj_tag_get_ndi_clock(int t1, double *clock_seconds, int *age_ms)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag || tag->source_type != VJ_TAG_TYPE_NDI || !clock_seconds)
        return 0;
    return vj_ndi_receiver_clock_now((vj_ndi_receiver*)tag->priv,
                                     clock_seconds, age_ms);
}


int vj_tag_get_frame(int t1, VJFrame *dst, uint8_t * abuffer)
{
    vj_tag *tag = vj_tag_get(t1);
    if(!tag)
        return -1;

    const int width = dst->width;
    const int height = dst->height;
    const int uv_len = dst->uv_len;
    const int len = dst->len;

    int res = 0;
    uint8_t **buffer = dst->data;
    
    switch (tag->source_type)
    {
    case VJ_TAG_TYPE_V4L:
#ifdef HAVE_V4L2
        if( no_v4l2_threads_ ) {
            res = v4l2_pull_frame( vj_tag_input->v4l2[tag->index], dst);
                //v4l2_get_dst(vj_tag_input->v4l2[tag->index],buffer[0],buffer[1],buffer[2],buffer[3]) );
        } else {
            res = v4l2_thread_pull( v4l2_thread_info_get( vj_tag_input->v4l2[tag->index]), dst );

            //            v4l2_get_dst( vj_tag_input->v4l2[tag->index], buffer[0],buffer[1],buffer[2],buffer[3]));
        }
#endif
         break;
    case VJ_TAG_TYPE_CALI:
        if(!vj_cali_get_frame(tag, dst, tag->genargs))
            return 0;
        break;
#ifdef USE_GDK_PIXBUF
    case VJ_TAG_TYPE_PICTURE:
        {
            vj_picture *p = vj_tag_input->picture[tag->index];
            if(!p)
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Picture never opened");
                vj_tag_disable(t1);
                return -1;
            }
            VJFrame *pframe = vj_picture_get( p->pic );
            veejay_memcpy(buffer[0],pframe->data[0], len);
            veejay_memcpy(buffer[1],pframe->data[1], uv_len);
            veejay_memcpy(buffer[2],pframe->data[2], uv_len);
        }
        break;
#endif
    case VJ_TAG_TYPE_MCAST:
    case VJ_TAG_TYPE_NET:
        if(!net_thread_get_frame( tag,dst )) {
            if(vj_tag_buffer_render_frame(tag, dst))
                goto TAG_HAVE_FRAME;
            return 0; //failed to get frame
        }
        break;
    case VJ_TAG_TYPE_YUV4MPEG:
        res = vj_yuv_get_frame(vj_tag_input->stream[tag->index],buffer);
        if( res == -1 )
        {
            if(vj_tag_buffer_render_frame(tag, dst))
                goto TAG_HAVE_FRAME;
            vj_tag_set_active(t1,0);
            return -1;
        }
        break;
#ifdef SUPPORT_READ_DV2
    case VJ_TAG_TYPE_DV1394:
        vj_dv1394_read_frame( vj_tag_input->dv1394[tag->index], buffer , abuffer,vj_tag_input->pix_fmt);
        break;
#endif
    case VJ_TAG_TYPE_SHM:
        {
            vj_tag_shm_state *state = (vj_tag_shm_state*)tag->priv;
            if(!tag->active || !state)
                return 0;
            const uint64_t previous_sequence = state->sequence;
            const int read_result = vj_shm_read_latest(state->slave,
                                                       state->transport_frame->data,
                                                       state->capacity,
                                                       &state->sequence);
            if(read_result < 0)
                return -1;
            if(read_result > 0) {
                if(previous_sequence == UINT64_MAX)
                    veejay_msg(VEEJAY_MSG_INFO,
                               "Native SHM input key %d received first frame (sequence %llu)",
                               state->key,
                               (unsigned long long)state->sequence);
                if(state->converter)
                    yuv_convert_and_scale(state->converter,
                                          state->transport_frame,
                                          state->output_frame);
            }
            int sizes[4] = { dst->len, dst->uv_len, dst->uv_len, 0 };
            vj_frame_copy(state->output_frame->data, dst->data, sizes);
        }
        break;
    case VJ_TAG_TYPE_GENERATOR:
        if( tag->generator ) {
            plug_process_frame(tag->generator, NULL, 0, dst, tag->genargs,
                               plug_instance_get_num_parameters(tag->generator),
                               -1.0);
        }
        break;
    case VJ_TAG_TYPE_NDI:
        if(!tag->active || !vj_ndi_receiver_get_video((vj_ndi_receiver*)tag->priv, dst)) {
            if(vj_tag_buffer_render_frame(tag, dst))
                goto TAG_HAVE_FRAME;
            return 0;
        }
        break;
    case VJ_TAG_TYPE_AVFORMAT:
        if(!tag->active)
            return 0; // not allowed to enter get_frame
        if(!avformat_thread_get_frame( tag,dst,_tag_info->real_fps )) //TODO: net and avformat seem to be the same, just like all other types. use a modular structure
        {
            if(vj_tag_buffer_render_frame(tag, dst))
                goto TAG_HAVE_FRAME;
            return 0; // failed to get frame
        }
        break;
    case VJ_TAG_TYPE_COLOR:
        dummy_rgb_apply( dst, tag->color_r,tag->color_g,tag->color_b );
        break;
    case VJ_TAG_TYPE_CLONE:
        {
            int t2 = tag->video_channel;
            vj_tag *tag2 = vj_tag_get(t2);
            if(tag2 && tag2->clone == 0)
                tag2->clone ++; //@ auto restore

            if( vj_tag_get_frame(t2, dst, NULL) <= 0 ) {
                dummy_rgb_apply( dst, 0,0,0 );
            }
        }
        break;
    case VJ_TAG_TYPE_NONE:
        break;
        default:
        break;
    }


    vj_tag_buffer_capture_frame(tag, buffer, len, uv_len);
    vj_tag_buffer_render_frame(tag, dst);

TAG_HAVE_FRAME:
    vj_cali_process_frame(tag,buffer[0],buffer[1],buffer[2],width,height,uv_len,tag->genargs);

    return 1;
}

int vj_tag_sprint_status( int tag_id,int tag_count, int samples,int cache,int sa, int ca, int pfps,
    int frame,int mode,int ts,int record_sample_id, int record_tag_id, int curfps, uint32_t lo, uint32_t hi, int macro, char *str,
    int feedback, int global_fx, int vims_mirror )
{
    vj_tag *tag;
    tag = vj_tag_get(tag_id);
    if(!tag)
        return 0;

    int e_a, e_d, e_s;
    //@ issue #60
    if(record_sample_id > 0)
    {
        sample_info *rs = sample_get(record_sample_id);
        if(rs) {
            e_a = rs->encoder_active;
            e_d = rs->encoder_frames_to_record;
            e_s = rs->encoder_total_frames_recorded;
        }
        else {
            e_a = 0;
            e_d = 0;
            e_s = 0;
        }
    }
    else if(record_tag_id > 0)
    {
        vj_tag *rt = vj_tag_get(record_tag_id);
        if(rt) {
            e_a = rt->encoder_active;
            e_d = rt->encoder_frames_to_record;
            e_s = rt->encoder_total_frames_recorded;
        }
        else {
            e_a = 0;
            e_d = 0;
            e_s = 0;
        }
    }
    else
    {
        e_a = tag->encoder_active;
        e_d = tag->encoder_frames_to_record;
        e_s = tag->encoder_total_frames_recorded;
    }

    char *ptr = str;
    ptr = vj_sprintf( ptr, pfps ); // 0
    ptr = vj_sprintf( ptr, frame );
    ptr = vj_sprintf( ptr, mode );
    ptr = vj_sprintf( ptr, tag_id );
    ptr = vj_sprintf( ptr, tag->effect_toggle ); // 4
    ptr = vj_sprintf( ptr, tag->color_r );
    ptr = vj_sprintf( ptr, tag->color_g );
    ptr = vj_sprintf( ptr, tag->color_b ); // 7
    *ptr++ = '0'; // 8
    *ptr++ = ' ';
    ptr = vj_sprintf( ptr, e_a);
    ptr = vj_sprintf( ptr, e_d );
    ptr = vj_sprintf( ptr, e_s );
    ptr = vj_sprintf( ptr, samples ); // 12
    ptr = vj_sprintf( ptr, tag->source_type ); 
    ptr = vj_sprintf( ptr, tag->n_frames ); 
    ptr = vj_sprintf( ptr, tag->selected_entry );
    ptr = vj_sprintf( ptr, ts ); // 16
    ptr = vj_sprintf( ptr, cache );
    ptr = vj_sprintf( ptr, curfps );
    ptr = vj_sprintf( ptr, (int) lo ); // 19
    ptr = vj_sprintf( ptr, (int) hi ); // 20
    ptr = vj_sprintf( ptr, sa ); // 21
    ptr = vj_sprintf( ptr, ca ); // 22
    ptr = vj_sprintf( ptr, (int) tag->fader_val );
    *ptr++ = '0';
    *ptr++ = ' ';
    ptr = vj_sprintf( ptr, macro ); 
    ptr = vj_sprintf( ptr, tag->subrender); // 26
    ptr = vj_sprintf( ptr, tag->fade_method);
    ptr = vj_sprintf( ptr, tag->fade_entry );
    ptr = vj_sprintf( ptr, tag->fade_alpha );
    ptr = vj_sprintf( ptr, tag->loop_stat ); // 30
    ptr = vj_sprintf( ptr, tag->loop_stat_stop);
    ptr = vj_sprintf( ptr, tag->transition_active);
    ptr = vj_sprintf( ptr, tag->transition_length);
    ptr = vj_sprintf( ptr, tag->transition_shape); // 34
    ptr = vj_sprintf( ptr, feedback ); // 35
    ptr = vj_sprintf( ptr, tag_count ); // 36
    ptr = vj_sprintf( ptr, global_fx );
    ptr = vj_sprintf( ptr, vims_mirror );
    return 0;
}

#ifdef HAVE_XML2
static void tagParseArguments(xmlDocPtr doc, xmlNodePtr cur, int *arg)
{
    int argIndex = 0;
    if (cur == NULL)
        return;

    while (cur != NULL && argIndex < SAMPLE_MAX_PARAMETERS)
    {
        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_ARGUMENT))
        {
            arg[argIndex] = get_xml_int( doc, cur );
            argIndex++;
        }
        cur = cur->next;
    }
}
static  void tagParseKeys( xmlDocPtr doc, xmlNodePtr cur, void *port )
{
    if(!cur)
        return;

    while (cur != NULL)
    {
        if( !xmlStrcmp( cur->name, (const xmlChar*) "KEYFRAMES" ))
        {
            keyframe_xml_unpack( doc, cur->xmlChildrenNode, port );
        }
        cur = cur->next;
    }
}

static void tagParseEffect(xmlDocPtr doc, xmlNodePtr cur, vj_tag *tag, int identity)
{
    int effect_id = -1;
    int arg[SAMPLE_MAX_PARAMETERS];
    int source_type = 0;
    int channel = 0;
    int e_flag = 0, a_flag = 0;
    int kf_status = 0;
    int kf_type = 0;
    int chain_index = 0;
    int volume = 0;
    xmlNodePtr anim = NULL;
    int beat = 0;
    uint32_t beat_param_mask = SAMPLE_BEAT_PARAM_MASK_ALL;

    veejay_memset( arg, 0, sizeof(arg));

    if (cur == NULL)
        return;


    while (cur != NULL)
    {
        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTID)) {
            effect_id = get_xml_int( doc, cur );
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTPOS)) {
            chain_index = get_xml_int( doc, cur );
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTSOURCE)) {
            source_type = get_xml_int( doc, cur );
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTCHANNEL)) {
            channel = get_xml_int( doc, cur );
        }

        if( !xmlStrcmp(cur->name, (const xmlChar*) "ANIM" ))
        {
            anim = cur->xmlChildrenNode;
        }

        if(!xmlStrcmp( cur->name, (const xmlChar*) "kf_status" )) {
            kf_status = get_xml_int( doc, cur );
        }

        if(!xmlStrcmp( cur->name, (const xmlChar*) "kf_type" )) {
            kf_type = get_xml_int( doc, cur );
        }
        if(!xmlStrcmp( cur->name, (const xmlChar*) "beat_flag" )) {
            beat = get_xml_int( doc,cur );
        }

        if(!xmlStrcmp( cur->name, (const xmlChar*) "beat_param_mask" )) {
            beat_param_mask = ((uint32_t)get_xml_int(doc, cur)) & SAMPLE_BEAT_PARAM_MASK_ALL;
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTACTIVE)) {
            e_flag = get_xml_int( doc, cur );
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_ARGUMENTS)) {
            tagParseArguments(doc, cur->xmlChildrenNode, arg );
        }
        
        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTAUDIOFLAG)) {
            a_flag = get_xml_int( doc, cur );
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTAUDIOVOLUME)) {
            volume = get_xml_int( doc, cur );
        }

        cur = cur->next;
    }

    if (effect_id != -1) {
        int ret = sample_chain_apply_full(
            tag->effect_chain,
            chain_index,
            effect_id,
            arg,
            (anim ? 1 : 0),
            channel,
            source_type,
            e_flag,
            a_flag,
            volume,
            kf_status,
            kf_type,
            beat,
            beat_param_mask
        );

        if (ret == 0) {
            veejay_msg(VEEJAY_MSG_ERROR, "Error parsing effect %d (pos %d)", effect_id, chain_index);
        }
        else {
            if(anim)
            {        
                tagParseKeys( doc, anim, tag->effect_chain[chain_index]->kf);
            }
        }
    }

}

static void tagParseEffects(xmlDocPtr doc, xmlNodePtr cur, vj_tag *tag, int identity)
{
    int effectIndex = 0;
    while (cur != NULL && effectIndex < SAMPLE_MAX_EFFECTS) {
        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECT)) {
            tagParseEffect(doc, cur->xmlChildrenNode, tag, identity);
            effectIndex++;
        }
        cur = cur->next;
    }
}

static void tagParseCalibration( xmlDocPtr doc, xmlNodePtr cur, int dst_sample , void *vp)
{
    /* calibration data is not restored from stream lists; the element is accepted and ignored */
}
static void tag_copy_rec_info(vj_tag *target, vj_tag *source) {
    target->encoder_active = source->encoder_active;
    target->encoder_file = source->encoder_file;
    target->encoder_format = source->encoder_format;
    target->encoder_frames_recorded = source->encoder_frames_recorded;
    target->encoder_frames_to_record = source->encoder_frames_to_record;
    target->encoder_height = source->encoder_height;
    target->encoder_width = source->encoder_width;
    target->encoder_total_frames_recorded = source->encoder_total_frames_recorded;

    strncpy(target->encoder_destination, source->encoder_destination, sizeof(source->encoder_destination) - 1);
    target->encoder_destination[sizeof(target->encoder_destination) - 1] = '\0';
}

void tagParseStreamFX(char *sampleFile, xmlDocPtr doc, xmlNodePtr cur, void *font, void *vp, SampleLoadMode load_mode)
{
    int fx_on=0, id=0, source_id=0, source_type=0;
    char *source_file = NULL;
    char *extra_data = NULL;
    int col[3] = {0,0,0};
    int fader_active=0, fader_val=0, fader_dir=0, fade_method=0,fade_alpha = 0,fade_entry = -1,opacity=0, nframes=0, loop_stat_stop=1;
    int fade_kf_status = 0, fade_kf_type = 0, fade_kf_audio_mode = 0, fade_kf_audio_source = 0, fade_kf_audio_amount = 0;
    void *fade_kf = NULL;
    vj_fx_transport_t fx_transport;
    vj_fx_transport_init(&fx_transport);
    int stream_buffer_length = 0;
    xmlNodePtr fx[32];
    veejay_memset( fx, 0, sizeof(fx));
    int k = 0;
    int subrender = 0;
    int genargs[SAMPLE_MAX_PARAMETERS];
    int genargs_count = 0;
    int transition_shape = 0;
    int transition_active = 0;
    int transition_length = 0;
    xmlNodePtr subs = NULL;
    xmlNodePtr cali = NULL;
    xmlNodePtr macro = NULL;
    void *d = vj_font_get_dict( font );

    while (cur != NULL)
    {
        if( !xmlStrcmp(cur->name, (const xmlChar*) XMLTAG_SAMPLEID )) {
            id = get_xml_int( doc, cur );
        } else if( !xmlStrcmp(cur->name, (const xmlChar*) "source_id" ) ) {
            source_id = get_xml_int(doc,cur);
        } else if ( !xmlStrcmp(cur->name, (const xmlChar*) "source_type" ) ) {
            source_type = get_xml_int(doc,cur);
        } else if( !xmlStrcmp(cur->name, (const xmlChar*) "source_file" ) ) {
            source_file = get_xml_str(doc,cur);
        } else if( !xmlStrcmp(cur->name, (const xmlChar*) "extra_data" )) {
            extra_data = get_xml_str(doc,cur);
        } else if(! xmlStrcmp(cur->name, (const xmlChar*) "red" ) ) {
            col[0] = get_xml_int(doc,cur);
        } else if(! xmlStrcmp(cur->name, (const xmlChar*) "green" ) ) {
            col[1] = get_xml_int(doc,cur);
        } else if(! xmlStrcmp(cur->name, (const xmlChar*) "blue" )) {
            col[2] = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_CHAIN_ENABLED)) {
            fx_on = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name,(const xmlChar *) XMLTAG_FADER_ACTIVE)) {
            fader_active = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name,(const xmlChar *) XMLTAG_FADER_VAL)) {
            fader_val = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name,(const xmlChar *) XMLTAG_FADE_METHOD)) {
            fade_method = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name,(const xmlChar *) XMLTAG_FADE_ALPHA)) {
            fade_alpha = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name,(const xmlChar *) XMLTAG_FADE_ENTRY)) {
            fade_entry = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name,(const xmlChar *) XMLTAG_FADE_KF_STATUS)) {
            fade_kf_status = get_xml_int(doc,cur) ? 1 : 0;
        } else if (!xmlStrcmp(cur->name,(const xmlChar *) XMLTAG_FADE_KF_TYPE)) {
            fade_kf_type = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name,(const xmlChar *) XMLTAG_FADE_KF_AUDIO_MODE)) {
            fade_kf_audio_mode = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name,(const xmlChar *) XMLTAG_FADE_KF_AUDIO_SOURCE)) {
            fade_kf_audio_source = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name,(const xmlChar *) XMLTAG_FX_TRANSPORT)) {
            vj_fx_transport_xml_load(doc, cur, &fx_transport);
        } else if (!xmlStrcmp(cur->name,(const xmlChar *) XMLTAG_FADE_KF_AUDIO_AMOUNT)) {
            fade_kf_audio_amount = vj_tag_chain_fade_clamp255(get_xml_int(doc,cur));
        } else if (!xmlStrcmp(cur->name,(const xmlChar *) XMLTAG_FADE_KF_ANIM)) {
            if(!fade_kf)
                fade_kf = vpn(VEVO_ANONYMOUS_PORT);
            if(fade_kf)
                tagParseKeys(doc, cur->xmlChildrenNode, fade_kf);
        } else if (!xmlStrcmp(cur->name,(const xmlChar*) XMLTAG_FADER_DIRECTION)) {
            fader_dir = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name,(const xmlChar*) "opacity" ) ) {
            opacity = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name,(const xmlChar*) "nframes" ) ) {
            nframes = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name,(const xmlChar*) "stream_buffer_length" ) ) {
            stream_buffer_length = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name, (const xmlChar*) "SUBTITLES" )) {
            subs = cur->xmlChildrenNode;
        } else if (!xmlStrcmp(cur->name, (const xmlChar*) "calibration" )) {
            cali = cur->xmlChildrenNode;
        } else if (!xmlStrcmp(cur->name, (const xmlChar*) XMLTAG_MACRO )) {
        	macro = cur->xmlChildrenNode;
        } else if (!xmlStrcmp(cur->name, (const xmlChar*) "subrender" )) {
            subrender = get_xml_int(doc,cur);
        } else if( !xmlStrcmp(cur->name, (const xmlChar*) "loop_stat_stop")) {
        	loop_stat_stop = get_xml_int(doc,cur);
        } else if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTS)) {
            if (k < (int)(sizeof(fx) / sizeof(fx[0]))) {
                fx[k] = cur->xmlChildrenNode;
                k++;
            }
        } else  if(!xmlStrcmp(cur->name, (const xmlChar*) XMLTAG_TRANSITION_SHAPE)) {
            transition_shape = get_xml_int(doc,cur);
        } else if(!xmlStrcmp(cur->name, (const xmlChar*) XMLTAG_TRANSITION_LENGTH)) {
            transition_length = get_xml_int(doc,cur);
        } else if(!xmlStrcmp(cur->name, (const xmlChar*) XMLTAG_TRANSITION_ACTIVE)) {
            transition_active = get_xml_int(doc,cur);
        }
        else if( !xmlStrcmp(cur->name, (const xmlChar*) "generator_args") ||
                 !xmlStrcmp(cur->name, (const xmlChar*) "stream_args")) {
            char *gargs = get_xml_str(doc,cur);
            genargs_count = (gargs == NULL ? 0: sscanf(gargs,
                "%d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d",
                &genargs[0],  &genargs[1],  &genargs[2],  &genargs[3],
                &genargs[4],  &genargs[5],  &genargs[6],  &genargs[7],
                &genargs[8],  &genargs[9],  &genargs[10], &genargs[11],
                &genargs[12], &genargs[13], &genargs[14], &genargs[15]));
        }

        cur = cur->next;
    }

    if( id > 0 )
    {
        int zer = 0;
        if( source_type == VJ_TAG_TYPE_V4L && extra_data )  
            sscanf( extra_data, "%d",&zer );    

        int n_id = id;

        vj_tag *cur_tag = vj_tag_get( id );
        int identity = 0;

        if( cur_tag ) {
            char *cur_src_file = cur_tag->source_name;
            int   type = cur_tag->source_type;

            if(cur_src_file && source_file) {
                if(strcmp(cur_tag->source_name, source_file) == 0 && type == source_type) {
                    identity = 1; // do we have it already
                    veejay_msg(VEEJAY_MSG_DEBUG, "We have stream %d already (source %s, type %d)", id, source_file, type);
                }
            }
        }

        if(!identity) {  //its something else
            if(cur_tag) {
                cur_tag->id = -n_id;
                vj_tag_put(cur_tag); // change id of old tag 
                veejay_msg(VEEJAY_MSG_DEBUG, "Updated stream id to %d (to be deleted)", cur_tag->id);
            }

            // source changes
            n_id = vj_tag_new( source_type, source_file, _tag_info->nstreams,_tag_info->current_edit_list,
                _tag_info->pixel_format, source_id,zer, _tag_info->settings->composite );

            veejay_msg(VEEJAY_MSG_DEBUG, "Created new stream %d from %s:%d", n_id, source_file, source_type);
        }

        if(n_id > 0 )
        {
            vj_tag *tag = vj_tag_get( n_id );
            tag->id = n_id;
            tag->effect_toggle = fx_on;
            tag->fader_active = fader_active;
            tag->fader_val = fader_val;
            tag->fade_method = fade_method;
            tag->fade_alpha = fade_alpha;
            tag->fade_entry = fade_entry;
            tag->fade_kf = fade_kf;
            fade_kf = NULL;
            tag->fade_kf_status = fade_kf_status;
            tag->fade_kf_type = fade_kf_type;
            tag->fade_kf_audio_mode = fade_kf_audio_mode;
            tag->fade_kf_audio_source = fade_kf_audio_source;
            tag->fade_kf_audio_amount = fade_kf_audio_amount;
            fx_transport.rng = tag->fx_transport.rng;
            tag->fx_transport = fx_transport;
            if(tag->fade_kf_status)
                tag->fader_active = SAMPLE_FADER_CURVE;
            tag->fader_direction = fader_dir;
            tag->opacity = opacity;
            tag->nframes = nframes;
            if(nframes > 0)
                tag->n_frames = nframes;
            tag->subrender = subrender;
            tag->loop_stat_stop = (loop_stat_stop < 1 ? 1 : loop_stat_stop);
            tag->transition_active = transition_active;
            tag->transition_shape = transition_shape;
            tag->transition_length = transition_length;
            if(stream_buffer_length > 0)
                vj_tag_set_buffer_length(n_id, stream_buffer_length);

            switch( source_type )
            {
                case VJ_TAG_TYPE_COLOR:
                    vj_tag_set_stream_color( id, col[0],col[1],col[2] );
                    break;
                case VJ_TAG_TYPE_GENERATOR:
                    for(int i = 0; i < genargs_count; i ++ ) {
                        tag->genargs[i] = genargs[i];
                    }
                    break;
                default:
                    for(int i = 0; i < genargs_count; i ++ ) {
                        tag->genargs[i] = genargs[i];
                    }
                    break;
            }

            if( subs )
            {
                char tmp[512];
                snprintf(tmp, sizeof(tmp), "%s-SUB-s%d.srt", sampleFile, id);
                vj_font_set_dict( font, tag->dict );
                vj_font_load_srt( font, tmp );
                vj_font_xml_unpack( doc,subs, font );
            }

            if( cali ) 
            {
                tagParseCalibration( doc, cali, id, vp );
            }

            if( macro ) 
            {
                vj_macro_load( tag->macro, doc, macro );
                int lss = vj_macro_get_loop_stat_stop(tag->macro);
                if( lss > tag->loop_stat_stop ) {
                    tag->loop_stat_stop = lss;
                }
            }
            
            int q;
            for( q = 0; q < k ; q ++ )
            {
                if(fx[q] )
                    tagParseEffects(doc, fx[q], tag, identity );
            }

            if(identity) {
                sample_move_fx_pointers(tag->effect_chain, cur_tag->effect_chain);
                tag_copy_rec_info(tag, cur_tag);
            }

            if(!identity && cur_tag) {
                veejay_msg(VEEJAY_MSG_DEBUG, "Deleted stream %d ", cur_tag->id);
                vj_tag_del(cur_tag->id,1);
            }
        }
        else {
            // entity is invalid, scan for usage
            vj_tag_find_refs_and_delete(1, id);
            sample_find_refs_and_delete(1, id);
        }
    }

    vj_font_set_dict( font, d );
}

static void tagCreateArguments(xmlNodePtr node, int *arg, int argcount)
{
    int i;
    for (i = 0; i < argcount; i++) {
        put_xml_int( node, XMLTAG_ARGUMENT, arg[i] );
    }
}

static void tagCreateKeys(xmlNodePtr node, int argcount, void *port )
{
    int i;
    for ( i = 0; i < argcount ; i ++ )
    {
        xmlNodePtr childnode = xmlNewChild( node, NULL,(const xmlChar*) "KEYFRAMES",NULL );
        keyframe_xml_pack( childnode, port, i );
    }
}
    
static void tagCreateEffect(xmlNodePtr node, sample_eff_chain * effect, int position)
{
    xmlNodePtr childnode;

    put_xml_int( node, XMLTAG_EFFECTPOS, position );
    put_xml_int( node, XMLTAG_EFFECTID, effect->effect_id );
    put_xml_int( node, XMLTAG_EFFECTACTIVE, effect->e_flag );
    put_xml_int( node, XMLTAG_EFFECTSOURCE, effect->source_type );
    put_xml_int( node, XMLTAG_EFFECTCHANNEL, effect->channel );
    put_xml_int( node, XMLTAG_EFFECTAUDIOFLAG, effect->a_flag );
    put_xml_int( node, XMLTAG_EFFECTAUDIOVOLUME, effect->volume );
    put_xml_int( node, "kf_status", effect->kf_status );
    put_xml_int( node, "kf_type", effect->kf_type );
    put_xml_int( node, "beat_flag", effect->beat_flag );
    put_xml_int( node, "beat_param_mask", (int)sample_eff_chain_beat_param_mask(effect) );

    childnode = xmlNewChild(node, NULL, (const xmlChar *) XMLTAG_ARGUMENTS, NULL);
    tagCreateArguments(childnode, effect->arg,vje_get_num_params(effect->effect_id));

    childnode = xmlNewChild(node, NULL, (const xmlChar*) "ANIM", NULL );
    tagCreateKeys( childnode, vje_get_num_params(effect->effect_id), effect->kf ); 
}

static void tagCreateEffects(xmlNodePtr node, sample_eff_chain ** effects)
{
    int i;
    xmlNodePtr childnode;

    for (i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
        if (effects[i]->effect_id != -1) {
            childnode = xmlNewChild(node, NULL, (const xmlChar *) XMLTAG_EFFECT,NULL);
            tagCreateEffect(childnode, effects[i], i);
        }
    }
}
    
void tagCreateStream(xmlNodePtr node, vj_tag *tag, void *font, void *vp)
{   
    put_xml_int( node, XMLTAG_SAMPLEID, tag->id );
    put_xml_int( node, XMLTAG_CHAIN_ENABLED, tag->effect_toggle );
    put_xml_int( node, "source_type", tag->source_type );
    put_xml_int( node, "source_id", tag->video_channel );
    put_xml_str( node, "source_file", tag->source_name );
    put_xml_int( node, "subrender", tag->subrender );
    put_xml_int( node, "loop_stat_stop", tag->loop_stat_stop );
    if(tag->extra )
    {
        put_xml_str( node, "extra_data", tag->extra );
    }
    
    put_xml_int( node, "red", tag->color_r );
    put_xml_int( node, "green", tag->color_g );
    put_xml_int( node, "blue", tag->color_b );

    put_xml_int( node, "nframes", tag->n_frames );
    if(vj_tag_get_buffer_length(tag->id) > 0)
        put_xml_int( node, "stream_buffer_length", vj_tag_get_buffer_length(tag->id) );
    put_xml_int( node, "opacity", tag->opacity );
    put_xml_int( node, XMLTAG_FADER_ACTIVE, tag->fader_active );
    put_xml_int( node, XMLTAG_FADE_METHOD, tag->fade_method );
    put_xml_int( node, XMLTAG_FADE_ALPHA, tag->fade_alpha );
    put_xml_int( node, XMLTAG_FADE_ENTRY, tag->fade_entry );
    put_xml_int( node, XMLTAG_FADER_INC, tag->fader_inc );
    put_xml_int( node, XMLTAG_FADER_VAL, tag->fader_val );
    put_xml_int( node, XMLTAG_FADER_DIRECTION, tag->fader_direction );
    put_xml_int( node, XMLTAG_FADE_KF_STATUS, tag->fade_kf_status );
    put_xml_int( node, XMLTAG_FADE_KF_TYPE, tag->fade_kf_type );
    put_xml_int( node, XMLTAG_FADE_KF_AUDIO_MODE, tag->fade_kf_audio_mode );
    put_xml_int( node, XMLTAG_FADE_KF_AUDIO_SOURCE, tag->fade_kf_audio_source );
    put_xml_int( node, XMLTAG_FADE_KF_AUDIO_AMOUNT, tag->fade_kf_audio_amount );
    vj_fx_transport_xml_save( node, &tag->fx_transport );
    if(tag->fade_kf) {
        xmlNodePtr fade_anim = xmlNewChild(node, NULL, (const xmlChar*) XMLTAG_FADE_KF_ANIM, NULL);
        xmlNodePtr fade_key = xmlNewChild(fade_anim, NULL, (const xmlChar*) "KEYFRAMES", NULL);
        keyframe_xml_pack(fade_key, tag->fade_kf, VJ_KF_PARAM_CHAIN_OPACITY);
    }

    put_xml_int( node, XMLTAG_TRANSITION_SHAPE, tag->transition_shape);
    put_xml_int( node, XMLTAG_TRANSITION_ACTIVE, tag->transition_active);
    put_xml_int( node, XMLTAG_TRANSITION_LENGTH, tag->transition_length);

    put_xml_int( node, XMLTAG_LOOP_STAT, tag->loop_stat);
    put_xml_int( node, XMLTAG_LOOP_STAT_STOP, tag->loop_stat_stop);

    vj_font_xml_pack( node, font );


    if(tag->source_type == VJ_TAG_TYPE_GENERATOR ||
       tag->source_type == VJ_TAG_TYPE_CALI ||
       tag->source_type == VJ_TAG_TYPE_V4L ||
       tag->source_type == VJ_TAG_TYPE_VLOOPBACK ||
       tag->source_type == VJ_TAG_TYPE_NET ||
       tag->source_type == VJ_TAG_TYPE_MCAST ||
       tag->source_type == VJ_TAG_TYPE_AVFORMAT ||
       tag->source_type == VJ_TAG_TYPE_NDI ||
       tag->source_type == VJ_TAG_TYPE_YUV4MPEG ||
       tag->source_type == VJ_TAG_TYPE_DV1394 ||
       tag->source_type == VJ_TAG_TYPE_PICTURE) {
        int *genargs = tag->genargs;
        char out_buf[1024];
        snprintf(out_buf, sizeof(out_buf),
             "%d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d",
             genargs[0],  genargs[1],  genargs[2],  genargs[3],
             genargs[4],  genargs[5],  genargs[6],  genargs[7],
             genargs[8],  genargs[9],  genargs[10], genargs[11],
             genargs[12], genargs[13], genargs[14], genargs[15]);
        put_xml_str(node, tag->source_type == VJ_TAG_TYPE_GENERATOR ? "generator_args" : "stream_args", out_buf);
    }

    xmlNodePtr childnode =  xmlNewChild(node, NULL, (const xmlChar *) XMLTAG_EFFECTS, NULL);

    tagCreateEffects(childnode, tag->effect_chain);

    childnode = xmlNewChild( node, NULL, (const xmlChar*) XMLTAG_MACRO, NULL );

    vj_macro_store( tag->macro, childnode );

}

void    tag_writeStream( char *file, int n, xmlNodePtr node, void *font, void *vp )
{
    vj_tag *tag = vj_tag_get(n);
    if(!tag) {
         veejay_msg(VEEJAY_MSG_ERROR, "Stream %d does not exist", n);
         return;
    }
    char tmp[2048];
    void *d = vj_font_get_dict( font );
    snprintf(tmp,sizeof(tmp), "%s-SUB-s%d.srt", file,tag->id );

    if( tag->dict )
    {
        vj_font_set_dict( font, tag->dict );
        vj_font_save_srt( font, tmp );

        vj_font_set_dict( font, d );
    }

    tagCreateStream(node,  tag , font,vp);
}

#endif
