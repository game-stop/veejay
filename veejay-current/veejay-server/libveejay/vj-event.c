/*
 * Linux VeeJay
 *
 * Copyright(C)2002-2008 Niels Elburg <nwelburg@gmail.com>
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
#include <dirent.h>
#include <fcntl.h>
#include <ctype.h>
#include <stdint.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <limits.h>
#ifdef HAVE_SDL
#include <SDL2/SDL.h>
#endif
#include <stdarg.h>
#include <signal.h>
#include <time.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/random.h>
#include <veejaycore/defs.h>
#include <veejaycore/hash.h>
#include <libvje/vje.h>
#include <veejaycore/vjmem.h>
#include <veejaycore/vj-msg.h>
#include <veejaycore/vj-client.h>
#include <veejaycore/atomic.h>
#include <libsubsample/subsample.h>
#include <libveejay/vj-lib.h>
#include <libveejay/vj-geometry.h>
#include <libveejay/vj-perform.h>
#include <libveejay/audioscratcher.h>
#include <libveejay/libveejay.h>
#include <libveejay/vj-viewport.h>
#include <libveejay/vj-composite.h>
#include <libveejay/vj-shm.h>
#include <libveejay/vj-macro.h>
#include <libveejay/vj-sdl.h>
#include <libel/vj-avcodec.h>
#include <libsamplerec/samplerecord.h>
#include <veejaycore/mpegconsts.h>
#include <veejaycore/mpegtimecode.h>
#include <veejaycore/vims.h>

#ifndef VIMS_EDITLIST_MOVE_RANGE
#define VIMS_EDITLIST_MOVE_RANGE 454
#endif
#include <veejaycore/yuvconv.h>
#include <libveejay/vj-event.h>
#ifdef HAVE_JACK
#include <libveejay/vj-jack.h>
#include <libveejay/vj-audio-beat.h>
#include <libveejay/vj-audio-sync.h>
#ifndef VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX
#define VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX 3
#endif
#ifndef VJ_AUDIO_BEAT_ACTION_BREAK_BEAT
#define VJ_AUDIO_BEAT_ACTION_BREAK_BEAT 4
#endif
#endif
#include <libstream/vj-tag.h>
#include <libstream/vj-vloopback.h>
#include <veejaycore/lzo.h>
#include <libveejay/vjkf.h>
#ifdef HAVE_GL
#include <libveejay/gl.h>
#endif
#ifdef USE_GDK_PIXBUF
#include <libel/pixbuf.h>
#endif
#include <veejaycore/vevo.h>
#include <veejaycore/libvevo.h>
#include <libveejay/vj-OSC.h>
#include <veejaycore/vj-server.h>
#include <libveejay/vj-perf.h>
#include <libveejay/vj-output-graph.h>
#include <libveejay/vevo.h>
#include <libveejay/vj-misc.h>
#include <libveejay/vj-audio-peaks.h>
#include <libveejay/vj-audio-dynamics.h>
#include <libveejay/vj-audio-mux.h>
#include <libvjxml/vj-xml.h>
/* Highest possible SDL Key identifier */
#define MAX_SDL_KEY (3 * SDL_SCANCODE_LAST) + 1  
#define MSG_MIN_LEN   4 /* stripped ';' */
#ifdef HAVE_FREETYPE
#include <libveejay/vj-font.h>
#endif

#include <libstream/vj-net.h>
#include <libstream/vj-ndi.h>

#ifdef HAVE_V4L2
#include <libstream/v4l2utils.h>
#endif

#include <libplugger/plugload.h>
#include <libvje/internal.h>
#include <libvje/libvje.h>

#ifdef STRICT_CHECKING
#include <assert.h>
#endif

#define MAX_ARGUMENTS (SAMPLE_MAX_PARAMETERS + 8)

/* Implemented by liblavplayvj.c. Keep preview demand and lifetime handling at
 * the output instance, where the projection source storage is owned. */
void veejay_output_request_pre_projection_preview(veejay_t *info);
void *veejay_output_lock_pre_projection_preview_frame(veejay_t *info,
                                                       VJFrame *frame);
void veejay_output_unlock_pre_projection_preview_frame(void *token);

#ifndef VIMS_SAMPLE_SYNC_SAMPLELIST
#define VIMS_SAMPLE_SYNC_SAMPLELIST 122
#endif
#ifndef VIMS_SAMPLE_LOAD_SAMPLELIST_B64
#define VIMS_SAMPLE_LOAD_SAMPLELIST_B64 123
#endif
#ifndef VIMS_GET_SAMPLELIST
#define VIMS_GET_SAMPLELIST 450
#endif


static int use_bw_preview_ = 0;
static int _last_known_num_args = 0;
static hash_t *BundleHash = NULL;
static uint8_t *sample_image_buffer = NULL;

static int vj_event_valid_mode(int mode) {
    switch(mode) {
     case VJ_PLAYBACK_MODE_SAMPLE:
     case VJ_PLAYBACK_MODE_TAG:
     case VJ_PLAYBACK_MODE_PLAIN:
     return 1;
     default:
        veejay_msg(0, "Playback mode %d is invalid", mode);
        break;
    }

    return 0;
}

static uint32_t vj_event_random_u32(void)
{
    uint32_t value = 0;
    ssize_t n;

    do {
        n = getrandom(&value, sizeof(value), GRND_NONBLOCK);
    } while(n < 0 && errno == EINTR);

    if(n == (ssize_t)sizeof(value))
        return value;

    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t)now.tv_nsec ^ (uint32_t)now.tv_sec ^
           (uint32_t)getpid() ^ (uint32_t)(uintptr_t)&value;
}

static int vj_event_random_inclusive(int maximum)
{
    if(maximum <= 0)
        return 0;

    const uint32_t bound = (uint32_t)maximum + 1u;
    const uint32_t threshold = (UINT32_MAX - bound + 1u) % bound;
    uint32_t value;

    do {
        value = vj_event_random_u32();
    } while(value < threshold);

    return (int)(value % bound);
}

/* define the function pointer to any event */
typedef void (*vj_event)(void *ptr, const char format[], va_list ap);

extern int veejay_edit_move(veejay_t *info, editlist *el, long start, long end, long destination);
extern int veejay_output_switch_source(veejay_t *info, const char *host, int port);
extern int veejay_output_switch_source_shm(veejay_t *info, int port, int32_t key);
extern int veejay_output_disconnect_source(veejay_t *info);

void vj_event_create_effect_bundle(veejay_t * v,char *buf, int key_id, int key_mod );

/* struct for runtime initialization of event handlers */
typedef struct {
    int list_id;            // VIMS id
    vj_event act;           // function pointer
} vj_events;

static  vj_events   net_list[VIMS_MAX];
static  int     override_keyboard = 0;
#ifdef HAVE_SDL
typedef struct
{
    vj_events   *vims;
    int     key_symbol;
    int     key_mod;
    int     arg_len;
    char        *arguments;
    int     event_id;
} vj_keyboard_event;

static hash_t *keyboard_events = NULL;
static hash_t *keyboard_eventid_map = NULL;


// maximum number of key combinations
#define MAX_KEY_MNE (SDL_NUM_SCANCODES * 16)
static  vj_keyboard_event *keyboard_event_map_[MAX_KEY_MNE];

typedef struct
{
    int key_symbol;
    int key_mod;
    char    *args;
    int arg_len;
    void    *next;
} vims_key_list;

#endif

static int _recorder_format = ENCODER_MJPEG;

#define SEND_BUF 256000

#define VJ_SAMPLELIST_B64_MAX   (16u * 1024u * 1024u)
#define VJ_SAMPLELIST_XML_MAX   (12u * 1024u * 1024u)
#define VJ_LONG_VIMS_PAYLOAD_MAX 99999999u
#define VJ_SAMPLELIST_REPLY_MAX 999999u


static  char    *get_print_buf(int size) {
    int s = size;
    if( s<= 0)
        s = SEND_BUF;
    char *res = (char*) vj_calloc(sizeof(char) * s );
    return res;
}

static const char vj_b64_table[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static char *vj_base64_encode_mem(const uint8_t *src, size_t len, size_t *out_len)
{
    if(out_len)
        *out_len = 0;

    if(!src || len == 0 || len > VJ_SAMPLELIST_XML_MAX || len > (SIZE_MAX - 2u))
        return NULL;

    size_t olen = ((len + 2) / 3) * 4;
    if(olen == 0 || olen > VJ_SAMPLELIST_B64_MAX || olen == SIZE_MAX)
        return NULL;

    char *out = (char*) vj_malloc(olen + 1);
    if(!out)
        return NULL;

    size_t i = 0;
    size_t j = 0;
    while(i < len) {
        uint32_t a = src[i++];
        uint32_t b = (i < len) ? src[i++] : 0;
        uint32_t c = (i < len) ? src[i++] : 0;
        uint32_t triple = (a << 16) | (b << 8) | c;

        out[j++] = vj_b64_table[(triple >> 18) & 0x3f];
        out[j++] = vj_b64_table[(triple >> 12) & 0x3f];
        out[j++] = (i - 1 <= len) ? vj_b64_table[(triple >> 6) & 0x3f] : '=';
        out[j++] = (i <= len) ? vj_b64_table[triple & 0x3f] : '=';
    }

    size_t mod = len % 3;
    if(mod) {
        out[olen - 1] = '=';
        if(mod == 1)
            out[olen - 2] = '=';
    }

    out[olen] = '\0';
    if(out_len)
        *out_len = olen;
    return out;
}

static int vj_b64_value(unsigned char c)
{
    if(c >= 'A' && c <= 'Z') return c - 'A';
    if(c >= 'a' && c <= 'z') return c - 'a' + 26;
    if(c >= '0' && c <= '9') return c - '0' + 52;
    if(c == '+') return 62;
    if(c == '/') return 63;
    if(c == '=') return -2;
    if(c == '\r' || c == '\n' || c == '\t' || c == ' ') return -3;
    return -1;
}

static uint8_t *vj_base64_decode_mem(const char *src, size_t len, size_t *out_len)
{
    if(out_len)
        *out_len = 0;

    if(!src || len == 0 || len > VJ_SAMPLELIST_B64_MAX)
        return NULL;

    size_t clean_len = 0;
    for(size_t i = 0; i < len; i++) {
        int v = vj_b64_value((unsigned char)src[i]);
        if(v == -1)
            return NULL;
        if(v != -3) {
            clean_len++;
            if(clean_len > VJ_SAMPLELIST_B64_MAX)
                return NULL;
        }
    }

    if(clean_len == 0 || (clean_len % 4) != 0)
        return NULL;

    if(clean_len > ((SIZE_MAX / 3u) * 4u))
        return NULL;

    size_t max_out = (clean_len / 4) * 3;
    if(max_out == SIZE_MAX || max_out > VJ_SAMPLELIST_XML_MAX)
        return NULL;

    uint8_t *out = (uint8_t*) vj_malloc(max_out + 1);
    if(!out)
        return NULL;

    int q[4];
    int qn = 0;
    size_t j = 0;
    int pad_seen = 0;

    for(size_t i = 0; i < len; i++) {
        int v = vj_b64_value((unsigned char)src[i]);
        if(v == -3)
            continue;
        if(v == -2) {
            v = 0;
            pad_seen++;
        }
        else if(pad_seen) {
            free(out);
            return NULL;
        }

        q[qn++] = v;
        if(qn == 4) {
            uint32_t triple = ((uint32_t)q[0] << 18) |
                              ((uint32_t)q[1] << 12) |
                              ((uint32_t)q[2] << 6) |
                               (uint32_t)q[3];
            out[j++] = (uint8_t)((triple >> 16) & 0xff);
            if(pad_seen < 2)
                out[j++] = (uint8_t)((triple >> 8) & 0xff);
            if(pad_seen < 1)
                out[j++] = (uint8_t)(triple & 0xff);
            qn = 0;
        }
    }

    if(j == 0 || j > VJ_SAMPLELIST_XML_MAX) {
        free(out);
        return NULL;
    }

    out[j] = 0;
    if(out_len)
        *out_len = j;
    return out;
}

static char *vj_file_to_base64(const char *path, size_t *out_len)
{
    if(out_len)
        *out_len = 0;

    FILE *fp = fopen(path, "rb");
    if(!fp)
        return NULL;

    if(fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }

    long flen = ftell(fp);
    if(flen <= 0 || flen > (long)VJ_SAMPLELIST_XML_MAX) {
        fclose(fp);
        return NULL;
    }

    if(fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }

    uint8_t *buf = (uint8_t*) vj_malloc((size_t)flen + 1);
    if(!buf) {
        fclose(fp);
        return NULL;
    }

    size_t got = fread(buf, 1, (size_t)flen, fp);
    fclose(fp);

    if(got != (size_t)flen) {
        free(buf);
        return NULL;
    }

    char *b64 = vj_base64_encode_mem(buf, got, out_len);
    free(buf);
    return b64;
}

static int vj_samplelist_private_temp_base(char *base, size_t base_size)
{
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    struct stat st;

    if(runtime && runtime[0]) {
        int n = snprintf(base, base_size, "%s", runtime);
        if(n > 0 && n < (int)base_size &&
           lstat(base, &st) == 0 && S_ISDIR(st.st_mode) &&
           st.st_uid == geteuid() && (st.st_mode & (S_IWGRP | S_IWOTH)) == 0)
            return 1;
    }

    const char *home = getenv("HOME");
    if(!home || !home[0])
        return 0;

    char root[PATH_MAX];
    int n = snprintf(root, sizeof(root), "%s/.veejay", home);
    if(n <= 0 || n >= (int)sizeof(root))
        return 0;

    if(mkdir(root, 0700) != 0 && errno != EEXIST)
        return 0;

    if(lstat(root, &st) != 0 || !S_ISDIR(st.st_mode) ||
       st.st_uid != geteuid() || (st.st_mode & (S_IWGRP | S_IWOTH)) != 0)
        return 0;

    n = snprintf(base, base_size, "%s/tmp", root);
    if(n <= 0 || n >= (int)base_size)
        return 0;

    if(mkdir(base, 0700) != 0 && errno != EEXIST)
        return 0;

    if(lstat(base, &st) != 0 || !S_ISDIR(st.st_mode) ||
       st.st_uid != geteuid() || (st.st_mode & (S_IRWXG | S_IRWXO)) != 0)
        return 0;

    return 1;
}

static char *vj_samplelist_temp_file(char **dir_out)
{
    if(dir_out)
        *dir_out = NULL;

    char base[PATH_MAX];
    if(!vj_samplelist_private_temp_base(base, sizeof(base)))
        return NULL;

    char tmpl[PATH_MAX];
    int template_len = snprintf(tmpl, sizeof(tmpl),
                                "%s/veejay-samplelist-sync-XXXXXX", base);
    if(template_len <= 0 || template_len >= (int)sizeof(tmpl))
        return NULL;

    char *dir = mkdtemp(tmpl);
    if(!dir)
        return NULL;

    char *dir_copy = vj_strdup(dir);
    if(!dir_copy) {
        rmdir(dir);
        return NULL;
    }

    size_t len = strlen(dir_copy) + 1 + strlen("samplelist.sl") + 1;
    if(len > PATH_MAX) {
        rmdir(dir_copy);
        free(dir_copy);
        return NULL;
    }

    char *path = (char*) vj_malloc(len);
    if(!path) {
        rmdir(dir_copy);
        free(dir_copy);
        return NULL;
    }

    snprintf(path, len, "%s/%s", dir_copy, "samplelist.sl");

    if(dir_out)
        *dir_out = dir_copy;
    else
        free(dir_copy);

    return path;
}

static void vj_samplelist_cleanup_temp(const char *dir, const char *path)
{
    if(path) {
        unlink(path);
        char sidecar[PATH_MAX];
        int n = sample_highest();
        for(int i = 1; i <= n; i++) {
            int len = snprintf(sidecar, sizeof(sidecar), "%s-SUB-%d.srt", path, i);
            if(len > 0 && len < (int)sizeof(sidecar))
                unlink(sidecar);
        }
    }

    if(dir)
        rmdir(dir);
}

static char *vj_event_samplelist_to_base64(veejay_t *v, size_t *out_len)
{
    if(out_len)
        *out_len = 0;

    if(!v || !v->uc)
        return NULL;

    char *dir = NULL;
    char *tmp = vj_samplelist_temp_file(&dir);
    if(!tmp)
        return NULL;

    char *b64 = NULL;
    if(sample_writeToFile(tmp, v->composite, v->seq, v->font, v->uc->sample_id, v->uc->playback_mode))
        b64 = vj_file_to_base64(tmp, out_len);

    vj_samplelist_cleanup_temp(dir, tmp);
    free(tmp);
    free(dir);
    return b64;
}

static int vj_event_parse_samplelist_b64_arg(const char *arg, const char **b64, size_t *b64_len)
{
    if(!arg || !b64 || !b64_len)
        return 0;

    unsigned long declared = 0;
    int n = 0;

    if(sscanf(arg, "%8lu%n", &declared, &n) != 1 || n != 8)
        return 0;

    if(declared == 0 || declared > VJ_SAMPLELIST_B64_MAX)
        return 0;

    size_t available = 0;
    const char *payload = arg + n;
    while(available < (size_t)declared && payload[available] != '\0')
        available++;

    if(available < (size_t)declared)
        return 0;

    *b64 = payload;
    *b64_len = (size_t)declared;
    return 1;
}

static char *vj_event_pack_samplelist_b64_arg(const char *b64, size_t b64_len, size_t *out_len)
{
    if(out_len)
        *out_len = 0;

    if(!b64 || b64_len == 0 || b64_len > VJ_SAMPLELIST_B64_MAX)
        return NULL;

    if(b64_len > VJ_LONG_VIMS_PAYLOAD_MAX - 8u)
        return NULL;

    size_t len = b64_len + 8;
    char *out = (char*) vj_malloc(len + 1);
    if(!out)
        return NULL;

    snprintf(out, 9, "%08zu", b64_len);
    memcpy(out + 8, b64, b64_len);
    out[len] = '\0';

    if(out_len)
        *out_len = len;
    return out;
}

static int vj_event_send_long_vims(vj_client *client, int vims_id, const char *arg, size_t arg_len)
{
    char prefix[8];
    int prefix_len = snprintf(prefix, sizeof(prefix), "%03d:", vims_id);

    if(!client || !arg || arg_len == 0 || prefix_len <= 0 || prefix_len >= (int)sizeof(prefix))
        return 0;

    if(arg_len > VJ_LONG_VIMS_PAYLOAD_MAX)
        return 0;

    size_t msg_len = (size_t)prefix_len + arg_len + 1;
    if(msg_len > VJ_LONG_VIMS_PAYLOAD_MAX || msg_len > INT_MAX)
        return 0;

    unsigned char *message = (unsigned char*)vj_malloc(msg_len);
    if(!message)
        return 0;

    memcpy(message, prefix, (size_t)prefix_len);
    memcpy(message + prefix_len, arg, arg_len);
    message[prefix_len + arg_len] = ';';

    int ret = vj_client_send_long(client, V_CMD, message, (int)msg_len);
    free(message);

    return ret > 0;
}

static int vj_event_load_samplelist_base64_len(veejay_t *v, const char *b64, size_t b64_len)
{
    if(!v || !b64 || b64_len == 0 || b64_len > VJ_SAMPLELIST_B64_MAX)
        return 0;

    size_t xml_len = 0;
    uint8_t *xml = vj_base64_decode_mem(b64, b64_len, &xml_len);
    if(!xml || xml_len == 0 || xml_len > VJ_SAMPLELIST_XML_MAX) {
        if(xml)
            free(xml);
        return 0;
    }

    char *dir = NULL;
    char *tmp = vj_samplelist_temp_file(&dir);
    if(!tmp) {
        free(xml);
        return 0;
    }

    FILE *fp = fopen(tmp, "wb");
    if(!fp) {
        free(xml);
        vj_samplelist_cleanup_temp(dir, tmp);
        free(tmp);
        free(dir);
        return 0;
    }

    size_t put = fwrite(xml, 1, xml_len, fp);
    int close_ok = (fclose(fp) == 0);
    free(xml);

    if(put != xml_len || !close_ok) {
        vj_samplelist_cleanup_temp(dir, tmp);
        free(tmp);
        free(dir);
        return 0;
    }

    int id = v->uc ? v->uc->sample_id : 0;
    int mode = v->uc ? v->uc->playback_mode : 0;
    int ok = sample_readFromFile(tmp, v->composite, v->seq, v->font, v->edit_list, &id, &mode, SAMPLE_LOAD_UPDATE);
    if(ok && v->uc && id > 0 && mode >= 0) {
        v->uc->sample_id = id;
        v->uc->playback_mode = mode;
    }

    vj_samplelist_cleanup_temp(dir, tmp);
    free(tmp);
    free(dir);
    return ok;
}


#define MAX_VIMS_ARGUMENTS 16

static void vj_event_sample_next1( veejay_t *v );
static int vj_sequence_bank_valid(int bank);
static unsigned int vj_sequence_next_revision(unsigned int revision);
static void vj_sequence_store_active_bank(sequencer_t *s);
static seq_sample_t *vj_sequence_edit_bank_samples(sequencer_t *s, int bank)
{
    vj_sequence_store_active_bank(s);

    if(bank == s->active_bank)
        return s->samples;

    return s->banks[bank].samples;
}

static int vj_sequence_count_slots(seq_sample_t *samples)
{
    int count = 0;

    for(int i = 0; i < MAX_SEQUENCES; i++)
        if(samples[i].sample_id > 0)
            count++;

    return count;
}

static void vj_sequence_touch_bank(sequencer_t *s, int bank)
{
    s->revision = vj_sequence_next_revision(s->revision);
    s->banks[bank].revision = vj_sequence_next_revision(s->banks[bank].revision);

    if(bank == s->active_bank) {
        vj_sequence_store_active_bank(s);
        return;
    }

    s->banks[bank].size = vj_sequence_count_slots(s->banks[bank].samples);
}

static void vj_sequence_load_bank(sequencer_t *s, int bank);
static int vj_sequence_selected_duration(veejay_t *v);
static void vj_event_release_beat_transport_for_source_switch(veejay_t *v);
static void vj_event_rearm_sequence_transition(veejay_t *v);


static int vj_sequence_pattern_payload_valid(const char *data, size_t data_len)
{
    if(!data)
        return 0;
    if(data_len == 0)
        return 1;
    if((data_len & 3u) != 0)
        return 0;

    int padding = 0;
    for(size_t i = 0; i < data_len; i++) {
        int value = vj_b64_value((unsigned char)data[i]);

        if(value == -1 || value == -3)
            return 0;
        if(value == -2) {
            padding++;
            if(padding > 2)
                return 0;
        }
        else if(padding) {
            return 0;
        }
    }

    return 1;
}

static int vj_sequence_pattern_store(sequencer_t *seq,
                                     int version,
                                     const char *data,
                                     size_t data_len)
{
    char *copy = NULL;

    if(!seq || !data || data_len > VJ_SEQUENCE_PATTERN_DATA_MAX ||
       !vj_sequence_pattern_payload_valid(data, data_len))
        return 0;

    copy = (char*)vj_malloc(data_len + 1);
    if(!copy)
        return 0;

    if(data_len > 0)
        veejay_memcpy(copy, data, data_len);
    copy[data_len] = '\0';

    if(seq->vims_pattern_data)
        free(seq->vims_pattern_data);

    seq->vims_pattern_data = copy;
    seq->vims_pattern_length = data_len;
    seq->vims_pattern_revision = vj_sequence_next_revision(seq->vims_pattern_revision);

    if(version < 1)
        version = 1;
    else if(version > 99999999)
        version = 99999999;

    snprintf(seq->vims_pattern_format,
             sizeof(seq->vims_pattern_format),
             "gvr-vims-pattern-b64-v%d",
             version);

    return 1;
}

static void vj_sequence_pattern_clear(sequencer_t *seq)
{
    if(!seq)
        return;

    if(seq->vims_pattern_data) {
        free(seq->vims_pattern_data);
        seq->vims_pattern_data = NULL;
    }

    seq->vims_pattern_length = 0;
    seq->vims_pattern_revision = vj_sequence_next_revision(seq->vims_pattern_revision);

    if(seq->vims_pattern_format[0] == '\0')
        snprintf(seq->vims_pattern_format,
                 sizeof(seq->vims_pattern_format),
                 "%s",
                 "gvr-vims-pattern-b64-v1");
}

static long long vj_sequence_slot_duration(veejay_t *v,
                                           int sample_id,
                                           int type,
                                           int *known)
{
    long long base = 0;
    long long loops = 1;

    if(known)
        *known = 0;

    if(sample_id <= 0)
        return 0;

    if(type == VJ_PLAYBACK_MODE_SAMPLE) {
        int start;
        int end;
        int speed;
        int looptype;
        int dup;
        long long span;

        if(!sample_exists(sample_id))
            return -1;

        start = sample_get_startFrame(sample_id);
        end = sample_get_endFrame(sample_id);
        speed = abs(sample_get_speed(sample_id));
        if(speed < 1 &&
           v && v->settings && v->uc &&
           v->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE &&
           v->uc->sample_id == sample_id &&
           atomic_load_int(&v->settings->current_playback_speed) == 0)
            speed = abs(v->settings->previous_playback_speed);

        looptype = sample_get_looptype(sample_id);
        dup = sample_get_framedup(sample_id);

        if(start < 0 || end < start || speed < 1)
            return -1;

        span = 1LL + (long long)(end - start);
        base = (span + speed - 1) / speed;

        if(dup > 1) {
            if(base > LLONG_MAX / dup)
                return -1;
            base *= dup;
        }

        if(looptype == 2) {
            if(base > LLONG_MAX / 2)
                return -1;
            base *= 2;
        }
        else if(looptype == 3) {
            base = sample_get_frame_length(sample_id);
        }

        loops = sample_get_loop_stat_stop(sample_id);
    }
    else {
        if(!vj_tag_exists(sample_id))
            return -1;

        base = vj_tag_get_n_frames(sample_id);
        loops = vj_tag_get_loop_stat_stop(sample_id);
    }

    if(base < 1)
        return -1;
    if(loops < 1)
        loops = 1;

    if(base > (LLONG_MAX / loops))
        return -1;

    if(known)
        *known = 1;

    return base * loops;
}

extern int  _vj_server_del_client(vj_server * vje, int link_id);
extern int       vj_event_exists( int id );
extern void vj_perform_record_offline_disarm(veejay_t *info);
extern const char *vj_perform_record_effective_audio_source_name(veejay_t *info);
#ifdef HAVE_JACK
extern int veejay_audio_beat_push_config_ex(veejay_t *info,
                                            int freeze_ms,
                                            int cooldown_ms,
                                            int threshold,
                                            int input_channels,
                                            int scratch_sensitivity,
                                            int source_loss_pause);
extern void vj_perform_audio_source_transition_guard_ex(int blocks,
                                                        const char *reason,
                                                        int old_source,
                                                        int new_source,
                                                        int sync_mode,
                                                        int mute);
#endif

static char *to_master_buf = NULL;
static int to_master_size = 0;
static int to_master_capacity = 128;
static int to_master_n_queued = 0;

// forward decl
int vj_event_get_video_format(void)
{
    return _recorder_format;
}

#ifdef HAVE_JACK
extern void vj_perform_record_audio_source_reset(veejay_t *info);
extern int veejay_audio_sync_wav_profile_set(veejay_t *info, int profile, const char *path, int loop);
extern int veejay_audio_sync_wav_profile_clear(veejay_t *info, int profile);
extern int veejay_audio_sync_sample_profile_set(veejay_t *info, int sample_id, int source, int profile, int mode, long video_anchor, long wav_anchor_ms);
extern int veejay_audio_sync_sample_profile_clear(veejay_t *info, int sample_id);
extern int veejay_audio_sync_sample_profile_rearm(veejay_t *info, int sample_id);
extern int veejay_audio_sync_sample_apply_lock(veejay_t *info, int sample_id);
extern char *veejay_audio_sync_wav_slot_info(veejay_t *info);
extern void veejay_audio_sync_wav_slot_peaks(veejay_t *info, int profile, long long from_ms, long long to_ms, int buckets, vj_audio_peaks_result_t *res);
#endif

enum {
    VJ_ERROR_NONE=0,    
    VJ_ERROR_MODE=1,
    VJ_ERROR_EXISTS=2,
    VJ_ERROR_VIMS=3,
    VJ_ERROR_DIMEN=4,
    VJ_ERROR_MEM=5,
    VJ_ERROR_INVALID_MODE = 6,
};

#ifdef HAVE_SDL
typedef enum { //WARNING ; on change this think to update keyboard_event_map_[] !!!!
  VIMS_MOD_NONE  = 0x0000,
  VIMS_MOD_ALT= 0x0001,
  VIMS_MOD_CTRL= 0x0002,
  VIMS_MOD_SHIFT = 0x0004,
  VIMS_MOD_CAPSLOCK = 0x0008,
} KEYMod;

#define VIMS_MOD_ALT_SHIFT        VIMS_MOD_ALT|VIMS_MOD_SHIFT
#define VIMS_MOD_CTRL_SHIFT       VIMS_MOD_CTRL|VIMS_MOD_SHIFT
#define VIMS_MOD_CTRL_ALT         VIMS_MOD_CTRL|VIMS_MOD_ALT
#define VIMS_MOD_CTRL_ALT_SHIFT   VIMS_MOD_CTRL|VIMS_MOD_ALT|VIMS_MOD_SHIFT

static int vims_logging = 0;


#define EVENT_QUEUE_SIZE 384
typedef struct {
    SDL_Event events[EVENT_QUEUE_SIZE];
    int mods[EVENT_QUEUE_SIZE];
    volatile int head;
    volatile int tail;
} sdl_event_t;

static sdl_event_t EVENT_QUEUE;
static volatile int event_queue_full_reported = 0;

static struct {                 /* hardcoded keyboard layout (the default keys) */
    int event_id;           
    int key_sym;            
    KEYMod key_mod;
    const char *value;
} vj_event_default_sdl_keys[] = {

    { 0,0,0,NULL },
    { VIMS_PROJ_INC,                SDL_SCANCODE_LEFT,      VIMS_MOD_CTRL, "-1 0"   },
    { VIMS_PROJ_INC,                SDL_SCANCODE_RIGHT,     VIMS_MOD_CTRL, "1 0"    },
    { VIMS_PROJ_INC,                SDL_SCANCODE_UP,        VIMS_MOD_CTRL, "0 -1"   },
    { VIMS_PROJ_INC,                SDL_SCANCODE_DOWN,      VIMS_MOD_CTRL, "0 1"    },
    { VIMS_EFFECT_SET_BG,           SDL_SCANCODE_B,         VIMS_MOD_ALT,   NULL    },
    { VIMS_VIDEO_PLAY_FORWARD,      SDL_SCANCODE_KP_6,       VIMS_MOD_NONE,  NULL    },
    { VIMS_VIDEO_PLAY_BACKWARD,     SDL_SCANCODE_KP_4,       VIMS_MOD_NONE,  NULL    },
    { VIMS_VIDEO_PLAY_STOP,         SDL_SCANCODE_KP_5,       VIMS_MOD_NONE,  NULL    },
    { VIMS_VIDEO_SET_FREEZE,         SDL_SCANCODE_Z,      VIMS_MOD_NONE, NULL },
    { VIMS_VIDEO_PLAY_STOP_ALL,     SDL_SCANCODE_KP_5,      VIMS_MOD_SHIFT, NULL    },
    { VIMS_VIDEO_SKIP_FRAME,        SDL_SCANCODE_KP_9,       VIMS_MOD_NONE,  "1" },
    { VIMS_VIDEO_PREV_FRAME,        SDL_SCANCODE_KP_7,       VIMS_MOD_NONE,  "1" },
    { VIMS_VIDEO_SKIP_SECOND,       SDL_SCANCODE_KP_8,       VIMS_MOD_NONE,  NULL    },
    { VIMS_VIDEO_PREV_SECOND,       SDL_SCANCODE_KP_2,       VIMS_MOD_NONE,  NULL    },
    { VIMS_VIDEO_GOTO_START,        SDL_SCANCODE_KP_1,       VIMS_MOD_NONE,  NULL    },
    { VIMS_VIDEO_GOTO_END,          SDL_SCANCODE_KP_3,       VIMS_MOD_NONE,  NULL    },
    { VIMS_VIDEO_SET_SPEEDK,        SDL_SCANCODE_A,         VIMS_MOD_NONE,  "1" },
    { VIMS_VIDEO_SET_SPEEDK,        SDL_SCANCODE_S,         VIMS_MOD_NONE,  "2" },
    { VIMS_VIDEO_SET_SPEEDK,        SDL_SCANCODE_D,         VIMS_MOD_NONE,  "3" },
    { VIMS_VIDEO_SET_SPEEDK,        SDL_SCANCODE_F,         VIMS_MOD_NONE,  "4" },
    { VIMS_VIDEO_SET_SPEEDK,        SDL_SCANCODE_G,         VIMS_MOD_NONE,  "5" },
    { VIMS_VIDEO_SET_SPEEDK,        SDL_SCANCODE_H,         VIMS_MOD_NONE,  "6" },
    { VIMS_VIDEO_SET_SPEEDK,        SDL_SCANCODE_J,         VIMS_MOD_NONE,  "7" },
    { VIMS_VIDEO_SET_SPEEDK,        SDL_SCANCODE_K,         VIMS_MOD_NONE,  "8" },
    { VIMS_VIDEO_SET_SPEEDK,        SDL_SCANCODE_L,         VIMS_MOD_NONE,  "9" },
    { VIMS_VIDEO_SET_SLOW,          SDL_SCANCODE_A,         VIMS_MOD_ALT,   "1" },
    { VIMS_VIDEO_SET_SLOW,          SDL_SCANCODE_S,         VIMS_MOD_ALT,   "2" },
    { VIMS_VIDEO_SET_SLOW,          SDL_SCANCODE_D,         VIMS_MOD_ALT,   "3" },
    { VIMS_VIDEO_SET_SLOW,          SDL_SCANCODE_F,         VIMS_MOD_ALT,   "4" },
    { VIMS_VIDEO_SET_SLOW,          SDL_SCANCODE_G,         VIMS_MOD_ALT,   "5" },
    { VIMS_VIDEO_SET_SLOW,          SDL_SCANCODE_H,         VIMS_MOD_ALT,   "6" },
    { VIMS_VIDEO_SET_SLOW,          SDL_SCANCODE_J,         VIMS_MOD_ALT,   "7" },
    { VIMS_VIDEO_SET_SLOW,          SDL_SCANCODE_K,         VIMS_MOD_ALT,   "8" },
    { VIMS_VIDEO_SET_SLOW,          SDL_SCANCODE_L,         VIMS_MOD_ALT,   "9"    },
    { VIMS_SAMPLE_MIX_SET_SPEED,    SDL_SCANCODE_A,         VIMS_MOD_SHIFT,   "1" },
    { VIMS_SAMPLE_MIX_SET_SPEED,    SDL_SCANCODE_S,         VIMS_MOD_SHIFT,   "2" },
    { VIMS_SAMPLE_MIX_SET_SPEED,    SDL_SCANCODE_D,         VIMS_MOD_SHIFT,   "3" },
    { VIMS_SAMPLE_MIX_SET_SPEED,    SDL_SCANCODE_F,         VIMS_MOD_SHIFT,   "4" },
    { VIMS_SAMPLE_MIX_SET_SPEED,    SDL_SCANCODE_G,         VIMS_MOD_SHIFT,   "5" },
    { VIMS_SAMPLE_MIX_SET_SPEED,    SDL_SCANCODE_H,         VIMS_MOD_SHIFT,   "6" },
    { VIMS_SAMPLE_MIX_SET_SPEED,    SDL_SCANCODE_J,         VIMS_MOD_SHIFT,   "7" },
    { VIMS_SAMPLE_MIX_SET_SPEED,    SDL_SCANCODE_K,         VIMS_MOD_SHIFT,   "8" },
    { VIMS_SAMPLE_MIX_SET_SPEED,    SDL_SCANCODE_L,         VIMS_MOD_SHIFT,   "9" },
    { VIMS_SAMPLE_MIX_SET_DUP,      SDL_SCANCODE_A,         VIMS_MOD_ALT_SHIFT,   "1" },
    { VIMS_SAMPLE_MIX_SET_DUP,      SDL_SCANCODE_S,         VIMS_MOD_ALT_SHIFT,   "2" },
    { VIMS_SAMPLE_MIX_SET_DUP,      SDL_SCANCODE_D,         VIMS_MOD_ALT_SHIFT,   "3" },
    { VIMS_SAMPLE_MIX_SET_DUP,      SDL_SCANCODE_F,         VIMS_MOD_ALT_SHIFT,   "4" },
    { VIMS_SAMPLE_MIX_SET_DUP,      SDL_SCANCODE_G,         VIMS_MOD_ALT_SHIFT,   "5" },
    { VIMS_SAMPLE_MIX_SET_DUP,      SDL_SCANCODE_H,         VIMS_MOD_ALT_SHIFT,   "6" },
    { VIMS_SAMPLE_MIX_SET_DUP,      SDL_SCANCODE_J,         VIMS_MOD_ALT_SHIFT,   "7" },
    { VIMS_SAMPLE_MIX_SET_DUP,      SDL_SCANCODE_K,         VIMS_MOD_ALT_SHIFT,   "8" },
    { VIMS_SAMPLE_MIX_SET_DUP,      SDL_SCANCODE_L,         VIMS_MOD_ALT_SHIFT,   "9" },
#ifdef HAVE_SDL
    { VIMS_FULLSCREEN,              SDL_SCANCODE_F,         VIMS_MOD_CTRL,  "2"    },
#endif  
    { VIMS_CHAIN_ENTRY_DOWN,        SDL_SCANCODE_KP_MINUS,  VIMS_MOD_NONE,  "1" },
    { VIMS_CHAIN_ENTRY_UP,          SDL_SCANCODE_KP_PLUS,   VIMS_MOD_NONE,  "1" },
    { VIMS_CHAIN_ENTRY_CHANNEL_INC, SDL_SCANCODE_EQUALS,    VIMS_MOD_NONE,  NULL    },
    { VIMS_CHAIN_ENTRY_CHANNEL_DEC, SDL_SCANCODE_MINUS,     VIMS_MOD_NONE,  NULL    },
    { VIMS_CHAIN_ENTRY_SOURCE_TOGGLE,SDL_SCANCODE_SLASH,    VIMS_MOD_NONE,  NULL    }, // stream/sample
    { VIMS_CHAIN_ENTRY_INC_ARG,     SDL_SCANCODE_PAGEUP,    VIMS_MOD_NONE,  "0 1"   },
    { VIMS_CHAIN_ENTRY_INC_ARG,     SDL_SCANCODE_KP_PERIOD, VIMS_MOD_NONE,  "1 1"   },
    { VIMS_CHAIN_ENTRY_INC_ARG,     SDL_SCANCODE_PERIOD,    VIMS_MOD_NONE,  "2 1"   },
    { VIMS_CHAIN_ENTRY_INC_ARG,     SDL_SCANCODE_W,         VIMS_MOD_NONE,  "3 1"   },
    { VIMS_CHAIN_ENTRY_INC_ARG,     SDL_SCANCODE_R,         VIMS_MOD_NONE,  "4 1"   },
    { VIMS_CHAIN_ENTRY_INC_ARG,     SDL_SCANCODE_Y,         VIMS_MOD_NONE,  "5 1"   },
    { VIMS_CHAIN_ENTRY_INC_ARG,     SDL_SCANCODE_I,         VIMS_MOD_NONE,  "6 1"   },
    { VIMS_CHAIN_ENTRY_INC_ARG,     SDL_SCANCODE_P,         VIMS_MOD_NONE,  "7 1"   },
    { VIMS_CHAIN_ENTRY_DEC_ARG,     SDL_SCANCODE_PAGEDOWN,  VIMS_MOD_NONE,  "0 -1"  },
    { VIMS_CHAIN_ENTRY_DEC_ARG,     SDL_SCANCODE_KP_0,       VIMS_MOD_NONE,  "1 -1"  },
    { VIMS_CHAIN_ENTRY_DEC_ARG,     SDL_SCANCODE_COMMA,     VIMS_MOD_NONE,  "2 -1"  },
    { VIMS_CHAIN_ENTRY_DEC_ARG,     SDL_SCANCODE_Q,         VIMS_MOD_NONE,  "3 -1"  },
    { VIMS_CHAIN_ENTRY_DEC_ARG,     SDL_SCANCODE_E,         VIMS_MOD_NONE,  "4 -1"  },
    { VIMS_CHAIN_ENTRY_DEC_ARG,     SDL_SCANCODE_T,         VIMS_MOD_NONE,  "5 -1"  },
    { VIMS_CHAIN_ENTRY_DEC_ARG,     SDL_SCANCODE_U,         VIMS_MOD_NONE,  "6 -1"  },
    { VIMS_CHAIN_ENTRY_DEC_ARG,     SDL_SCANCODE_O,         VIMS_MOD_NONE,  "7 -1"  },
    { VIMS_TOGGLE_TRANSITIONS,      SDL_SCANCODE_T,         VIMS_MOD_SHIFT, NULL    },
    { VIMS_OSD,                     SDL_SCANCODE_O,         VIMS_MOD_CTRL,  NULL    },
    { VIMS_AUDIO_TOGGLE_MUTE,       SDL_SCANCODE_M,         VIMS_MOD_CTRL,  NULL    },
    { VIMS_COPYRIGHT,               SDL_SCANCODE_C,         VIMS_MOD_CTRL,  NULL    },
    { VIMS_COMPOSITE,               SDL_SCANCODE_I,         VIMS_MOD_CTRL,  NULL    },
    { VIMS_OSD_EXTRA,               SDL_SCANCODE_H,         VIMS_MOD_CTRL,  NULL    },
    { VIMS_PROJ_STACK,              SDL_SCANCODE_V,         VIMS_MOD_CTRL,  "1 0"   },
    { VIMS_PROJ_STACK,              SDL_SCANCODE_P,         VIMS_MOD_CTRL,  "0 1"   },
    { VIMS_PROJ_TOGGLE,             SDL_SCANCODE_A,         VIMS_MOD_CTRL,  NULL    },
    { VIMS_FRONTBACK,               SDL_SCANCODE_S,         VIMS_MOD_CTRL,  NULL    },
    { VIMS_RENDER_DEPTH,            SDL_SCANCODE_D,         VIMS_MOD_CTRL,  "2" },
  /*  { VIMS_SELECT_BANK,             SDL_SCANCODE_1,         VIMS_MOD_NONE,  "1" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_2,         VIMS_MOD_NONE,  "2" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_3,         VIMS_MOD_NONE,  "3" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_4,         VIMS_MOD_NONE,  "4" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_5,         VIMS_MOD_NONE,  "5" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_6,         VIMS_MOD_NONE,  "6" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_7,         VIMS_MOD_NONE,  "7" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_8,         VIMS_MOD_NONE,  "8" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_9,         VIMS_MOD_NONE,  "9" }, */
    { VIMS_SELECT_BANK,             SDL_SCANCODE_1,         VIMS_MOD_SHIFT, "1" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_2,         VIMS_MOD_SHIFT, "2" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_3,         VIMS_MOD_SHIFT, "3" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_4,         VIMS_MOD_SHIFT, "4" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_5,         VIMS_MOD_SHIFT, "5" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_6,         VIMS_MOD_SHIFT, "6" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_7,         VIMS_MOD_SHIFT, "7" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_8,         VIMS_MOD_SHIFT, "8" },
    { VIMS_SELECT_BANK,             SDL_SCANCODE_9,         VIMS_MOD_SHIFT, "9" },
    { VIMS_VIDEO_SET_FRAME_PERCENTAGE, SDL_SCANCODE_0,      VIMS_MOD_NONE, "0" },
    { VIMS_VIDEO_SET_FRAME_PERCENTAGE, SDL_SCANCODE_1,      VIMS_MOD_NONE, "10" },
    { VIMS_VIDEO_SET_FRAME_PERCENTAGE, SDL_SCANCODE_2,      VIMS_MOD_NONE, "20" },
    { VIMS_VIDEO_SET_FRAME_PERCENTAGE, SDL_SCANCODE_3,      VIMS_MOD_NONE, "30" },
    { VIMS_VIDEO_SET_FRAME_PERCENTAGE, SDL_SCANCODE_4,      VIMS_MOD_NONE, "40" },
    { VIMS_VIDEO_SET_FRAME_PERCENTAGE, SDL_SCANCODE_5,      VIMS_MOD_NONE, "50" },
    { VIMS_VIDEO_SET_FRAME_PERCENTAGE, SDL_SCANCODE_6,      VIMS_MOD_NONE, "60" },
    { VIMS_VIDEO_SET_FRAME_PERCENTAGE, SDL_SCANCODE_7,      VIMS_MOD_NONE, "70" },
    { VIMS_VIDEO_SET_FRAME_PERCENTAGE, SDL_SCANCODE_8,      VIMS_MOD_NONE, "80" },
    { VIMS_VIDEO_SET_FRAME_PERCENTAGE, SDL_SCANCODE_9,      VIMS_MOD_NONE, "90" },
    { VIMS_SELECT_ID,               SDL_SCANCODE_F1,        VIMS_MOD_NONE,  "1" },
    { VIMS_SELECT_ID,               SDL_SCANCODE_F2,        VIMS_MOD_NONE,  "2" },
    { VIMS_SELECT_ID,               SDL_SCANCODE_F3,        VIMS_MOD_NONE,  "3" },
    { VIMS_SELECT_ID,               SDL_SCANCODE_F4,        VIMS_MOD_NONE,  "4" },
    { VIMS_SELECT_ID,               SDL_SCANCODE_F5,        VIMS_MOD_NONE,  "5" },
    { VIMS_SELECT_ID,               SDL_SCANCODE_F6,        VIMS_MOD_NONE,  "6" },
    { VIMS_SELECT_ID,               SDL_SCANCODE_F7,        VIMS_MOD_NONE,  "7" },
    { VIMS_SELECT_ID,               SDL_SCANCODE_F8,        VIMS_MOD_NONE,  "8" },
    { VIMS_SELECT_ID,               SDL_SCANCODE_F9,        VIMS_MOD_NONE,  "9" },
    { VIMS_SELECT_ID,               SDL_SCANCODE_F10,       VIMS_MOD_NONE,  "10"    },
    { VIMS_SELECT_ID,               SDL_SCANCODE_F11,       VIMS_MOD_NONE,  "11"    },
    { VIMS_SELECT_ID,               SDL_SCANCODE_F12,       VIMS_MOD_NONE,  "12"    },
    { VIMS_RESUME_ID,               SDL_SCANCODE_F1,        VIMS_MOD_SHIFT,  "1" },
    { VIMS_RESUME_ID,               SDL_SCANCODE_F2,        VIMS_MOD_SHIFT,  "2" },
    { VIMS_RESUME_ID,               SDL_SCANCODE_F3,        VIMS_MOD_SHIFT,  "3" },
    { VIMS_RESUME_ID,               SDL_SCANCODE_F4,        VIMS_MOD_SHIFT,  "4" },
    { VIMS_RESUME_ID,               SDL_SCANCODE_F5,        VIMS_MOD_SHIFT,  "5" },
    { VIMS_RESUME_ID,               SDL_SCANCODE_F6,        VIMS_MOD_SHIFT,  "6" },
    { VIMS_RESUME_ID,               SDL_SCANCODE_F7,        VIMS_MOD_SHIFT,  "7" },
    { VIMS_RESUME_ID,               SDL_SCANCODE_F8,        VIMS_MOD_SHIFT,  "8" },
    { VIMS_RESUME_ID,               SDL_SCANCODE_F9,        VIMS_MOD_SHIFT,  "9" },
    { VIMS_RESUME_ID,               SDL_SCANCODE_F10,       VIMS_MOD_SHIFT,  "10"    },
    { VIMS_RESUME_ID,               SDL_SCANCODE_F11,       VIMS_MOD_SHIFT,  "11"    },
    { VIMS_RESUME_ID,               SDL_SCANCODE_F12,       VIMS_MOD_SHIFT,  "12"    },
    { VIMS_SET_PLAIN_MODE,          SDL_SCANCODE_KP_DIVIDE, VIMS_MOD_NONE,  NULL    },
    { VIMS_REC_AUTO_START,          SDL_SCANCODE_E,         VIMS_MOD_CTRL,  NULL    },
    { VIMS_REC_STOP,                SDL_SCANCODE_T,         VIMS_MOD_CTRL,  NULL    },
    { VIMS_REC_START,               SDL_SCANCODE_R,         VIMS_MOD_CTRL,  NULL    },
    { VIMS_CHAIN_TOGGLE,            SDL_SCANCODE_END,       VIMS_MOD_NONE,  NULL    },
    { VIMS_CHAIN_ENTRY_SET_STATE,   SDL_SCANCODE_END,       VIMS_MOD_ALT,   NULL    },  
    { VIMS_CHAIN_ENTRY_CLEAR,       SDL_SCANCODE_DELETE,    VIMS_MOD_NONE,  NULL    },
    { VIMS_FXLIST_INC,              SDL_SCANCODE_UP,        VIMS_MOD_NONE,  "1" },
    { VIMS_FXLIST_DEC,              SDL_SCANCODE_DOWN,      VIMS_MOD_NONE,  "1" },
    { VIMS_FXLIST_ADD,              SDL_SCANCODE_RETURN,    VIMS_MOD_NONE,  "1"    },
    { VIMS_FXLIST_ADD,              SDL_SCANCODE_RETURN,    VIMS_MOD_SHIFT, "0"    },
    { VIMS_SET_SAMPLE_START,        SDL_SCANCODE_LEFTBRACKET,VIMS_MOD_NONE, NULL    },
    { VIMS_SET_SAMPLE_END,          SDL_SCANCODE_RIGHTBRACKET,VIMS_MOD_NONE,    NULL    },
    { VIMS_SAMPLE_SET_MARKER_START, SDL_SCANCODE_LEFTBRACKET,VIMS_MOD_ALT,  NULL    },
    { VIMS_SAMPLE_SET_MARKER_END,   SDL_SCANCODE_RIGHTBRACKET,VIMS_MOD_ALT, NULL    },
    { VIMS_SAMPLE_TOGGLE_LOOP,      SDL_SCANCODE_KP_MULTIPLY,VIMS_MOD_NONE,NULL },
    { VIMS_SAMPLE_TOGGLE_RAND_LOOP, SDL_SCANCODE_KP_MULTIPLY, VIMS_MOD_SHIFT },
    { VIMS_SWITCH_SAMPLE_STREAM,    SDL_SCANCODE_ESCAPE,    VIMS_MOD_NONE, NULL },
    { VIMS_PRINT_INFO,              SDL_SCANCODE_HOME,      VIMS_MOD_NONE, NULL },
    { VIMS_OSL,                     SDL_SCANCODE_HOME,      VIMS_MOD_CTRL, NULL },
    { VIMS_SAMPLE_CLEAR_MARKER,     SDL_SCANCODE_BACKSPACE, VIMS_MOD_NONE, NULL },
    { VIMS_SAMPLE_HOLD_FRAME,       SDL_SCANCODE_PAUSE,     VIMS_MOD_NONE, "0 0 5" },
    { VIMS_COLOR_VIBRANCE,          SDL_SCANCODE_N,         VIMS_MOD_NONE, "-1" },
    { VIMS_COLOR_VIBRANCE,          SDL_SCANCODE_M,         VIMS_MOD_NONE, "1" },
    { 0,0,0,NULL },
};
#endif

#define VIMS_REQUIRE_ALL_PARAMS (1<<0)          /* all params needed */
#define VIMS_DONT_PARSE_PARAMS (1<<1)       /* dont parse arguments */
#define VIMS_LONG_PARAMS (1<<3)             /* long string arguments (bundle, plugin) */
#define VIMS_ALLOW_ANY (1<<4)               /* use defaults when optional arguments are not given */            


struct {
    int vims_id;
} dont_forward_vims[] = {
    { VIMS_QUIT },
    { VIMS_CLOSE },
    { VIMS_VIEWPORT },
    { VIMS_FRONTBACK },
    { VIMS_PROJECTION },
    { VIMS_COMPOSITE },
    { VIMS_DEBUG_LEVEL },
    { VIMS_RESIZE_SDL_SCREEN },
    { VIMS_FULLSCREEN },
    { VIMS_OSL },
    { VIMS_OSD_EXTRA },
    { VIMS_COPYRIGHT },
    { VIMS_OSD },
    { VIMS_PROJ_INC },
    { VIMS_PROJ_DEC },
    { VIMS_PROJ_SET_POINT },
    { VIMS_PROJ_STACK },
    { VIMS_PROJ_TOGGLE },
    { VIMS_OUTPUT_Y4M_START },
    { VIMS_OUTPUT_Y4M_STOP },
    { VIMS_VLOOPBACK_START },
    { VIMS_VLOOPBACK_STOP },
    { VIMS_EDITLIST_COPY },
    { VIMS_EDITLIST_DEL },
    { VIMS_EDITLIST_ADD },
    { VIMS_EDITLIST_CUT },
    { VIMS_EDITLIST_CROP },
    { VIMS_EDITLIST_MOVE_RANGE },
    { VIMS_EDITLIST_ADD_SAMPLE },
    { VIMS_EDITLIST_SAVE },
    { VIMS_EDITLIST_LOAD },
#ifdef HAVE_XML2
    { VIMS_SAMPLE_SAVE_SAMPLELIST },
    { VIMS_SAMPLE_SYNC_SAMPLELIST },
    { VIMS_SAMPLE_LOAD_SAMPLELIST_B64 },
#endif
    { VIMS_BUNDLE_FILE },
    { VIMS_BUNDLE_SAVE },
    { VIMS_VIDEO_SYNC_START },
    { VIMS_VIDEO_TRANSITION_TAKE },
    { VIMS_VIDEO_SYNC_ADJUST },

    { VIMS_AUDIO_SYNC_STATUS },
    { VIMS_AUDIO_SYNC_MODE },
    { VIMS_AUDIO_SYNC_JACK },
    { VIMS_AUDIO_SYNC_WAV },
    { VIMS_AUDIO_SYNC_WAV_PROFILE_SET },
    { VIMS_AUDIO_SYNC_WAV_PROFILE_CLEAR },
    { VIMS_SAMPLE_AUDIO_SYNC_SET },
    { VIMS_SAMPLE_AUDIO_SYNC_CLEAR },
    { VIMS_SAMPLE_AUDIO_SYNC_REARM },
    { VIMS_SAMPLE_AUDIO_SYNC_APPLY_LOCK },
    { VIMS_AUDIO_SYNC_WAV_SLOT_INFO },
    { VIMS_AUDIO_SYNC_WAV_PEAKS },
    { VIMS_SAMPLE_AUDIO_PEAKS },
    { VIMS_AUDIO_MUX_WAV },
    { VIMS_AUDIO_MUX_AUTO },
    { VIMS_AUDIO_SYNC_TARGET },
    { VIMS_AUDIO_SYNC_CORRECTION },
    { VIMS_AUDIO_SYNC_PRINT },

    { VIMS_PERF_STATUS },
    { VIMS_PERF_RESET },
    { VIMS_OUTPUT_GRAPH_STATUS },
    { VIMS_OUTPUT_PATTERN },
    { VIMS_OUTPUT_SLICE },
    { VIMS_OUTPUT_SLICE_ENABLE },
    { VIMS_INSTANCE_STATUS },
    { VIMS_OUTPUT_GRAPH_RESET },
    { VIMS_NDI_STATUS },
    { VIMS_NDI_SOURCES },
    { VIMS_SHM_WRITER },
    { VIMS_STREAM_NEW_SHARED },
    { VIMS_STREAM_NEW_UNICAST },
    { VIMS_NDI_INPUT_SET },
    { VIMS_NDI_OUTPUT_SET },
    { VIMS_INPUT_ROUTE_REMOVE },
    { VIMS_INPUT_ROUTE_SELECT },
    { VIMS_ROUTING_STATUS },
    { VIMS_SDL_IDENTIFY },
    { VIMS_SDL_DISPLAY_SET },

    { -1 }
};

struct {
    int vims_id;
} optional_forward_vims[] = {
    { VIMS_SET_PLAY_MODE },
    { VIMS_SET_PLAIN_MODE },
    { VIMS_SET_MODE_AND_GO },
    { VIMS_SAMPLE_SELECT },
    { VIMS_STREAM_SELECT },
    { VIMS_VIDEO_SET_FRAME },
    { VIMS_VIDEO_GOTO_END },
    { VIMS_VIDEO_GOTO_START },
    { VIMS_VIDEO_PLAY_BACKWARD },
    { VIMS_VIDEO_PLAY_FORWARD },
    { VIMS_VIDEO_PLAY_STOP },
    { VIMS_VIDEO_PLAY_STOP_ALL },
    { VIMS_VIDEO_PREV_FRAME },
    { VIMS_VIDEO_PREV_SECOND },
    { VIMS_VIDEO_SKIP_SECOND },
    { VIMS_VIDEO_SKIP_FRAME },
    { VIMS_VIDEO_SET_FREEZE },
    { VIMS_VIDEO_SET_SLOW },
    { VIMS_VIDEO_SET_SPEED },
    { VIMS_VIDEO_SET_FRAME_PERCENTAGE },
    { VIMS_VIDEO_SET_SPEEDK },
    { VIMS_CHAIN_DISABLE },
    { VIMS_CHAIN_ENABLE },
    { VIMS_SWITCH_SAMPLE_STREAM },
    { VIMS_AUDIO_ENABLE },
    { VIMS_AUDIO_DISABLE },
    { VIMS_AUDIO_TOGGLE_MUTE },
    { VIMS_SELECT_BANK },
    { VIMS_SELECT_ID },
    { VIMS_SAMPLE_RAND_START },
    { VIMS_SAMPLE_RAND_STOP },
    { VIMS_RGB_PARAMETER_TYPE },
    { VIMS_RESUME_ID },
    { VIMS_TOGGLE_TRANSITIONS },
    { VIMS_COLOR_VIBRANCE },
    { VIMS_SET_SAMPLE_START },
    { VIMS_SET_SAMPLE_END },
    { VIMS_SEQUENCE_STATUS },
    { VIMS_SEQUENCE_DEL },
    { VIMS_SEQUENCE_ADD },
    { VIMS_GLOBAL_CHAIN },
    { VIMS_GLOBAL_CHAIN_COPY },
    { VIMS_SET_TRANSITION },
    { VIMS_CHAIN_FOLLOW_FADE },
    { VIMS_FONT_POS },
    { VIMS_FONT_COL },
    { VIMS_FONT_SIZE_FONT },
    { VIMS_SRT_ADD },
    { VIMS_SRT_DEL },
    { VIMS_SRT_UPDATE },
    { VIMS_SRT_LOAD },
    { VIMS_SRT_SELECT },
    { VIMS_SRT_SAVE },
    { VIMS_FEEDBACK },
    { -1 }
};

struct {
    int vims_id;
} nopm_forward_vims[] = {
    { VIMS_SET_MODE_AND_GO },
    { VIMS_SAMPLE_SELECT },
    { VIMS_STREAM_SELECT },
    { -1 }
};

static int never_forward_vims_cache_[1024];
static int maybe_forward_vims_cache_[1024];
static int atomic_vims_cache_[1024];

static inline int vj_event_never_forward_vims_id(int vims_id)
{
    switch(vims_id) {
#ifdef HAVE_XML2
        case VIMS_SAMPLE_SAVE_SAMPLELIST:
        case VIMS_SAMPLE_SYNC_SAMPLELIST:
        case VIMS_SAMPLE_LOAD_SAMPLELIST_B64:
            return 1;
#endif
        default:
            return 0;
    }
}

static void init_vims_forward_cache(void) {

    memset(never_forward_vims_cache_, 0, sizeof(never_forward_vims_cache_));

    for( int i = 0; dont_forward_vims[i].vims_id > 0; i ++ ) {
        never_forward_vims_cache_[
            dont_forward_vims[i].vims_id
        ] = 1;
    }

    memset(maybe_forward_vims_cache_, 0, sizeof(maybe_forward_vims_cache_));
    for( int i = 0; optional_forward_vims[i].vims_id > 0; i ++ ) {
        maybe_forward_vims_cache_[
            optional_forward_vims[i].vims_id
        ] = 1;
    }

    memset(atomic_vims_cache_, 0, sizeof(atomic_vims_cache_));
    for( int i = 0; nopm_forward_vims[i].vims_id > 0; i ++ ) {
        atomic_vims_cache_[
            nopm_forward_vims[i].vims_id
        ] = 1;
    }
}

static inline int vims_cache_slot_valid(int vims_id)
{
    return (vims_id > 0 && vims_id < (int)(sizeof(never_forward_vims_cache_) / sizeof(never_forward_vims_cache_[0])));
}

static inline int consume_vims_sample_id(int vims_id) {
    if( vims_cache_slot_valid(vims_id) && atomic_vims_cache_[ vims_id] )
        return 1;
    return 0;
}

static inline int is_forwarding_allowed(int vims_id, int vims_mirror) {

    if(vj_event_never_forward_vims_id(vims_id))
        return 0;

    if( vims_cache_slot_valid(vims_id) && never_forward_vims_cache_[vims_id] )
        return 0;

    if(!vims_mirror) {
        if(vims_cache_slot_valid(vims_id) && maybe_forward_vims_cache_[vims_id] )
            return 0;
    }
    
    return 1;
}

static const char vj_event_digits2[] =
    "00010203040506070809"
    "10111213141516171819"
    "20212223242526272829"
    "30313233343536373839"
    "40414243444546474849"
    "50515253545556575859"
    "60616263646566676869"
    "70717273747576777879"
    "80818283848586878889"
    "90919293949596979899";

static inline void vj_event_write_2digits(char *dst, unsigned v)
{
    const char *p = vj_event_digits2 + (v << 1);
    dst[0] = p[0];
    dst[1] = p[1];
}

static inline unsigned vj_event_take_digit(unsigned *x, unsigned unit)
{
    unsigned v = *x;
    unsigned d = 0;

    if(v >= unit * 5u) { v -= unit * 5u; d += 5u; }
    if(v >= unit * 3u) { v -= unit * 3u; d += 3u; }
    if(v >= unit * 2u) { v -= unit * 2u; d += 2u; }
    if(v >= unit)      { v -= unit;      d += 1u; }

    *x = v;
    return d;
}

static inline void vj_event_write_u03(char *dst, size_t v)
{
    unsigned x = v > 999 ? 999u : (unsigned)v;
    dst[0] = (char)('0' + vj_event_take_digit(&x, 100u));
    vj_event_write_2digits(dst + 1, x);
}

static inline void vj_event_write_u05(char *dst, size_t v)
{
    unsigned x = v > 99999 ? 99999u : (unsigned)v;

    dst[0] = (char)('0' + vj_event_take_digit(&x, 10000u));
    dst[1] = (char)('0' + vj_event_take_digit(&x, 1000u));
    vj_event_write_u03(dst + 2, x);
    dst[5] = '\0';
}

static inline void vj_event_write_u06(char *dst, size_t v)
{
    unsigned x = v > 999999 ? 999999u : (unsigned)v;

    dst[0] = (char)('0' + vj_event_take_digit(&x, 100000u));
    vj_event_write_u05(dst + 1, x);
}

static inline char *format_msg(char *dst, const char *str)
{
    size_t len = strlen(str);
    if(len > 999) len = 999;

    vj_event_write_u03(dst, len);

    memcpy(dst + 3, str, len);
    dst[ 3 + len ] = '\0';
    return dst + 3 + len;
}

static inline char *format_msg_safe(char *dst, size_t dst_max, const char *str)
{
    if(!dst || dst_max == 0)
        return dst;

    if(!str)
        str = "";

    size_t len = strlen(str);
    if(len > 999)
        len = 999;

    if(dst_max <= 4) {
        dst[0] = '\0';
        return dst;
    }

    const size_t max_payload = dst_max - 4;
    if(len > max_payload)
        len = max_payload;

    vj_event_write_u03(dst, len);

    size_t copied = 0;
    while(copied < len && str[copied] != '\0') {
        dst[3 + copied] = str[copied];
        copied++;
    }
    dst[3 + copied] = '\0';

    return dst + 3 + copied;
}

static inline char *append_msg(char *dst, const char *str)
{
    size_t len = strlen(str);
    memcpy(dst, str, len);
    dst[len] = '\0';
    return dst + len;
}

/* Growable reply buffer for list replies whose size depends on how many
   samples or streams exist. Appends a 3-digit length prefixed message. */
typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    size_t max; /* largest payload the reply header can describe */
} vj_reply_buf_t;

static int vj_reply_buf_init(vj_reply_buf_t *r, size_t max)
{
    r->cap = SEND_BUF;
    r->len = 0;
    r->max = max;
    r->buf = (char*) vj_calloc(r->cap);
    return r->buf != NULL;
}

/* returns 0 when the message does not fit within r->max or memory runs out */
static int vj_reply_buf_add_msg(vj_reply_buf_t *r, const char *str)
{
    size_t len = strlen(str);
    if(len > 999) len = 999;
    const size_t need = r->len + 3 + len + 1;
    if(need - 1 > r->max)
        return 0;
    if(need > r->cap) {
        size_t cap = r->cap;
        while(cap < need)
            cap *= 2;
        char *nb = (char*) realloc(r->buf, cap);
        if(!nb)
            return 0;
        r->buf = nb;
        r->cap = cap;
    }
    format_msg(r->buf + r->len, str);
    r->len += 3 + len;
    return 1;
}

/* header of 'digits' zero padded decimal length, then the payload */
static char *vj_reply_buf_finish(vj_reply_buf_t *r, int digits)
{
    char *out = (char*) vj_calloc((size_t)digits + r->len + 1);
    if(out) {
        snprintf(out, (size_t)digits + 1, "%0*zu", digits, r->len);
        if(r->len)
            memcpy(out + digits, r->buf, r->len);
        out[digits + r->len] = '\0';
    }
    free(r->buf);
    r->buf = NULL;
    return out;
}

static void vj_event_free_string_list(char **list)
{
    if(!list)
        return;

    for(int i = 0; list[i] != NULL; i++)
        free(list[i]);

    free(list);
}


#define FORMAT_MSG(dst,str) format_msg(dst,str)
#define APPEND_MSG(dst,str) append_msg(dst,str)

#define SEND_MSG_DEBUG(v,str) \
{\
char *__buf = str;\
int  __len = strlen(str);\
int  __done = 0;\
veejay_msg(VEEJAY_MSG_INFO, "--------------------------------------------------------");\
for(__done = 0; __len > (__done + 80); __done += 80)\
{\
    char *__tmp = vj_strndup( str+__done, 80 );\
veejay_msg(VEEJAY_MSG_INFO, "[%zu][%s]",strlen(str),__tmp);\
    if(__tmp) free(__tmp);\
}\
veejay_msg(VEEJAY_MSG_INFO, "[%s]", str + __done );\
vj_server_send(v->vjs[0], v->uc->current_link, __buf, strlen(__buf));\
veejay_msg(VEEJAY_MSG_INFO, "--------------------------------------------------------");\
}

#define SEND_DATA(v,buf,buflen)\
{\
  int res_ = vj_server_send(v->vjs[VEEJAY_PORT_CMD], v->uc->current_link, (uint8_t*) buf, buflen);\
  if(res_ <= 0) { \
    _vj_server_del_client( v->vjs[VEEJAY_PORT_CMD], v->uc->current_link); \
    _vj_server_del_client( v->vjs[VEEJAY_PORT_STA], v->uc->current_link); \
    _vj_server_del_client( v->vjs[VEEJAY_PORT_DAT], v->uc->current_link); \
    return;\
    }\
}

static inline int vj_utf8_seq_len(unsigned char c)
{
    if (c < 0x80) return 1;
    if (c >= 0xc2 && c <= 0xdf) return 2;
    if (c >= 0xe0 && c <= 0xef) return 3;
    if (c >= 0xf0 && c <= 0xf4) return 4;
    return 0;
}

static inline int vj_utf8_valid_at(const unsigned char *s, size_t len, size_t i, int *seq_len)
{
    unsigned char c = s[i];
    int n = vj_utf8_seq_len(c);

    if (seq_len) *seq_len = n;
    if (n == 0) return 0;
    if (n == 1) return 1;
    if (i + (size_t)n > len) return 0;

    for (int k = 1; k < n; k++)
        if ((s[i + k] & 0xc0) != 0x80)
            return 0;

    if (n == 3) {
        unsigned char b1 = s[i + 1];
        if ((c == 0xe0 && b1 < 0xa0) || (c == 0xed && b1 >= 0xa0))
            return 0;
    }

    if (n == 4) {
        unsigned char b1 = s[i + 1];
        if ((c == 0xf0 && b1 < 0x90) || (c == 0xf4 && b1 > 0x8f))
            return 0;
    }

    return 1;
}

static inline void validate_send_buffer(const char *buf, const char *label, const char *caller, const int line)
{
    if (!buf) return;

    const unsigned char *s = (const unsigned char *) buf;
    size_t len = strlen(buf);

    for (size_t i = 0; i < len; ) {
        unsigned char c = s[i];

        if (c == '\n' || c == '\r' || c == '\t' || (c >= 32 && c <= 126)) {
            i++;
            continue;
        }

        int n = 0;
        if (vj_utf8_valid_at(s, len, i, &n)) {
            i += (size_t)n;
            continue;
        }

        veejay_msg(0, "%s:%d %s invalid UTF-8/control byte at offset %zu: 0x%02x\n", caller, line, label, i, c);

        i++;
    }
}

#ifdef VALIDATE_VIMS
#define SEND_MSG(v,str)\
{\
    validate_send_buffer(str,#str,__FUNCTION__, __LINE__); \
    int bf_len = strlen(str);\
    if(bf_len && vj_server_send(v->vjs[VEEJAY_PORT_CMD], v->uc->current_link, (uint8_t*) str, bf_len) < 0) { \
    _vj_server_del_client( v->vjs[VEEJAY_PORT_CMD], v->uc->current_link); \
    _vj_server_del_client( v->vjs[VEEJAY_PORT_STA], v->uc->current_link); \
    _vj_server_del_client( v->vjs[VEEJAY_PORT_DAT], v->uc->current_link);} \
}
#else
#define SEND_MSG(v,str)\
{\
    int bf_len = strlen(str);\
    if(bf_len && vj_server_send(v->vjs[VEEJAY_PORT_CMD], v->uc->current_link, (uint8_t*) str, bf_len) < 0) { \
    _vj_server_del_client( v->vjs[VEEJAY_PORT_CMD], v->uc->current_link); \
    _vj_server_del_client( v->vjs[VEEJAY_PORT_STA], v->uc->current_link); \
    _vj_server_del_client( v->vjs[VEEJAY_PORT_DAT], v->uc->current_link);} \
}
#endif

static inline int vj_event_current_link_valid(veejay_t *v)
{
    if(!v || !v->uc)
        return 0;

    return v->uc->current_link >= 0 && v->uc->current_link < VJ_MAX_CONNECTIONS;
}

static inline int vj_get_playback_mode(veejay_t *v)
{
    if(!v || !v->uc)
        return VJ_PLAYBACK_MODE_PLAIN;

    int link = v->uc->current_link;

    if(vj_event_current_link_valid(v) && v->rmodes && v->rmodes[link] != -1)
        return v->rmodes[link];

    return v->uc->playback_mode;
}

static inline int SAMPLE_PLAYING(veejay_t *v)
{
    return vj_get_playback_mode(v) == VJ_PLAYBACK_MODE_SAMPLE;
}

static inline int STREAM_PLAYING(veejay_t *v)
{
    return vj_get_playback_mode(v) == VJ_PLAYBACK_MODE_TAG;
}

static inline int PLAIN_PLAYING(veejay_t *v)
{
    return vj_get_playback_mode(v) == VJ_PLAYBACK_MODE_PLAIN;
}

#define p_no_sample(a) {  veejay_msg(VEEJAY_MSG_ERROR, "Sample %d does not exist",a); }
#define p_no_tag(a)    {  veejay_msg(VEEJAY_MSG_ERROR, "Stream %d does not exist",a); }
#define p_invalid_mode() {  veejay_msg(VEEJAY_MSG_DEBUG, "Invalid playback mode for this action"); }
#define v_chi(v) ( (v < 0  || v >= SAMPLE_MAX_EFFECTS ) ) 


static inline int STREAM_BUFFER_PLAYING(veejay_t *v)
{
    return v && v->uc && STREAM_PLAYING(v) && vj_tag_buffer_active(v->uc->sample_id);
}

static void vj_event_stream_buffer_update_range(veejay_t *v)
{
    if(!v || !v->settings || !v->uc || !STREAM_PLAYING(v))
        return;

    if(!vj_tag_buffer_active(v->uc->sample_id))
        return;

    int duration = vj_tag_get_buffer_duration(v->uc->sample_id);
    if(duration < 1)
        duration = 1;

    atomic_store_long_long(&v->settings->min_frame_num, 0);
    atomic_store_long_long(&v->settings->max_frame_num, (long long)(duration - 1));

    long long cur = atomic_load_long_long(&v->settings->current_frame_num);
    if(cur < 0)
        cur = 0;
    if(cur > (long long)(duration - 1))
        cur = (long long)(duration - 1);
    atomic_store_long_long(&v->settings->current_frame_num, cur);
}

static int vj_event_stream_buffer_require(veejay_t *v)
{
    if(!v || !v->uc || !STREAM_PLAYING(v))
        return 0;
    if(vj_tag_buffer_active(v->uc->sample_id))
        return 1;
    veejay_msg(VEEJAY_MSG_ERROR, "Stream %d has no trickplay buffer; set a buffer length first", v->uc->sample_id);
    return 0;
}

static int vj_event_resolve_stream_id(veejay_t *v, int id)
{
    if(id == -1)
        return vj_tag_get_last_tag();
    if(id == 0) {
        if(v && v->uc && STREAM_PLAYING(v))
            return v->uc->sample_id;
        return vj_tag_get_last_tag();
    }
    return id;
}

static void vj_event_stream_buffer_sync_current(veejay_t *v, int stream_id)
{
    if(!v || !v->uc || !v->settings || !STREAM_PLAYING(v) || v->uc->sample_id != stream_id)
        return;

    vj_event_stream_buffer_update_range(v);
    veejay_set_frame(v, vj_tag_get_buffer_position(stream_id));
}

#define SAMPLE_DEFAULTS(args) do {\
 if(args == -1) args = sample_highest_valid_id();\
 if(args == 0) args = (v->remote_id > 0 ? v->remote_id : v->uc->sample_id);\
} while(0)

#define STREAM_DEFAULTS(args) do {\
 if(args == -1) args = vj_tag_highest_valid_id();\
 if(args == 0) args = (v->remote_id > 0 ? v->remote_id : v->uc->sample_id);\
} while(0)


static inline void P_A(int *args, size_t argsize, char *str, size_t strsize, const char *format, va_list ap)
{
    unsigned int index;
    int num_args = (argsize > 0 ? argsize / sizeof(int) : 0);

#ifdef STRICT_CHECKING
    if( args == NULL ) {
        assert( argsize == 0 );
    }
    if( str == NULL ) {
        assert( strsize == 0 );
    }
    if( argsize > 0 ) {
        assert(args != NULL);
    }
    if( strsize > 0 ) {
        assert(str != NULL);
    }
#endif

    for( index = 0; index < (unsigned int)num_args ; index ++ )
        args[index] = 0;

    index = 0;

    while(format && *format) {
        switch(*format++) {
            case 's':
            {
                char *tmp = (char*)va_arg(ap, char*);

                if(str == NULL || strsize == 0)
                    break;

                veejay_memset(str, 0, strsize);

                if(tmp != NULL) {
                    size_t tmplen = strlen(tmp);
                    if(tmplen >= strsize) {
                        veejay_msg(VEEJAY_MSG_WARNING,
                                   "Truncated user input (%zu bytes needed, have room for %zu bytes)",
                                   tmplen, strsize - 1);
                        tmplen = strsize - 1;
                    }
                    if(tmplen > 0)
                        memcpy(str, tmp, tmplen);
                    str[tmplen] = '\0';
                }
                break;
            }
            case 'd':
            {
                int *val = va_arg(ap, int*);
                if(args != NULL && index < (unsigned int)num_args && val != NULL)
                    args[index] = *val;
                index++;
                break;
            }
        }
    }
}

#define CLAMPVAL(a) { if(a<0)a=0; else if(a >255) a =255; }

static hash_val_t int_bundle_hash(const void *key)
{
    return (hash_val_t) key;
}

static int int_bundle_compare(const void *key1, const void *key2)
{
    uintptr_t k1 = (uintptr_t)key1;
    uintptr_t k2 = (uintptr_t)key2;

    if (k1 < k2)
        return -1;
    else if (k1 > k2)
        return 1;
    else
        return 0;
}

typedef struct {
    int event_id;
    int accelerator;
    int modifier;
    char *bundle;
} vj_msg_bundle;


/* forward declarations (former console sample/tag print info) */
#ifdef HAVE_SDL
vj_keyboard_event *new_keyboard_event( int symbol, int modifier, const char *value, int event_id );
vj_keyboard_event *get_keyboard_event( int id );
int keyboard_event_exists(int id);
int del_keyboard_event(int id );
char *find_keyboard_default(int id);
#endif
void vj_event_print_plain_info(void *ptr, int x);
void vj_event_print_sample_info(veejay_t *v, int id); 
void vj_event_print_tag_info(veejay_t *v, int id); 
int vj_event_bundle_update( vj_msg_bundle *bundle, int bundle_id );
vj_msg_bundle *vj_event_bundle_get(int event_id);
int vj_event_bundle_exists(int event_id);
int vj_event_suggest_bundle_id(void);
int vj_event_load_bundles(char *bundle_file);
int vj_event_bundle_store( vj_msg_bundle *m );
int vj_event_bundle_del( int event_id );
vj_msg_bundle *vj_event_bundle_new(char *bundle_msg, int event_id);
void vj_event_trigger_function(void *ptr, vj_event f, int max_args, const char format[], ...); 
void  vj_event_parse_bundle(veejay_t *v, char *msg );
int vj_has_video(veejay_t *v, editlist *el);
void vj_event_fire_net_event(veejay_t *v, int net_id, char *str_arg, int *args, int arglen, int type);
void    vj_event_commit_bundle( veejay_t *v, int key_num, int key_mod);
#ifdef HAVE_SDL
static vims_key_list * vj_event_get_keys( int event_id );
int vj_event_single_fire(void *ptr , SDL_Event event, int pressed);
int vj_event_register_keyb_event(int event_id, int key_id, int key_mod, const char *args);
void vj_event_unregister_keyb_event(int key_id, int key_mod);
#endif

#ifdef HAVE_XML2
void    vj_event_format_xml_event( xmlNodePtr node, int event_id );
//void  vj_event_format_xml_stream( xmlNodePtr node, int stream_id );
#endif

int vj_has_video(veejay_t *v,editlist *el)
{
    if( el->is_empty )
        return 0;
    if( !el->has_video)
        return 0;
    if( el->video_frames > 0 )
        return 1;
    return 0;
}

int vj_event_bundle_update( vj_msg_bundle *bundle, int bundle_id )
{
    if(bundle) {
        hnode_t *n = hnode_create(bundle);
        if(!n) return 0;
	    uintptr_t tid = (uintptr_t) bundle_id;

        hnode_put( n, (void*) tid);
        hnode_destroy(n);
        return 1;
    }
    return 0;
}

static  void    constrain_sample( veejay_t *v,int n )
{
    vj_font_set_dict(v->font, sample_get_dict(n) );
    //  v->current_edit_list->video_fps,
    vj_font_prepare( v->font, sample_get_startFrame(n),
            sample_get_endFrame(n) );

}

static int vj_event_sample_get_real_range(int sample_id, int *start, int *end)
{
    if (!start || !end)
        return 0;

    if (sample_get_el_position(sample_id, start, end) != 1)
        return 0;

    return (*end > *start) ? 1 : 0;
}

static void vj_event_mark_sample_audio_jump(veejay_t *v, int sample_id)
{
    if(!v || !v->uc || v->uc->playback_mode != VJ_PLAYBACK_MODE_SAMPLE)
        return;

    if(v->uc->sample_id != sample_id)
        return;

    int speed = 0;
    if(v->settings)
        speed = atomic_load_int(&v->settings->current_playback_speed);

    if(speed == 0)
        speed = sample_get_speed(sample_id);

    const int dir = (speed < 0) ? -1 : ((speed > 0) ? 1 : 0);
    vj_perform_initiate_edge_change(v, AUDIO_EDGE_JUMP, dir, dir);
}

static void vj_event_reanchor_live_sequence_marker(veejay_t *v, int sample_id)
{
    if(!v || !v->seq || !v->settings)
        return;

    if(!v->seq->active)
        return;

    if(v->uc->playback_mode != VJ_PLAYBACK_MODE_SAMPLE)
        return;

    if(sample_id != v->uc->sample_id)
        return;

    int start = sample_get_startFrame(sample_id);
    int end = sample_get_endFrame(sample_id);

    if(start < 0 || end < start)
        return;

    long long cur = atomic_load_long_long(&v->settings->current_frame_num);
    long target = (long)cur;

    if(target < start)
        target = start;
    else if(target > end)
        target = end;

    sample_set_resume_override(sample_id, target);

    vj_perform_reset_transition(v);

    if((long long)target != cur)
        veejay_set_frame(v, target);
}

static  void    constrain_stream( veejay_t *v, int n, long hi )
{
    vj_font_set_dict(v->font, vj_tag_get_dict(n) );
    //  v->current_edit_list->video_fps,
    vj_font_prepare( v->font, 0, vj_tag_get_n_frames(n) );
}

vj_msg_bundle *vj_event_bundle_get(int event_id)
{
    vj_msg_bundle *m;
    uintptr_t tid = (uintptr_t) event_id;

    hnode_t *n = hash_lookup(BundleHash, (void*) tid);
    if(n) 
    {
        m = (vj_msg_bundle*) hnode_get(n);
        if(m)
        {
            return m;
        }
    }
    return NULL;
}
#ifdef HAVE_SDL
void vj_format_keycombo(char *out, size_t out_size, int key, KEYMod mod, int is_physical)
{
    char *p = out;
    size_t remaining = out_size;

    if (remaining == 0)
        return;

    *p = '\0';

#define APPEND_KEYNAME(txt) do { \
        int n = snprintf(p, remaining, "%s", txt); \
        if (n < 0 || (size_t)n >= remaining) return; \
        p += n; \
        remaining -= n; \
    } while(0)

    if (mod & VIMS_MOD_CTRL)     APPEND_KEYNAME("Ctrl+");
    if (mod & VIMS_MOD_ALT)      APPEND_KEYNAME("Alt+");
    if (mod & VIMS_MOD_SHIFT)    APPEND_KEYNAME("Shift+");
    if (mod & VIMS_MOD_CAPSLOCK) APPEND_KEYNAME("CapsLock+");

    if (key != 0)
    {
        const char *keyname = NULL;
        if (is_physical) {
            keyname = SDL_GetScancodeName((SDL_Scancode)key);
        } else {
            keyname = SDL_GetKeyName((SDL_Keycode)key);
        }

        APPEND_KEYNAME((keyname && *keyname) ? keyname : "Unknown");
    }
    else
    {
        if (p != out && p[-1] == '+')
        {
            p[-1] = '\0';
        }
    }

#undef APPEND_KEYNAME
}

int         del_keyboard_event(int id )
{
    hnode_t *node;
    vj_keyboard_event *ev = get_keyboard_event( id );

    if(ev == NULL)
        return 0;

    keyboard_event_map_[ id ] = NULL;
    uintptr_t tid = (uintptr_t) id;
    uintptr_t eid = (uintptr_t) ev->event_id;

    node = hash_lookup( keyboard_events, (void*) tid );
    if(!node)
        return 0;

    hnode_t *event_node = hash_lookup(keyboard_eventid_map, (void*) eid);
    if(event_node && hnode_get(event_node) == ev) {
        hash_delete(keyboard_eventid_map, event_node);
        hnode_destroy(event_node);
    }

    hash_delete( keyboard_events, node );
    hnode_destroy(node);

    if(ev->arguments)
        free(ev->arguments);
    if(ev->vims )
        free(ev->vims );
    free(ev);

    return 1;  
}

vj_keyboard_event   *get_keyboard_event(int id)
{
    if( id < 0 || id > MAX_KEY_MNE ) {
        veejay_msg(VEEJAY_MSG_DEBUG, "Keybinding %d does not fit in keyboard map", id );
        return NULL;
    }   

    return keyboard_event_map_[id];
}

int     keyboard_event_exists(int id)
{
    uintptr_t tid = (uintptr_t) id;

    hnode_t *node = hash_lookup( keyboard_events, (void*) tid );
    if(node)
        if( hnode_get(node) != NULL )
            return 1;
    return 0;
}

static void configure_vims_key_event(vj_keyboard_event *ev, int symbol, int modifier, int event_id, const char *value)
{
    ev->arg_len = 0;
    ev->arguments = NULL;

    if(value)
    {
        ev->arg_len = strlen(value);
        ev->arguments = vj_strndup( value, ev->arg_len );
    }
    else
    {
        if(event_id < VIMS_BUNDLE_START || event_id > VIMS_BUNDLE_END)
        {
            ev->arguments = find_keyboard_default( event_id );
            if(ev->arguments)
                ev->arg_len = strlen(ev->arguments);
        }   
    }

    if( vj_event_exists( event_id ) )
    {
        ev->vims->act = (vj_event) vj_event_vevo_get_event_function( event_id );
        ev->vims->list_id  = event_id;
    }
    else if ( vj_event_bundle_exists( event_id ) )
    {
        ev->vims->act = vj_event_do_bundled_msg;
        ev->vims->list_id = event_id;
    }
    else
    {
        ev->vims->act = vj_event_none;
        ev->vims->list_id = event_id;
    }

    ev->key_symbol = symbol;
    ev->key_mod = modifier;
    ev->event_id = event_id;
}

vj_keyboard_event *new_keyboard_event(
        int symbol, int modifier, const char *value, int event_id )
{
    if( event_id <= 0 )
    {
        veejay_msg(VEEJAY_MSG_ERROR, "VIMS event %d does not exist", event_id );
        return NULL;
    }

    vj_keyboard_event *ev = (vj_keyboard_event*)vj_calloc(sizeof(vj_keyboard_event));
    if(!ev)
        return NULL;
    ev->vims = (vj_events*) vj_calloc(sizeof(vj_events));
    if(!ev->vims)
        return NULL;

    keyboard_event_map_ [ (modifier * SDL_NUM_SCANCODES) + symbol ] = ev;

    configure_vims_key_event( ev,symbol,modifier, event_id, value );

    return ev;
}
#endif

int vj_event_bundle_exists(int event_id)
{
    uintptr_t tid = (uintptr_t) event_id;

    hnode_t *n = hash_lookup( BundleHash,(void*) tid );
    if(!n)
        return 0;
    return ( vj_event_bundle_get(event_id) == NULL ? 0 : 1);
}

int vj_event_suggest_bundle_id(void)
{
    int i;
    for(i=VIMS_BUNDLE_START ; i < VIMS_BUNDLE_END; i++)
    {
        if ( vj_event_bundle_exists(i ) == 0 ) return i;
    }

    return -1;
}

int vj_event_bundle_store( vj_msg_bundle *m )
{
    hnode_t *n;
    if(!m) return 0;
    n = hnode_create(m);
    if(!n) return 0;
    uintptr_t tid = (uintptr_t) m->event_id;
    if(!vj_event_bundle_exists(m->event_id))
    {
        hash_insert( BundleHash, n, (void*) tid);
    }
    else
    {
        hnode_put( n, (void*) tid);
        hnode_destroy( n );
    }

    // add bundle to VIMS list
    veejay_msg(VEEJAY_MSG_DEBUG, "Added VIMS Bundle %d", m->event_id );
 
    net_list[ m->event_id ].list_id = m->event_id;
    net_list[ m->event_id ].act = vj_event_none;
    return 1;
}

int vj_event_bundle_del( int event_id )
{
    hnode_t *n;
    vj_msg_bundle *m = vj_event_bundle_get( event_id );
    if(!m) return -1;
    uintptr_t tid = (uintptr_t) event_id;
    n = hash_lookup( BundleHash, (void*) tid );
    if(!n)
        return -1;

    net_list[ m->event_id ].list_id = 0;
    net_list[ m->event_id ].act = vj_event_none;

#ifdef HAVE_SDL
    vj_event_unregister_keyb_event( m->accelerator, m->modifier );
#endif  
    if( m->bundle )
        free(m->bundle);
    if(m)
        free(m);
    m = NULL;

    hash_delete( BundleHash, n );
    return 0;
}

vj_msg_bundle *vj_event_bundle_new(char *bundle_msg, int event_id)
{
    vj_msg_bundle *m;
    int len = 0;
    if(!bundle_msg || strlen(bundle_msg) < 1)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "A VIMS Bundle must have some contents");
        return NULL;
    }   
    len = strlen(bundle_msg);
    m = (vj_msg_bundle*) vj_calloc(sizeof(vj_msg_bundle));
    if(!m) 
    {
        veejay_msg(VEEJAY_MSG_DEBUG, "Error allocating memory for bundled message");
        return NULL;
    }
    m->bundle = (char*) vj_calloc(sizeof(char) * len+1);
    m->accelerator = 0;
    m->modifier = 0;
    if(!m->bundle)
    {
        veejay_msg(VEEJAY_MSG_DEBUG, "Error allocating memory for bundled message context");
        return NULL;
    }
    veejay_strncpy(m->bundle, bundle_msg, len);
    
    m->event_id = event_id;

    veejay_msg(VEEJAY_MSG_DEBUG, 
        "(VIMS) New VIMS Bundle %d [%s] created",
            event_id, m->bundle );

    return m;
}


void vj_event_trigger_function(void *ptr, vj_event f, int max_args, const char *format, ...) 
{
    va_list ap;
    va_start(ap,format);
    f(ptr, format, ap); 
    va_end(ap);
}

/* parse a keyframe packet */
static void vj_event_parse_kf( veejay_t *v, char *msg, int len )
{
    int res = (SAMPLE_PLAYING(v)? sample_chain_set_kfs( v->uc->sample_id, len, msg ) :
                (STREAM_PLAYING(v)? vj_tag_chain_set_kfs(v->uc->sample_id,len,(unsigned char*)msg ) : 1));
    if(res == -1) {
        veejay_msg(VEEJAY_MSG_ERROR,"[FX Anim] Invalid blob [%s]",msg);
    } else if(res == 0) {
        veejay_msg(VEEJAY_MSG_WARNING, "[FX Anim] No values in blob [%s]",msg);
    }
}

/* bundles may fire bundles; this bounds the nesting so a bundle cannot recurse forever */
#define VIMS_BUNDLE_MAX_DEPTH 8

static void vj_event_parse_bundle_text(veejay_t *v, char *msg);

void vj_event_parse_bundle(veejay_t *v, char *msg)
{
    static int depth = 0;

    if (!msg) return;

    if (depth >= VIMS_BUNDLE_MAX_DEPTH) {
        veejay_msg(VEEJAY_MSG_ERROR, "(VIMS) Bundles nested deeper than %d levels, not running %.8s",
                   VIMS_BUNDLE_MAX_DEPTH, msg);
        return;
    }

    /* a bundle may delete or replace itself while it runs: work on a copy */
    char *copy = vj_strdup(msg);
    if (!copy) return;

    depth++;
    vj_event_parse_bundle_text(v, copy);
    depth--;

    free(copy);
}

static void vj_event_parse_bundle_text(veejay_t *v, char *msg)
{
    int num_msg = 0;
    int offset = 3;
    char atomic_msg[256];

    /* "NNN:CCC{...}": a 3 digit selector, ':' and exactly 3 digits for the count */
    if (strlen(msg) < 8 || msg[offset] != ':') return;

    offset++;
    if (!isdigit((unsigned char) msg[offset]) ||
        !isdigit((unsigned char) msg[offset + 1]) ||
        !isdigit((unsigned char) msg[offset + 2])) {
        veejay_msg(VEEJAY_MSG_ERROR, "(VIMS) Invalid number of messages in bundle: %s", msg);
        return;
    }
    num_msg = (msg[offset] - '0') * 100 + (msg[offset + 1] - '0') * 10 + (msg[offset + 2] - '0');
    if (num_msg <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "(VIMS) Invalid number of messages in bundle: %s", msg);
        return;
    }

    offset += 3;
    if (msg[offset] != '{') {
        veejay_msg(VEEJAY_MSG_ERROR, "(VIMS) Expected '{' at %d in %s", offset, msg);
        return;
    }
    offset++;

    int msg_count = 0;

    char *current_pos = msg + offset;

    while (*current_pos != '\0' && *current_pos != '}' && msg_count < num_msg)
    {
        char *end_of_msg = strchr(current_pos, ';');
        if (end_of_msg == NULL) {
            veejay_msg(VEEJAY_MSG_ERROR, "(VIMS) Malformed bundle: missing ';' delimiter");
            break;
        }

        size_t msg_len = (end_of_msg - current_pos) + 1;

        if (msg_len >= sizeof(atomic_msg)) {
            veejay_msg(VEEJAY_MSG_ERROR, "(VIMS) Internal buffer overrun: message too long");
            current_pos = end_of_msg + 1;
            msg_count++;
            continue;
        }

        veejay_memset(atomic_msg, 0, sizeof(atomic_msg));
        veejay_strncpy(atomic_msg, current_pos, msg_len);
        atomic_msg[msg_len] = '\0';

        vj_event_parse_msg(v, atomic_msg, (int)msg_len);

        current_pos = end_of_msg + 1;
        msg_count++;
    }
}

void vj_event_dump()
{
    vj_event_vevo_dump();

}

typedef struct {
    void *value;
} vims_arg_t; 

static  void    dump_arguments_(int net_id,int arglen, int np, int prefixed, char *fmt)
{
    int i;
    char *name = vj_event_vevo_get_event_name( net_id );
    veejay_msg(VEEJAY_MSG_ERROR, "VIMS '%03d' : '%s'", net_id, name );
    veejay_msg(VEEJAY_MSG_ERROR, "\tWrong number of arguments, got %d, need %d",arglen,np);   
    veejay_msg(VEEJAY_MSG_ERROR, "\tFormat is '%s'", fmt );

    for( i = prefixed; i < np; i ++ )
    {
        char *help = vj_event_vevo_help_vims( net_id, i );
        veejay_msg(VEEJAY_MSG_ERROR,"\t\tArgument %d : %s",
            i,help );
        if(help) free(help);
    }

    free(name);
}

static  int vj_event_verify_args( int *fx, int net_id , int arglen, int np, int prefixed, char *fmt, int flags )
{
    if(net_id != VIMS_CHAIN_ENTRY_SET_PRESET )
    {   
        if( flags & VIMS_ALLOW_ANY )
        {
            if( arglen > np )
            {
                dump_arguments_(net_id,arglen, np, prefixed, fmt);
                return 0;
            }
        }
        else if( arglen != np )  
        {
            dump_arguments_(net_id,arglen, np, prefixed, fmt);
            return 0;
        }
    }   
    else
    {
        if( arglen < 3 )
        {
            dump_arguments_(net_id, arglen,np,prefixed, fmt );
            return 0;
        }
        int fx_id = fx[2];
        if( fx_id <= 0 )
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Invalid Effect ID" );
            return 0;
        }
    }
    return 1;
}

void    vj_event_fire_net_event(veejay_t *v, int net_id, char *str_arg, int *args, int arglen, int prefixed)
{
    int np = vj_event_vevo_get_num_args(net_id);
    char *fmt = vj_event_vevo_get_event_format( net_id );
    int flags = vj_event_vevo_get_flags( net_id );
    int fmt_offset = 1; 
    vims_arg_t  vims_arguments[MAX_VIMS_ARGUMENTS + 5];
    int default_arguments[MAX_VIMS_ARGUMENTS + 5];

    veejay_memset(vims_arguments, 0, sizeof(vims_arguments));
    veejay_memset(default_arguments, 0, sizeof(default_arguments));

    if(np > 20) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "VIMS '%03d' has too many inline arguments (%d, max 20)",
                   net_id,
                   np);
        if(fmt)
            free(fmt);
        return;
    }

    if(np > 0 && fmt == NULL) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "VIMS '%03d' has %d arguments but no format string",
                   net_id,
                   np);
        return;
    }

    if(!vj_event_verify_args(args , net_id, arglen, np, prefixed, fmt, flags ))
    {
        if(fmt) free(fmt);
        return;
    }

    if( np == 0 )
    {
        vj_event_vevo_inline_fire_default( (void*) v, net_id, fmt );
        if(fmt) free(fmt);
        return;
    }
    
    int i=0;
    while( i < arglen )
    {
        if( fmt[fmt_offset] == 'd' )
        {
            vims_arguments[i].value = (void*) &(args[i]);
        }
        else if( fmt[fmt_offset] == 's' )
        {
            if(str_arg == NULL )
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Argument %d must be a string! (VIMS %03d)", i,net_id );
                if(fmt) free(fmt);
                return;
            }
            vims_arguments[i].value = (void*) vj_strdup( str_arg );
            if(flags & VIMS_REQUIRE_ALL_PARAMS )
            {
                if( strlen((char*)vims_arguments[i].value) <= 0 )
                {
                    veejay_msg(VEEJAY_MSG_ERROR, "Argument %d is not a string",i );
                    free( vims_arguments[i].value );
                    if(fmt)free(fmt);
                    return;
                }
            }
        }
        fmt_offset += 3;
        i++;
    }
    _last_known_num_args = arglen;

    while( i < np )
    {
        default_arguments[i] = vj_event_vevo_get_default_value( net_id, i);
        if( fmt[fmt_offset] == 'd' )
        {
            vims_arguments[i].value = (void*) &(default_arguments[i]);
        }
        i++;
        fmt_offset += 3;
    }

    while( i < MAX_VIMS_ARGUMENTS ) {
        vims_arguments[i].value = 0;
        i++;
    }

    vj_event_vevo_inline_fire( (void*) v, net_id,   
                fmt,
                vims_arguments[0].value,
                vims_arguments[1].value,
                vims_arguments[2].value,
                vims_arguments[3].value,
                vims_arguments[4].value,
                vims_arguments[5].value,
                vims_arguments[6].value,        
                vims_arguments[7].value,
                vims_arguments[8].value,
                vims_arguments[9].value,
                vims_arguments[10].value,
                vims_arguments[11].value,
                vims_arguments[12].value,
                vims_arguments[13].value,
                vims_arguments[14].value,
                vims_arguments[15].value,
                vims_arguments[16].value,
                vims_arguments[17].value,
                vims_arguments[18].value,
                vims_arguments[19].value
            );
    fmt_offset = 1;
    for ( i = 0; i < np ; i ++ )
    {
        if( vims_arguments[i].value && fmt[fmt_offset] == 's' )
            free( vims_arguments[i].value );
        fmt_offset += 3;
    }
    if(fmt)
        free(fmt);

}

static      int inline_str_to_int(const char *msg, int *val)
{
    int str_len = 0;
    if( sscanf( msg , "%d%n", val,&str_len ) <= 0 )
        return 0;
    return str_len;
}

static      char    *inline_str_to_str(int flags, char *msg)
{
    char *res = NULL;   
    int len = strlen(msg);
    if( len <= 0 )
        return NULL;

    if( (flags & VIMS_LONG_PARAMS) ) /* copy rest of message */
    {
        res = (char*) vj_calloc(sizeof(char) * (len+1) );
        veejay_strncpy( res, msg, len );
    }
    else            
    {
        char str[256];
        if(sscanf( msg, "%255s", str ) <= 0 )
            return NULL;
        res = vj_strndup( str, 255 );
    }   
    return res;
}

int vj_event_parse_msg( void *ptr, char *msg, int msg_len )
{
    veejay_t *v = (veejay_t*)ptr;
    int net_id = 0;
    int np = 0;
    int v1_offset = 4;

    if(vims_logging) {
        veejay_msg(VEEJAY_MSG_DEBUG, "VIMS incoming [%d][%s]", msg_len, msg );
    }

    if(!msg) {
        veejay_msg(VEEJAY_MSG_ERROR, "Dropped empty VIMS message");
        return 0;
    }

    if(msg_len < MSG_MIN_LEN) {
        veejay_msg(VEEJAY_MSG_ERROR, "Dropped VIMS message that was too small");
        return 0;
    }

    int effective_len = msg_len;
    while(effective_len > 0 &&
         (msg[effective_len-1] == '\n' ||
          msg[effective_len-1] == '\r' ||
          msg[effective_len-1] == ';'  ||
          msg[effective_len-1] == ' '))
    {
        effective_len--;
    }

    if(effective_len >= 3 && strncasecmp(msg, "BUN", 3) == 0) {
        char *tmp = vj_strndup(msg, effective_len);
        vj_event_parse_bundle(v, tmp);
        free(tmp);
        return 1;
    }

    if(effective_len >= 3 && strncasecmp(msg, "KEY", 3) == 0) {
        vj_event_parse_kf(v, (char*)msg, effective_len);
        return 1;
    }

    char id_buf[4] = {0};
    memcpy(id_buf, msg, 3);
    net_id = atoi(id_buf);

    /* the selector is three digits ("019:30;"); a shorter one ("19:30;")
       ends at its ':' and the arguments start after it */
    int id_len = 0;
    while(id_len < 3 && id_len < effective_len && isdigit((unsigned char)msg[id_len]))
        id_len++;
    if(id_len < 3 && id_len > 0 && id_len < effective_len && msg[id_len] == ':')
        v1_offset = id_len + 1;
    else
        id_len = 3;

    const char *current_msg = msg;
    int current_len = effective_len;

    int remote_id, remote_fx_list_entry;

    /* optional rmodes parsing: support "%03d:%d %d %d:" */
    if (current_len > id_len + 2 && current_msg[id_len] == ':')
    {
        int rmode = -1;
        int parsed_offset = 0;
        int parsed_remote_id = 0;

        if (sscanf(current_msg + v1_offset,
           "%d %d %d:%n",
           &rmode,
           &remote_id,
           &remote_fx_list_entry,
           &parsed_offset) == 3 && parsed_offset > 0)
        {
            sscanf((current_msg + v1_offset) + parsed_offset, "%d", &parsed_remote_id);
        }

        if (parsed_offset > 0)
        {
            if(consume_vims_sample_id(net_id)) {
                v->remote_id = parsed_remote_id;
            } 
            else if( is_forwarding_allowed( net_id, v->uc->vims_mirror ) ) {
                v->remote_id = remote_id;
            }
            else {
                v->remote_id = v->uc->sample_id; // fallback
            }

            if(vj_event_current_link_valid(v) && v->rmodes)
                v->rmodes[v->uc->current_link] = rmode;
            
            v->uc->key_effect = remote_fx_list_entry;

            current_msg += (v1_offset + parsed_offset);
            current_len -= (v1_offset + parsed_offset);

            v1_offset = 0;
        }

    }
    
    if(net_id <= 0 || net_id >= VIMS_MAX) {
        veejay_msg(VEEJAY_MSG_ERROR, "VIMS Selector %d invalid in message '%s'", net_id,current_msg);
        return 0;
    }

    if (net_id >= VIMS_BUNDLE_START && net_id < VIMS_BUNDLE_END) {
        vj_msg_bundle *bun = vj_event_bundle_get(net_id);
        if(bun) vj_event_parse_bundle(v, bun->bundle);
        return 1;
    }
    
    int i_args[MAX_VIMS_ARGUMENTS];
    memset(i_args, 0, sizeof(i_args));
    np = vj_event_vevo_get_num_args(net_id);


    char *fmt = vj_event_vevo_get_event_format(net_id);
    int flags = vj_event_vevo_get_flags(net_id);
    char *str = NULL;
    int parsed_args = 0;
    char *arg_str = strndup(current_msg + v1_offset, current_len - v1_offset);
    char *arguments = arg_str;

    if(!arg_str) {
        if(fmt) free(fmt);
        return 0;
    }

    for(int i = 0; i < np; i++) {
        i_args[i] = vj_event_vevo_get_default_value(net_id, i);
        
        if( fmt == NULL )
            continue;
        
        int fmt_offset = (i * 3) + 1;
        int failed_arg = 1;
        
        if(fmt[fmt_offset] == 'd') {
            int il = inline_str_to_int(arguments, &i_args[i]);
            if(il > 0) {
                failed_arg = 0;
                arguments += il;
            }
        } else if(fmt[fmt_offset] == 's' && str == NULL) {
            str = inline_str_to_str(flags, arguments);
            if(str) {
                failed_arg = 0;
                arguments += strlen(str);
            }
        }

        if(failed_arg)
            continue;

        parsed_args = i + 1;

        if(*arguments == ';' || *arguments == 0)
            break;
        if(*arguments == ' ') arguments++;
    }

    vj_event_fire_net_event(v,
                            net_id,
                            str,
                            i_args,
                            net_id == VIMS_CHAIN_ENTRY_SET_PRESET ?
                                parsed_args : np,
                            0);

    if(fmt) free(fmt);
    if(arg_str) free(arg_str);
    if(str) free(str);


    void *macro = NULL;
    if(SAMPLE_PLAYING(v)) macro = sample_get_macro(v->uc->sample_id);
    else if(STREAM_PLAYING(v)) macro = vj_tag_get_macro(v->uc->sample_id);

    
    v->remote_id = 0;

    return 1;
}

static int vj_parse_and_queue_to_master(
    veejay_t *v,
    const char *buf,
    int len,
    char **out_buf,
    int *out_size,
    int *out_capacity)
{
    if(!v || !buf || len <= 0)
        return 0;

    int effective_len = len;
    while(effective_len > 0 &&
         (buf[effective_len-1] == '\n' ||
          buf[effective_len-1] == '\r' ||
          buf[effective_len-1] == ';'  ||
          buf[effective_len-1] == ' '))
    {
        effective_len--;
    }

    const char *colon = memchr(buf, ':', effective_len);
    long vims_id = 0;
    int prefix_len = 0;
    int payload_len = 0;
    int should_forward = 0;

    int capture_playback_mode = 0;
    int capture_sample_id = 0;
    int capture_key_effect = 0;

    if(v->master_origin != NULL)
    {
        if(colon && colon != buf)
        {
            char *end = NULL;
            vims_id = strtol(buf, &end, 10);

            if(end == colon && ((vims_id > 0 && vims_id < VIMS_MAX ) && (vims_id < 400 || vims_id > 500)))
            {
                if(v->uc->vims_mirror && is_forwarding_allowed((int)vims_id, v->uc->vims_mirror))
                {
                    should_forward = 1;

                    prefix_len = (int)(colon - buf);
                    payload_len = effective_len - (prefix_len + 1);

                    if(payload_len < 0)
                        payload_len = 0;

                    capture_playback_mode = v->uc->playback_mode;
                    capture_sample_id     = v->uc->sample_id;
                    capture_key_effect    = v->uc->key_effect;
                }
            }
        }
    }

    /* buf may live in the link's receive pool, which an event (e.g. one that
       closes the link) can release: keep what is forwarded before parsing */
    char *fwd_copy = NULL;
    if(should_forward) {
        fwd_copy = (char*) malloc((size_t) prefix_len + (size_t) payload_len + 1);
        if(!fwd_copy)
            should_forward = 0;
        else {
            memcpy(fwd_copy, buf, prefix_len);
            if(payload_len > 0)
                memcpy(fwd_copy + prefix_len, colon + 1, payload_len);
            fwd_copy[prefix_len + payload_len] = '\0';
        }
    }

    int ok = vj_event_parse_msg(v, (char*)buf, len);
    if(!ok) {
        veejay_msg(0, "Error while parsing '%.*s'", len, fwd_copy ? fwd_copy : "");
        free(fwd_copy);
        return 0;
    }

    if(!should_forward)
        return 0;

    char inject[64];
    int inject_len = snprintf(inject, sizeof(inject), ":%d %d %d:",
        capture_playback_mode,
        capture_sample_id,
        capture_key_effect);

    if(inject_len <= 0 || inject_len >= (int)sizeof(inject)) {
        veejay_msg(0, "Buffer misuse while building forwarded VIMS message");
        free(fwd_copy);
        return 0;
    }

    int new_msg_len = prefix_len + inject_len + payload_len;
    int required_total = *out_size + new_msg_len + 2;

    if(required_total > *out_capacity)
    {
        int new_cap = (*out_capacity <= 0) ? 256 : *out_capacity;

        while(new_cap < required_total)
            new_cap = (new_cap * 2) + 64;

        char *tmp = realloc(*out_buf, new_cap);
        if(!tmp) {
            free(fwd_copy);
            return 0;
        }

        *out_buf = tmp;
        *out_capacity = new_cap;
    }

    char *dst = *out_buf + *out_size;

    memcpy(dst, fwd_copy, prefix_len);
    dst += prefix_len;

    memcpy(dst, inject, inject_len);
    dst += inject_len;

    if(payload_len > 0) {
        memcpy(dst, fwd_copy + prefix_len, payload_len);
        dst += payload_len;
    }
    free(fwd_copy);

    *dst = ';';
    dst++;

    *out_size += new_msg_len + 1;
    (*out_buf)[*out_size] = '\0';

    to_master_n_queued++;

    return 1;
}

char *vj_bundle_format_messages(
    int msg_count,
    const char *messages_in)
{
    if (!messages_in)
        return NULL;

    size_t required_len = 4 + 3 + 1 + strlen(messages_in) + 2;

    char *bundle_buf = (char *)malloc(required_len);
    if (!bundle_buf)
        return NULL;

    int written = snprintf(bundle_buf, required_len, "BUN:%03d{%s}", msg_count, messages_in);

    if (written > 0 && written < (int)required_len) {
        return bundle_buf;
    }

    free(bundle_buf);
    return NULL;
}


int vj_event_parse_and_maybe_requeue_events(void *ptr, char *buf, int len) {

    veejay_t *v = (veejay_t*) ptr;

    int ret = 0;

    if( to_master_buf == NULL ) {
        to_master_buf = malloc( sizeof(char) * to_master_capacity);
        if(to_master_buf) {
            to_master_buf[0] = '\0';
        }
    }

    if( to_master_buf != NULL ) {
        ret = vj_parse_and_queue_to_master(
            v,
            buf,
            len,
            &to_master_buf,
            &to_master_size,
            &to_master_capacity);
    }
    return ret;
}

void vj_event_dispatch_requeued_events(veejay_t *v) {

    if( to_master_n_queued > 0 && v->master_origin != NULL ) {
        if(v->master_client == NULL ) {
            v->master_client = vj_client_alloc();
            if(vj_client_connect(v->master_client, v->master_origin,NULL, v->master_origin_port )!=1) {
                vj_client_close(v->master_client);
                vj_client_free(v->master_client);
                v->master_client = NULL;
            }
        }

        if (v->master_client) {
            char *bundle = vj_bundle_format_messages(to_master_n_queued, to_master_buf);
            if (bundle) {
                size_t bundle_len = strlen(bundle);
                veejay_msg(VEEJAY_MSG_DEBUG, "Dispatch %s", bundle);
                if(bundle_len > INT_MAX) {
                    veejay_msg(VEEJAY_MSG_ERROR,
                               "Forwarded VIMS bundle is too large (%zu bytes)",
                               bundle_len);
                }
                else if(bundle_len > 999) {
                    vj_client_send_long(v->master_client,
                                        V_CMD,
                                        (unsigned char*)bundle,
                                        (int)bundle_len);
                }
                else {
                    vj_client_send(v->master_client,
                                   V_CMD,
                                   (unsigned char*)bundle);
                }
                free(bundle);
            }
        }
    }

    if(to_master_buf) {
        free(to_master_buf);
        to_master_buf = NULL;
        to_master_capacity = 128;
        to_master_size = 0;
        to_master_n_queued = 0;
    }
}

void vj_event_update_remote(void *ptr)
{
    veejay_t *v = (veejay_t*)ptr;
    int i;

    int p1 = vj_server_poll( v->vjs[VEEJAY_PORT_CMD] );
    int p2 = vj_server_poll( v->vjs[VEEJAY_PORT_STA] );
    int p3 = vj_server_poll( v->vjs[VEEJAY_PORT_DAT] );

    int has_n=0;

    if( p1  )
        has_n += vj_server_new_connection(v->vjs[VEEJAY_PORT_CMD]);
    
    if( p2 )
        has_n += vj_server_new_connection( v->vjs[VEEJAY_PORT_STA] );
    
    if( p3 )
        has_n += vj_server_new_connection( v->vjs[VEEJAY_PORT_DAT] );

    if( v->settings->use_vims_mcast )
    {
        int res = vj_server_poll( v->vjs[VEEJAY_PORT_MAT] );
        if( res > 0 ) {
             res = vj_server_update(v->vjs[VEEJAY_PORT_MAT],0 );
            if(res > 0)
            {
                /* multicast commands have no TCP connection to reply on */
                const int saved_link = v->uc->current_link;
                v->uc->current_link = -1;
                char *buf = NULL;
                int len =0;
                while( ( buf = vj_server_retrieve_msg( v->vjs[VEEJAY_PORT_MAT], 0, &len )) != NULL )
                {   
                    vj_event_parse_and_maybe_requeue_events( v, buf,len );
                }
                v->uc->current_link = saved_link;
            }
        }
    }

    v->settings->is_dat = 0;
    for( i = 0; i < VJ_MAX_CONNECTIONS; i ++ )
    {   
        if( vj_server_link_can_read( v->vjs[VEEJAY_PORT_CMD], i ) )
        {
            vj_server_init_msg_pool( v->vjs[VEEJAY_PORT_CMD], i ); // ensure pool is ready

            int res = vj_server_update( v->vjs[VEEJAY_PORT_CMD], i );
            if(res>0)
            {
                v->uc->current_link = i;
                int len = 0;
                char *buf  = NULL;
                while( (buf= vj_server_retrieve_msg(v->vjs[VEEJAY_PORT_CMD],i, &len))!= NULL )
                {
                    vj_event_parse_and_maybe_requeue_events( v, buf, len);
                }
            }
            else if( res <= 0 )
            {
                _vj_server_del_client( v->vjs[VEEJAY_PORT_CMD], i );
                _vj_server_del_client( v->vjs[VEEJAY_PORT_STA], i );
            }
        }
    }

    v->settings->is_dat = 1;
    for( i = 0; i < VJ_MAX_CONNECTIONS; i ++ )
    {   
        if( vj_server_link_can_read( v->vjs[VEEJAY_PORT_DAT], i ) )
        {
            vj_server_init_msg_pool( v->vjs[VEEJAY_PORT_DAT], i ); // ensure pool is ready
                
            int res = vj_server_update( v->vjs[VEEJAY_PORT_DAT], i );
            if(res>0)
            {
                v->uc->current_link = i;
                int len = 0;
                char *buf  = NULL;
                while( (buf = vj_server_retrieve_msg(v->vjs[VEEJAY_PORT_DAT],i, &len))!= NULL )
                {
                    vj_event_parse_and_maybe_requeue_events( v, buf,len );
                }
            }
            else if( res <= 0 )
            {
                _vj_server_del_client( v->vjs[VEEJAY_PORT_DAT], i );
            }
        }
    }

    vj_event_dispatch_requeued_events(v);

    v->settings->is_dat = 0;
    void *macro = NULL;

    if(SAMPLE_PLAYING(v)) {
        macro = sample_get_macro(v->uc->sample_id);
    } else if (STREAM_PLAYING(v)) {
        macro = vj_tag_get_macro(v->uc->sample_id);
    }

    if(macro == NULL) {
        return;
    }

}

void    vj_event_commit_bundle( veejay_t *v, int key_num, int key_mod)
{
    char bundle[4096];
    vj_event_create_effect_bundle(v, bundle, key_num, key_mod );
}

int     vj_event_push(void *eptr, int mod )
{
    int tail = atomic_load_int(&EVENT_QUEUE.tail);
    int next = (tail + 1) % EVENT_QUEUE_SIZE;

    int head = atomic_load_int(&EVENT_QUEUE.head);
    if( next == head ) {
        if(!atomic_load_int(&event_queue_full_reported)) {
            atomic_store_int(&event_queue_full_reported, 1);
            veejay_msg(VEEJAY_MSG_DEBUG, "Event queue is full; dropping SDL input until the queue drains");
        }
        return 0;
    }

    SDL_Event *e = (SDL_Event*) eptr;

    EVENT_QUEUE.events[tail] = *e;
    EVENT_QUEUE.mods[tail] = mod;

    atomic_store_int(&EVENT_QUEUE.tail, next );

    if(atomic_load_int(&event_queue_full_reported))
        atomic_store_int(&event_queue_full_reported, 0);

    return 1;
}

int     vj_event_pop(void *eptr, int *mod_state)
{
    int head = atomic_load_int(&EVENT_QUEUE.head);
    int tail = atomic_load_int(&EVENT_QUEUE.tail);

    if(head == tail)
        return 0;
    SDL_Event *e = (SDL_Event*) eptr;

    *e = EVENT_QUEUE.events[head];
    if(mod_state)
        *mod_state = EVENT_QUEUE.mods[head];

    atomic_store_int(&EVENT_QUEUE.head, (head+1) % EVENT_QUEUE_SIZE);
    return 1;
}

#ifdef HAVE_SDL
int vj_event_single_fire(void *ptr , SDL_Event event, int pressed)
{
    SDL_KeyboardEvent *key = &event.key;
    veejay_t *v =  (veejay_t*) ptr;
    int vims_mod = 0;
    vj_keyboard_event *ev = NULL;

    if( event.type == SDL_KEYDOWN || event.type == SDL_KEYUP ) {    
        SDL_Keymod mod = key->keysym.mod;
    
        if(mod & KMOD_SHIFT)
            vims_mod |= VIMS_MOD_SHIFT;
        if(mod & KMOD_ALT)
            vims_mod |= VIMS_MOD_ALT;
        if(mod & KMOD_CTRL)
            vims_mod |= VIMS_MOD_CTRL;
        if( (mod & KMOD_CAPS) ) {
            vims_mod = VIMS_MOD_CAPSLOCK; // FIXME change to |= or not ???
        }

        int vims_key = key->keysym.scancode;
        int index = vims_mod * SDL_NUM_SCANCODES + vims_key;

        ev = get_keyboard_event( index );

        if( ev == NULL ) {
            char keycombo[128];
            vj_format_keycombo(keycombo, sizeof(keycombo),vims_key, vims_mod,1);
            veejay_msg(VEEJAY_MSG_DEBUG, "(VIMS) Key %s not bound to any event", keycombo);
        }
    }

    if(!ev )
    {
        if(event.type == SDL_MOUSEWHEEL && event.wheel.y >0 && v->use_osd != 3 ) {
            char msg[8];
            int len = snprintf(msg,sizeof(msg),"%03d:;", VIMS_VIDEO_SKIP_SECOND );
            vj_event_parse_and_maybe_requeue_events( (veejay_t*) ptr, msg, len );
            return 1;
        } else if (event.type == SDL_MOUSEWHEEL && event.wheel.y < 0 && v->use_osd != 3) {
            char msg[8];
            int len = snprintf(msg,sizeof(msg), "%03d:;", VIMS_VIDEO_PREV_SECOND );
            vj_event_parse_and_maybe_requeue_events( (veejay_t*) ptr, msg, len );
            return 1;
        }   
        return 0;
    }

    int event_id = ev->vims->list_id;
    if( event_id >= VIMS_BUNDLE_START && event_id < VIMS_BUNDLE_END )
    {
        vj_msg_bundle *bun = vj_event_bundle_get(event_id );
        if(!bun)
        {
            veejay_msg(VEEJAY_MSG_DEBUG, "Requested VIMS Bundle %d does not exist", event_id);
            return 0;
        }
        vj_event_parse_bundle( (veejay_t*) ptr, bun->bundle );
    }
    else
    {
        char msg[128];
        int len;
        if( ev->arg_len > 0 )
        {
            len = snprintf(msg,sizeof(msg), "%03d:%s;", event_id, ev->arguments );
        }
        else
            len = snprintf(msg,sizeof(msg), "%03d:;", event_id );

        v->log_suppression = 0;
        vj_event_parse_and_maybe_requeue_events( (veejay_t*) ptr, msg, len );
        v->log_suppression = 1;
    }
    return 1;
}
#endif

void vj_event_none(void *ptr, const char format[], va_list ap)
{
    veejay_msg(VEEJAY_MSG_DEBUG, "No action implemented for requested event");
}

#ifdef HAVE_XML2
static  void    get_cstr( xmlDocPtr doc, xmlNodePtr cur, const xmlChar *what, char *dst, size_t dst_len )
{
    char *t = NULL;
    if(! xmlStrcmp( cur->name, what ))
    {
        t = get_xml_str( doc, cur );
        veejay_strncpy( dst, t, dst_len );  
        free(t);
    }
}

static  void    get_fstr( xmlDocPtr doc, xmlNodePtr cur, const xmlChar *what, float *dst )
{
    if(!xmlStrcmp( cur->name, what ))
    {
        *dst = get_xml_float( doc, cur );
    }
}

static  void    get_istr( xmlDocPtr doc, xmlNodePtr cur, const xmlChar *what, int *dst )
{
    if(! xmlStrcmp( cur->name, what ))
    {
        *dst = get_xml_int( doc, cur );
    }
}

#define XML_CONFIG_STREAM       "stream"
#define XML_CONFIG_STREAM_SOURCE    "source"
#define XML_CONFIG_STREAM_FILENAME  "filename"
#define XML_CONFIG_STREAM_TYPE      "type"
#define XML_CONFIG_STREAM_COLOR     "rgb"
#define XML_CONFIG_STREAM_OPTION    "option"
#define XML_CONFIG_STREAM_CHAIN     "fxchain"

#define XML_CONFIG_KEY_SYM "key_symbol"
#define XML_CONFIG_KEY_MOD "key_modifier"
#define XML_CONFIG_KEY_VIMS "vims_id"
#define XML_CONFIG_KEY_EXTRA "extra"
#define XML_CONFIG_EVENT "event"
#define XML_CONFIG_FILE "config"
#define XML_CONFIG_SETTINGS    "run_settings"
#define XML_CONFIG_SETTING_PORTNUM "port_num"
#define XML_CONFIG_SETTING_HOSTNAME "hostname"
#define XML_CONFIG_SETTING_PRIOUTPUT "primary_output"
#define XML_CONFIG_SETTING_PRINAME   "primary_output_destination"
#define XML_CONFIG_SETTING_SDLSIZEX   "SDLwidth"
#define XML_CONFIG_SETTING_SDLSIZEY   "SDLheight"
#define XML_CONFIG_SETTING_AUDIO     "audio"
#define XML_CONFIG_SETTING_SYNC      "sync"
#define XML_CONFIG_SETTING_TIMER     "timer"
#define XML_CONFIG_SETTING_FPS       "output_fps"
#define XML_CONFIG_SETTING_GEOX      "Xgeom_x"
#define XML_CONFIG_SETTING_GEOY      "Xgeom_y"
#define XML_CONFIG_SETTING_BEZERK    "bezerk"
#define XML_CONFIG_SETTING_COLOR     "nocolor"
#define XML_CONFIG_SETTING_YCBCR     "chrominance_level"
#define XML_CONFIG_SETTING_WIDTH     "output_width"
#define XML_CONFIG_SETTING_HEIGHT    "output_height"
#define XML_CONFIG_SETTING_DFPS      "dummy_fps"
#define XML_CONFIG_SETTING_DUMMY    "dummy"
#define XML_CONFIG_SETTING_NORM      "video_norm"
#define XML_CONFIG_SETTING_MCASTOSC  "mcast_osc"
#define XML_CONFIG_SETTING_MCASTVIMS "mcast_vims"
#define XML_CONFIG_SETTING_SCALE     "output_scaler"    
#define XML_CONFIG_SETTING_PMODE    "play_mode"
#define XML_CONFIG_SETTING_PID      "play_id"
#define XML_CONFIG_SETTING_SAMPLELIST "sample_list"
#define XML_CONFIG_SETTING_FILEASSAMPLE "file_as_sample"
#define XML_CONFIG_SETTING_EDITLIST   "edit_list"
#define XML_CONFIG_BACKFX         "backfx"
#define XML_CONFIG_COMPOSITEMODE    "composite_mode"
#define XML_CONFIG_SCALERFLAGS      "scaler_flags"
#define XML_CONFIG_SETTING_OSD      "use_osd"

static void vj_event_format_xml_settings( veejay_t *v, xmlNodePtr node  )
{
    put_xml_int( node, XML_CONFIG_SETTING_PRIOUTPUT, v->video_out );
    put_xml_int( node, XML_CONFIG_SETTING_SDLSIZEX, v->bes_width );
    put_xml_int( node, XML_CONFIG_SETTING_SDLSIZEY, v->bes_height );
    put_xml_int( node, XML_CONFIG_SETTING_GEOX, v->uc->geox );
    put_xml_int( node, XML_CONFIG_SETTING_GEOY, v->uc->geoy );
    put_xml_int( node, XML_CONFIG_SETTING_WIDTH, v->video_output_width );
    put_xml_int( node, XML_CONFIG_SETTING_HEIGHT, v->video_output_height );
    put_xml_int( node, XML_CONFIG_SETTING_AUDIO, v->audio );
    put_xml_int( node, XML_CONFIG_SETTING_SYNC, atomic_load_int(&v->sync_correction) );
    put_xml_int( node, XML_CONFIG_SETTING_TIMER, v->uc->use_timer );
    put_xml_int( node, XML_CONFIG_SETTING_BEZERK, v->bezerk );
    put_xml_int( node, XML_CONFIG_SETTING_COLOR, veejay_is_colored() );
    put_xml_int( node, XML_CONFIG_SETTING_YCBCR, v->pixel_format );
    put_xml_float( node, XML_CONFIG_SETTING_DFPS, v->dummy->fps );
    put_xml_int( node, XML_CONFIG_SETTING_NORM, v->dummy->norm );
    put_xml_int( node, XML_CONFIG_SETTING_DUMMY, v->dummy->active );
    put_xml_int( node, XML_CONFIG_SETTING_MCASTOSC, v->settings->use_mcast );
    put_xml_int( node, XML_CONFIG_SETTING_MCASTVIMS, v->settings->use_vims_mcast );
    put_xml_int( node, XML_CONFIG_SETTING_SCALE, v->settings->zoom );
    put_xml_float( node, XML_CONFIG_SETTING_FPS, v->settings->output_fps );
    put_xml_int( node, XML_CONFIG_SETTING_PMODE, v->uc->playback_mode );
    put_xml_int( node, XML_CONFIG_SETTING_PID, v->uc->sample_id );
    put_xml_int( node, XML_CONFIG_BACKFX, v->settings->fxdepth );
    put_xml_int( node, XML_CONFIG_COMPOSITEMODE, v->settings->composite );
    put_xml_int( node, XML_CONFIG_SCALERFLAGS, v->settings->sws_templ.flags );
    put_xml_int( node, XML_CONFIG_SETTING_FILEASSAMPLE, v->uc->file_as_sample );
    put_xml_int( node, XML_CONFIG_SETTING_OSD, v->use_osd );
}

static void vj_event_xml_parse_config( veejay_t *v, xmlDocPtr doc, xmlNodePtr cur )
{
    if( veejay_get_state(v) != LAVPLAY_STATE_STOP)
        return;

    int c = 0;
    char sample_list[1024];
    // FIXME editlist loading ; veejay restart

    int sync_cor = 1;
    while( cur != NULL )
    {
        get_cstr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_SAMPLELIST, sample_list,sizeof(sample_list) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_PORTNUM, &(v->uc->port) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_PRIOUTPUT, &(v->video_out) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_SDLSIZEX, &(v->bes_width) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_SDLSIZEY, &(v->bes_height) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_AUDIO, &(v->audio) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_SYNC, &sync_cor );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_TIMER, &(v->uc->use_timer) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_GEOX, &(v->uc->geox) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_GEOY, &(v->uc->geoy) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_BEZERK, &(v->bezerk) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_COLOR, &c );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_YCBCR, &(v->pixel_format) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_WIDTH, &(v->video_output_width) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_HEIGHT,&(v->video_output_height) );
        get_fstr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_DFPS, &(v->dummy->fps ) );
//      get_cstr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_NORM, &(v->dummy->norm) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_DUMMY, &(v->dummy->active) ); 
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_MCASTOSC, &(v->settings->use_mcast) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_MCASTVIMS, &(v->settings->use_vims_mcast) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_SCALE, &(v->settings->zoom) );
        get_fstr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_FPS, &(v->settings->output_fps ) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_PMODE, &(v->uc->playback_mode) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_PID, &(v->uc->sample_id ) );    
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_BACKFX, &(v->settings->fxdepth) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_COMPOSITEMODE, &(v->settings->composite) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SCALERFLAGS, &(v->settings->sws_templ.flags));
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_FILEASSAMPLE, &(v->uc->file_as_sample));
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_SETTING_OSD, &(v->use_osd));

        cur = cur->next;
    }

    atomic_store_int(&(v->sync_correction), sync_cor);

    veejay_set_colors( c );
    v->settings->action_scheduler.sl = vj_strdup( sample_list );
    veejay_msg(VEEJAY_MSG_DEBUG, "Scheduled '%s' for restart", sample_list );
        
    v->settings->action_scheduler.state = 1;
}

void vj_event_xml_new_keyb_event( void *ptr, xmlDocPtr doc, xmlNodePtr cur )
{
    int key = 0;
    int key_mod = 0;
    int event_id = 0;   
    
    char msg[4096];
    veejay_memset(msg,0,sizeof(msg));

    while( cur != NULL )
    {
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_KEY_VIMS, &event_id );
        get_cstr( doc, cur, (const xmlChar*) XML_CONFIG_KEY_EXTRA, msg,sizeof(msg) );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_KEY_SYM, &key );
        get_istr( doc, cur, (const xmlChar*) XML_CONFIG_KEY_MOD, &key_mod );        
        cur = cur->next;
    }

    if( event_id <= 0 )
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid key '%s' in configuration file", XML_CONFIG_KEY_VIMS);
        return;
    }

    if( event_id >= VIMS_BUNDLE_START && event_id < VIMS_BUNDLE_END )
    {
        int b_key = key, b_mod = key_mod;
        if( vj_event_bundle_exists(event_id))
        {
            vj_msg_bundle *mm = vj_event_bundle_get( event_id );
            if( mm )
            {
                b_key = mm->accelerator;
                b_mod = mm->modifier;
            }
            if(!override_keyboard)
            {
                veejay_msg(VEEJAY_MSG_WARNING,
                     "VIMS Bundle %d already exists. Ignoring VIMS Bundle defined in action file", event_id);
                return;
            }
            else
            {
                if(vj_event_bundle_del(event_id) != 0)
                {
                    veejay_msg(VEEJAY_MSG_ERROR, "Unable to delete VIMS bundle %d", event_id);
                    return;
                }
            }
        }

        vj_msg_bundle *m = vj_event_bundle_new( msg, event_id);
        if(!m)
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Failed to create a new VIMS Bundle %d - [%s]", event_id, msg );
            return;
        }
    
        m->accelerator = b_key;
        m->modifier    = b_mod;


        if(vj_event_bundle_store(m)) {
            char keycombo[128];
            vj_format_keycombo(keycombo, sizeof(keycombo),b_key, b_mod, 1);

            veejay_msg(VEEJAY_MSG_INFO,
                "(VIMS) VIMS bundle %d [%s] -> Key [%s]",
                event_id,
                msg,
                keycombo
            );

        }
    }

#ifdef HAVE_SDL
    if( key > 0 && key_mod >= 0)
    {
        if( override_keyboard )
            vj_event_unregister_keyb_event( key, key_mod );
        if( !vj_event_register_keyb_event( event_id, key, key_mod, NULL ))
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to attach key %d with modifier %d to VIMS Bundle %d", key,key_mod,event_id);
    }
#endif
}

int  veejay_load_action_file( void *ptr, char *file_name )
{
    xmlDocPtr doc;
    xmlNodePtr cur;

    veejay_t *v = (veejay_t*) ptr;
    if(!file_name)
        return 0;

    doc = xmlParseFile( file_name );

    if(doc==NULL) {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to open file '%s' for reading", file_name);   
        return 0;
    }
    
    cur = xmlDocGetRootElement( doc );
    if( cur == NULL)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "The file '%s' is not in the expected format", file_name);
        xmlFreeDoc(doc);
        return 0;
    }

    if( xmlStrcmp( cur->name, (const xmlChar *) XML_CONFIG_FILE))
    {
        veejay_msg(VEEJAY_MSG_ERROR, "The file '%s' is not a Veejay Action File", file_name );
        xmlFreeDoc(doc);
        return 0;
    }

    cur = cur->xmlChildrenNode;
    override_keyboard = 1;
    while( cur != NULL )
    {
        if( !xmlStrcmp( cur->name, (const xmlChar*) XML_CONFIG_SETTINGS ) )
        {
            vj_event_xml_parse_config( v, doc, cur->xmlChildrenNode  );
        }
        if( !xmlStrcmp( cur->name, (const xmlChar *) XML_CONFIG_EVENT ))
        {
            vj_event_xml_new_keyb_event( (void*)v, doc, cur->xmlChildrenNode );
        }
        cur = cur->next;
    }
    override_keyboard = 0;
    xmlFreeDoc(doc);    
    return 1;
}

void    vj_event_format_xml_event( xmlNodePtr node, int event_id )
{
    int key_id=0;
    int key_mod=-1;

    if( event_id >= VIMS_BUNDLE_START && event_id < VIMS_BUNDLE_END)
    {
            /* its a Bundle !*/
        vj_msg_bundle *m = vj_event_bundle_get( event_id );
        if(!m) 
        {   
            veejay_msg(VEEJAY_MSG_ERROR, "VIMS Bundle %d does not exist", event_id);
            return;
        }
    
        put_xml_str( node, XML_CONFIG_KEY_EXTRA, m->bundle );
    }

    put_xml_int( node, XML_CONFIG_KEY_VIMS, event_id );
        
#ifdef HAVE_SDL
    if(key_id > 0 && key_mod >= 0 )
    {
        put_xml_int( node, XML_CONFIG_KEY_SYM, key_id );
        put_xml_int( node, XML_CONFIG_KEY_MOD, key_mod );
    }
#endif
}

void vj_event_write_actionfile(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    char file_name[512];
    int args[2] = {0,0};
    int i;
    //veejay_t *v = (veejay_t*) ptr;
    xmlDocPtr doc;
    xmlNodePtr rootnode,childnode;  
    P_A(args,sizeof(args),file_name,sizeof(file_name),format,ap);
    doc = xmlNewDoc( (const xmlChar*) "1.0" );
    rootnode = xmlNewDocNode( doc, NULL, (const xmlChar*) XML_CONFIG_FILE,NULL);
    xmlDocSetRootElement( doc, rootnode );

    childnode = xmlNewChild( rootnode, NULL, (const xmlChar*) XML_CONFIG_SETTINGS, NULL );
    vj_event_format_xml_settings( v, childnode  );

    for( i = 0; i < VIMS_MAX; i ++ )
    {
        if( net_list[i].list_id > 0 )
        {   
            childnode = xmlNewChild( rootnode,NULL,(const xmlChar*) XML_CONFIG_EVENT ,NULL);
            vj_event_format_xml_event( childnode, i );
        }
    }
    xmlSaveFormatFile( file_name, doc, 1);

    veejay_msg(VEEJAY_MSG_INFO, "Saved Action file as '%s'" , file_name );
    xmlFreeDoc(doc);    
}
#endif  // XML2
void    vj_event_read_file( void *ptr,  const char format[], va_list ap )
{
    char file_name[512];
    int args[1];

    P_A(args,sizeof(args),file_name,sizeof(file_name),format,ap);

#ifdef HAVE_XML2
    if(veejay_load_action_file( ptr, file_name ))
        veejay_msg(VEEJAY_MSG_INFO, "Loaded Action file '%s'", file_name );
    else
        veejay_msg(VEEJAY_MSG_ERROR,"Unable to load Action file '%s'", file_name );
#endif
}

#ifdef HAVE_SDL
vims_key_list   *vj_event_get_keys( int event_id )
{
    vims_key_list *list = vj_calloc( sizeof(vims_key_list));
    if ( event_id >= VIMS_BUNDLE_START && event_id < VIMS_BUNDLE_END )
        {
                if( vj_event_bundle_exists( event_id ))
                {
                        vj_msg_bundle *bun = vj_event_bundle_get( event_id );
                        if( bun )
                        {
                                list->key_symbol = bun->accelerator;
                                list->key_mod = bun->modifier;
                        }
                }
        return list;
    }
    uintptr_t eid = (uintptr_t) event_id;

    hnode_t *node = hash_lookup(keyboard_eventid_map, (void*) eid);
    if(node == NULL) {
        return list;
    }

    vj_keyboard_event *ev = hnode_get( node );
    if(ev)
    {
        list->key_symbol = ev->key_symbol;
        list->key_mod = ev->key_mod;
        list->args = ev->arguments;
        list->arg_len = ev->arg_len;
    }

    return list;
}

void    vj_event_unregister_keyb_event( int sdl_key, int modifier )
{
    int index = (modifier * SDL_NUM_SCANCODES) + sdl_key;
    vj_keyboard_event *ev = get_keyboard_event( index );
    if(ev)
    {
        vj_msg_bundle *m = vj_event_bundle_get( ev->event_id );
        if(m) 
        {
            m->accelerator = 0;
            m->modifier = 0;

            vj_event_bundle_update( m, ev->event_id );
        }

        veejay_msg(VEEJAY_MSG_DEBUG, "Dropped key binding for VIMS Bundle %d", ev->event_id);

        del_keyboard_event( index );
    }
}

static int vj_event_update_key_collection(vj_keyboard_event *ev, int index)
{
    hnode_t *node = hnode_create( ev );
    hnode_t *node2 = hnode_create( ev );
    if(!node || !node2)
    {
        if(node)
            hnode_destroy(node);
        if(node2)
            hnode_destroy(node2);
        veejay_msg(0,"Unable to create a new node");
        return 0;
    }

    uintptr_t tid = (uintptr_t) index;
    uintptr_t eid = (uintptr_t) ev->event_id;

    hnode_t *old = hash_lookup( keyboard_events, (void*) tid );
    if(old) {
        hash_delete( keyboard_events, old );
        hnode_destroy(old);
    }

    old = hash_lookup( keyboard_eventid_map, (void*) eid );
    if(old) {
        hash_delete( keyboard_eventid_map, old );
        hnode_destroy(old);
    }

    //register keybinding by index (SDLK key mne)
    hash_insert( keyboard_events, node, (void*) tid );

    //register keybinding by event id
    hash_insert( keyboard_eventid_map, node2, (void*) eid );

    return 1;
}

int     vj_event_register_keyb_event(int event_id, int symbol, int modifier, const char *value)
{
    int offset = SDL_NUM_SCANCODES * modifier;
    int index = offset + symbol;
    int is_bundle = (event_id >= VIMS_BUNDLE_START && event_id < VIMS_BUNDLE_END);
    int key_configured = 0;

    vj_keyboard_event *ff = get_keyboard_event(index);
    if( ff == NULL ) {
        char *extra = (char*) value;
        /* registering a new bundle or vims event triggered by key action */
        if(is_bundle) {
            char val[10];
            snprintf(val, sizeof(val), "%d", event_id);
            extra = val;
        }   
        ff = new_keyboard_event( symbol, modifier, extra, event_id ); 
        if( ff == NULL ) {
            veejay_msg(VEEJAY_MSG_ERROR, "Failed to register a new action");
            return 0;
        }
        key_configured = 1;
    }
    else {
        /* the action already exists, free old stuff */
        if(ff->arguments) {
            free(ff->arguments);
        }
    }

    if( is_bundle ) {
        vj_msg_bundle *bun = vj_event_bundle_get( event_id );
        bun->accelerator = symbol;
        bun->modifier = modifier;
        vj_event_bundle_update( bun, event_id );
    }

    if(!key_configured)
        configure_vims_key_event( ff,symbol,modifier, event_id, value );

    return vj_event_update_key_collection(ff, index);
}
#endif
static void vj_event_init_network_events()
{
    int i;
    int net_id = 0;
    for( i = 0; i <= 600; i ++ )
    {
        net_list[ net_id ].act =
            (vj_event) vj_event_vevo_get_event_function( i );

        if( net_list[ net_id ].act )
        {
            net_list[net_id].list_id = i;
            net_id ++;
        }
    }   
    veejay_msg(VEEJAY_MSG_DEBUG, "Registered %d VIMS events", net_id );

    if( getenv("VEEJAY_LOG_NET_IO") != NULL ) {
        veejay_msg(VEEJAY_MSG_WARNING, "Enabling VIMS message receiver logging");
        vims_logging = 1;
    }

}
#ifdef HAVE_SDL
char *find_keyboard_default(int id)
{
    char *result = NULL;
    int i;
    for( i = 1; vj_event_default_sdl_keys[i].event_id != 0; i ++ )
    {
        if( vj_event_default_sdl_keys[i].event_id == id )
        {
            if( vj_event_default_sdl_keys[i].value != NULL )
                result = vj_strdup( vj_event_default_sdl_keys[i].value );
            break;
        }
    }
    return result;
}

static void vj_event_load_keyboard_configuration(veejay_t *info)
{
    char path[1024];
    snprintf(path,sizeof(path), "%s/keyboard.cfg", info->homedir);
    FILE *f = fopen( path,"r" );
    if(!f) {
        veejay_msg(VEEJAY_MSG_WARNING,"No user defined keyboard configuration in %s", path );
        return;
    }

    char msg[100];
    int event_id = 0;
    int key = 0;
    int mod = 0;
    int keyb_events = 0;
    while( (fscanf( f, "%d,%d,%d,\"%99[^\"]\"", &event_id, &key, &mod, msg ) ) == 4 ) {
        if( vj_event_register_keyb_event(
                event_id,
                key,
                mod,
                msg ) ) {
            keyb_events++;
        } else {
            veejay_msg(VEEJAY_MSG_ERROR,"Error registering VIMS event %03d", event_id );
        }
    }

    if( keyb_events > 0 )
        veejay_msg(VEEJAY_MSG_INFO,"Loaded %d keyboard events from %s", keyb_events, path );

    fclose(f);
}

static void vj_event_init_keyboard_defaults()
{
    int i;
    int keyb_events = 0;
    for( i = 1; vj_event_default_sdl_keys[i].event_id != 0; i ++ )
    {
        if( vj_event_register_keyb_event(
                vj_event_default_sdl_keys[i].event_id,
                vj_event_default_sdl_keys[i].key_sym,
                vj_event_default_sdl_keys[i].key_mod,
                vj_event_default_sdl_keys[i].value ))
        {
            keyb_events++;
        }
        else
        {
            veejay_msg(VEEJAY_MSG_ERROR, "VIMS event %03d does not exist ", vj_event_default_sdl_keys[i].event_id );
        }
    }
}
#endif

void vj_event_init(void *ptr)
{
    veejay_t *v = (veejay_t*) ptr;
    int i;
#ifdef HAVE_SDL 
    veejay_memset( keyboard_event_map_, 0, sizeof(keyboard_event_map_));
    veejay_memset( &EVENT_QUEUE, 0, sizeof(EVENT_QUEUE));
    atomic_store_int(&event_queue_full_reported, 0);
#endif

    init_vims_forward_cache();

    vj_init_vevo_events();
#ifdef HAVE_SDL
    if( !(keyboard_events = hash_create( MAX_KEY_MNE, int_bundle_compare, int_bundle_hash)))
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot initialize hash for keyboard events");
        return;
    }
    if( !(keyboard_eventid_map = hash_create( MAX_KEY_MNE, int_bundle_compare, int_bundle_hash))) {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot create mapping between keyboard events and VIMS event identifiers");
        return;
    }
#endif
    for(i=0; i < VIMS_MAX; i++)
    {
        net_list[i].act = vj_event_none;
        net_list[i].list_id = 0;
    }
#ifdef HAVE_SDL
    if( !(BundleHash = hash_create(MAX_KEY_MNE, int_bundle_compare, int_bundle_hash)))
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot initialize hashtable for message bundles");
        return;
    }
#endif

    vj_event_init_network_events();
#ifdef HAVE_SDL
    vj_event_init_keyboard_defaults();
    if(ptr) vj_event_load_keyboard_configuration(v);
#endif

}

static void vj_event_destroy_bundles( hash_t *h )
{
    if(!hash_isempty(h)) {
        hscan_t s = (hscan_t) {0};
        hash_scan_begin( &s, h );
        hnode_t *node = NULL;
        while((node = hash_scan_next(&s)) != NULL ) {
            vj_msg_bundle *m = hnode_get(node);
            if(m) {
                if( m->bundle )
                  free(m->bundle);
                free(m);    
            }   
        }
        hash_free_nodes( h );
    }
    hash_destroy( h );
}

#ifdef HAVE_SDL
static void vj_event_destroy_keyboard_events(void)
{
    if(keyboard_events) {
        hscan_t scan = (hscan_t) {0};
        hnode_t *node;

        hash_scan_begin(&scan, keyboard_events);
        while((node = hash_scan_next(&scan)) != NULL) {
            vj_keyboard_event *ev = hnode_get(node);

            if(ev) {
                free(ev->arguments);
                free(ev->vims);
                free(ev);
            }
        }

        hash_free_nodes(keyboard_events);
        hash_destroy(keyboard_events);
        keyboard_events = NULL;
    }

    if(keyboard_eventid_map) {
        hash_free_nodes(keyboard_eventid_map);
        hash_destroy(keyboard_eventid_map);
        keyboard_eventid_map = NULL;
    }

    veejay_memset(keyboard_event_map_, 0, sizeof(keyboard_event_map_));
}
#endif

void    vj_event_destroy(void *ptr)
{
#ifdef HAVE_SDL
    vj_event_destroy_keyboard_events();
#endif
    if(BundleHash) {
        vj_event_destroy_bundles(BundleHash);
        BundleHash = NULL;
    }

    if(sample_image_buffer) {
        free(sample_image_buffer);
        sample_image_buffer = NULL;
    }

    vj_picture_free();  

    vj_event_vevo_free();

}

void vj_event_linkclose(void *ptr, const char format[], va_list ap)
{
    (void)format;
    (void)ap;

    veejay_t *v = (veejay_t*)ptr;
    veejay_msg(VEEJAY_MSG_INFO, "Remote requested session-end");

    int i = v->uc->current_link;

    if(v->vjs[VEEJAY_PORT_CMD])
        _vj_server_del_client(v->vjs[VEEJAY_PORT_CMD], i);
    if(v->vjs[VEEJAY_PORT_STA])
        _vj_server_del_client(v->vjs[VEEJAY_PORT_STA], i);
    if(v->vjs[VEEJAY_PORT_DAT])
        _vj_server_del_client(v->vjs[VEEJAY_PORT_DAT], i);
}

void vj_event_quit(void *ptr, const char format[], va_list ap)
{
    int i;
    veejay_t *v = (veejay_t*)ptr;
    veejay_msg(VEEJAY_MSG_INFO, "Remote requested veejay quit, quitting Veejay");
//@ hang up clients
    for( i = 0; i < VJ_MAX_CONNECTIONS; i ++ )
    {   
        if( vj_server_link_used( v->vjs[VEEJAY_PORT_CMD], i ) ) 
        {
            _vj_server_del_client(v->vjs[VEEJAY_PORT_CMD],i);
            _vj_server_del_client(v->vjs[VEEJAY_PORT_STA],i);
            _vj_server_del_client(v->vjs[VEEJAY_PORT_DAT],i);
        }
    }

    veejay_quit(v);
}

void  vj_event_sample_mode(void *ptr,   const char format[],    va_list ap)
{
    /* not implemented: kept so the event table entry remains valid */
}

void    vj_event_set_framerate( void *ptr, const char format[] , va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
        int args[2];
        P_A(args,sizeof(args),NULL,0,format,ap);

    float new_fps = (float) args[0] * 0.01;

    if(new_fps == 0.0 )
        new_fps = v->current_edit_list->video_fps;
    else if (new_fps <= 0.25 ) {
        new_fps = 0.25f;
        veejay_msg(VEEJAY_MSG_WARNING, "Limited new framerate to %2.2f ", new_fps );
    }

    veejay_set_framerate( v, new_fps );
}

void    vj_event_sync_correction( void *ptr,const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];

    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] == 0 )
    {
        atomic_store_int(&v->sync_correction, 0);
        veejay_msg(VEEJAY_MSG_INFO, "Sync correction disabled");
    }
    else if( args[0] == 1 )
    {
        atomic_store_int(&v->sync_correction, 1);
        veejay_msg(VEEJAY_MSG_INFO, "Sync correction enabled");
    }

}

void vj_event_bezerk(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    if(v->bezerk) v->bezerk = 0; else v->bezerk = 1;
    if(v->bezerk==0)
        veejay_msg(VEEJAY_MSG_INFO,"Bezerk Off  :No sample-restart when changing input channels");
    else
        veejay_msg(VEEJAY_MSG_INFO,"Bezerk On :Sample-restart when changing input channels"); 
}

void vj_event_debug_level(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    if(v->verbose) v->verbose = 0; else v->verbose = 1;
    veejay_set_debug_level( v->verbose );
    if(v->verbose)
        veejay_msg(VEEJAY_MSG_INFO, "Displaying debug information" );
    else
        veejay_msg(VEEJAY_MSG_INFO, "Not displaying debug information");
}

void vj_event_suspend(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    if( veejay_get_state(v) == LAVPLAY_STATE_PAUSED )
    {
        veejay_change_state(v, LAVPLAY_STATE_PLAYING );
        veejay_msg(VEEJAY_MSG_WARNING, "Resume playback");
    }
    else {
        veejay_change_state(v, LAVPLAY_STATE_PAUSED);
        veejay_msg(VEEJAY_MSG_WARNING, "Suspend playback");
    }
}

void    vj_event_play_norestart( void *ptr, const char format[], va_list ap )
{
    int args[2];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    //@ change mode so veejay does not restart samples at all
    if( args[0] == 0 ) {    
        //@ off
        v->settings->sample_restart = 0;
    } else if ( args[0] == 1 ) {
        //@ on
        v->settings->sample_restart = 1;
    }

    veejay_msg(VEEJAY_MSG_INFO, "Sample continuous mode is %s", (v->settings->sample_restart == 0 ? "enabled" : "disabled"));
}

static int vj_event_sub_render_next(int requested, int current)
{
    if(requested < 0)
        return current ? 0 : 1;
    return requested ? 1 : 0;
}

void    vj_event_sub_render_entry( void *ptr, const char format[], va_list ap )
{
    int args[3] = { 0, -1, -1 };
    veejay_t *v = (veejay_t*) ptr;
    int changed = 0;

    P_A(args,sizeof(args),NULL,0,format,ap);

    if( SAMPLE_PLAYING(v)) {
        SAMPLE_DEFAULTS(args[0]);

        if(args[1] == -1) args[1] = sample_get_selected_entry(args[0]);
        if(v_chi(args[1])) return;

        int entry_render = 0;
        int subrender = sample_get_subrender(args[0],args[1],&entry_render);
        entry_render = vj_event_sub_render_next(args[2], entry_render);

        sample_entry_set_is_rendering(args[0],args[1], entry_render);
        subrender = sample_get_subrender(args[0],args[1],&entry_render);
        changed = 1;
        v->uc->chain_changed = 1;

        veejay_msg(VEEJAY_MSG_INFO, "%s rendering FX chain of mixing source on entry %d%s",
                ( entry_render ? "Enabled" : "Disabled" ), args[1],
                ( subrender ? "" : " (global mixing-source rendering is off)" ));
    } 
    if( STREAM_PLAYING(v)) {
        STREAM_DEFAULTS(args[0]);
        
        if(args[1] == -1) args[1] = vj_tag_get_selected_entry(args[0]);
        if(v_chi(args[1])) return;

        int entry_render = 0;
        int subrender = vj_tag_get_subrender(args[0],args[1],&entry_render);
        entry_render = vj_event_sub_render_next(args[2], entry_render);

        vj_tag_entry_set_is_rendering(args[0],args[1],entry_render);
        subrender = vj_tag_get_subrender(args[0],args[1],&entry_render);
        changed = 1;
        v->uc->chain_changed = 1;

        veejay_msg(VEEJAY_MSG_INFO, "%s rendering FX chain of mixing source on entry %d%s",
                ( entry_render ? "Enabled" : "Disabled" ), args[1],
                ( subrender ? "" : " (global mixing-source rendering is off)" ));
    }

}   


void    vj_event_sub_render( void *ptr, const char format[], va_list ap )
{
    int args[2] = { 0, -1 };
    veejay_t *v = (veejay_t*) ptr;
    int changed = 0;

    P_A(args,sizeof(args),NULL,0,format,ap);

    if( SAMPLE_PLAYING(v)) {
        SAMPLE_DEFAULTS(args[0]);
        int ignored = 0;
        int cur = sample_get_subrender(args[0],0,&ignored);
        cur = vj_event_sub_render_next(args[1], cur);

        sample_set_subrender(args[0], cur);
        cur = sample_get_subrender(args[0],0,&ignored);
        changed = 1;
        v->uc->chain_changed = 1;

        veejay_msg(VEEJAY_MSG_INFO, "%s rendering FX chains of mixing sources",
                ( cur == 1 ? "Enabled" : "Disabled" ));
    } 
    if( STREAM_PLAYING(v)) {
        STREAM_DEFAULTS(args[0]);
        int ignored = 0;
        int cur = vj_tag_get_subrender(args[0],0,&ignored);
        cur = vj_event_sub_render_next(args[1], cur);

        vj_tag_set_subrender(args[0], cur);
        cur = vj_tag_get_subrender(args[0],0,&ignored);
        changed = 1;
        v->uc->chain_changed = 1;

        veejay_msg(VEEJAY_MSG_INFO, "%s rendering FX chains of mixing sources",
                ( cur == 1 ? "Enabled" : "Disabled" ));
    }

}   

void vj_event_vims_message_forwarding( void *ptr, const char format[], va_list ap )
{
    int args[2];
    veejay_t *v = (veejay_t*) ptr;

    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] == 0) {
        v->uc->vims_mirror = 0;
    }
    else {
        v->uc->vims_mirror = 1;
    }

    if(!v->is_master) {
        veejay_msg(VEEJAY_MSG_INFO, "%s trickplay/sample switching to master veejay",
            (v->uc->vims_mirror == 0 ? "Not forwarding" : "Forwarding"));
    } else {
        veejay_msg(VEEJAY_MSG_INFO, "%s trickplay events from other veejays",
            (v->uc->vims_mirror == 0 ? "Ignoring" : "Consuming"));
    }
}

void vj_event_set_play_mode_go(void *ptr, const char format[], va_list ap) 
{
    int args[2];
    veejay_t *v = (veejay_t*) ptr;

    P_A(args,sizeof(args),NULL,0,format,ap);
    if(vj_event_valid_mode(args[1]))
    {
        if(args[1] == VJ_PLAYBACK_MODE_PLAIN) 
        {
            if( vj_has_video(v,v->edit_list) )
                veejay_change_playback_mode_transition(v, args[1], 0);
            else
                veejay_msg(VEEJAY_MSG_ERROR,
                "There are no video files in the editlist");
            return;
        }
    
        if(args[1] == VJ_PLAYBACK_MODE_SAMPLE) 
        {
            SAMPLE_DEFAULTS(args[0]);
            if(sample_exists(args[0]))
            {
                veejay_change_playback_mode_transition(v,args[1] ,args[0]);
            }
            else
            {   
                p_no_sample(args[0]);
            }
            return;
        }
        if(args[1] == VJ_PLAYBACK_MODE_TAG)
        {
            STREAM_DEFAULTS(args[0]);
            if(vj_tag_exists(args[0]))
            {
                veejay_change_playback_mode_transition(v,args[1],args[0]);
            }
            else
            {
                p_no_tag(args[0]);
            }
            return;
        }
    }
    else
    {
        p_invalid_mode();
    }
}

void    vj_event_set_rgb_parameter_type(void *ptr, const char format[], va_list ap)
{   
    int args[3];
    P_A(args,sizeof(args),NULL,0,format,ap);
    if(args[0] >= 0 && args[0] <= 3 )
    {
        vje_set_rgb_parameter_conversion_type( args[0] );
        if(args[0] == 0)
            veejay_msg(VEEJAY_MSG_INFO,"GIMP's RGB -> YUV");
        if(args[1] == 1)
            veejay_msg(VEEJAY_MSG_INFO,"CCIR601 RGB -> YUV");
        if(args[2] == 2)
            veejay_msg(VEEJAY_MSG_INFO,"Broken RGB -> YUV");
    }
    else
    {
        veejay_msg(VEEJAY_MSG_INFO, "Use: 0=GIMP , 1=CCIR601, 2=Broken");
    }
}

void vj_event_effect_set_bg(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    v->uc->take_bg = 1;
    veejay_msg(VEEJAY_MSG_INFO, "Next frame will be taken for static background");
}

void vj_event_send_keylist(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;
    unsigned int len = 0;

#ifdef HAVE_SDL
    size_t blob_size = 1024 * 64;
    char *blob = vj_calloc(blob_size);
    if (!blob)
        return;

    char *p = blob;

    if (!hash_isempty(keyboard_events))
    {
        hscan_t scan;
        hash_scan_begin(&scan, keyboard_events);
        hnode_t *node;

        while ((node = hash_scan_next(&scan)) != NULL)
        {
            vj_keyboard_event *ev = hnode_get(node);
            if (!ev) continue;

            char message[256];
            int skip = 0;

            if (ev->event_id >= VIMS_BUNDLE_START && ev->event_id < VIMS_BUNDLE_END)
            {
                skip = 1;
                if (vj_event_bundle_exists(ev->event_id))
                {
                    vj_msg_bundle *mm = vj_event_bundle_get(ev->event_id);
                    if (mm && mm->bundle)
                    {
                        skip = 0;
                        snprintf(message, sizeof(message), "%s", mm->bundle);
                    }
                }
            }
            else
            {
                if (ev->arguments)
                    snprintf(message, sizeof(message), "%03d:%s;", ev->event_id, ev->arguments);
                else
                    snprintf(message, sizeof(message), "%03d:;", ev->event_id);
            }

            if (!skip)
            {
                int msg_len = (int)strlen(message);
                int n = snprintf(p, blob_size - (p - blob),
                                 "%04d%03d%03d%03d%s",
                                 ev->event_id,
                                 ev->key_mod,
                                 ev->key_symbol,
                                 msg_len,
                                 message);
                if (n > 0)
                {
                    p += n;
                    len += n;
                }
            }
        }
    }
#endif

    char header[7];
    snprintf(header, sizeof(header), "%06d", len);
    SEND_MSG(v, header);

#ifdef HAVE_SDL
    if (len > 0)
        SEND_MSG(v, blob);

    free(blob);
#endif
}

void vj_event_send_bundles(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;
    char *buf = vj_calloc(65535);
    if (!buf) return;

    char *p = buf;
    char tmp[4096];

    for (int i = 0; i <= 600; i++)
    {
        if (i >= VIMS_BUNDLE_START && i < VIMS_BUNDLE_END)
        {
            if (!vj_event_bundle_exists(i))
                continue;

            vj_msg_bundle *m = vj_event_bundle_get(i);
            if (!m || !m->bundle)
                continue;

            int bun_len = strlen(m->bundle);
            if (bun_len <= 0)
                continue;

            int n = snprintf(tmp, sizeof(tmp),
                             "%04d%03d%03d%04d%s%03d%03d",
                             i, m->accelerator, m->modifier,
                             bun_len, m->bundle, 0, 0);

            if (n > 0)
            {
                memcpy(p, tmp, n);
                p += n;
            }
        }
        else
        {
            if (!vj_event_exists(i) || (i >= 400 && i < VIMS_BUNDLE_START))
                continue;

            char *name = vj_event_vevo_get_event_name(i);
            char *form = vj_event_vevo_get_event_format(i);

            int name_len = name ? strlen(name) : 0;
            int form_len = form ? strlen(form) : 0;

#ifdef HAVE_SDL
            vims_key_list *tree = vj_event_get_keys(i);
            while (tree)
            {
                int n = snprintf(tmp, sizeof(tmp),"%04d%03d%03d%04d%s%03d%03d",
                                 i, tree->key_symbol, tree->key_mod, name_len, name ? name : "",
                                 form_len, tree->arg_len);
                if (n > 0)
                {
                    memcpy(p, tmp, n);
                    p += n;
                }

                if (form_len)
                {
                    memcpy(p, form, form_len);
                    p += form_len;
                }

                if (tree->arg_len)
                {
                    memcpy(p, tree->args, tree->arg_len);
                    p += tree->arg_len;
                }

                vims_key_list *next = tree->next;
                free(tree);
                tree = next;
            }
#endif
            if (name)
                free(name);
            if (form)
                free(form);
        }
    }

    int pack_len = (int) (p - buf);
    char header[7];

    snprintf(header, sizeof(header), "%06d", pack_len);

    SEND_MSG(v, header);
    if (pack_len > 0)
        SEND_MSG(v, buf);

    free(buf);
}

void    vj_event_send_vimslist(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    char *buf = vj_event_vevo_list_serialize();
    SEND_MSG(v,buf);
    if(buf) free(buf);
}

void    vj_event_send_devicelist( void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;

    char *buf = vj_tag_scan_devices();
    SEND_MSG( v, buf );
    free(buf);
}

#ifdef HAVE_JACK
static void vj_event_sample_audio_sync_seek_rearm_current(veejay_t *v, long target_frame, const char *reason)
{
    if(v && SAMPLE_PLAYING(v))
        vj_perform_audio_sync_sample_seek_rearm(v, v->uc->sample_id, target_frame, reason);
}
#endif


void vj_event_sample_select(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A( args,sizeof(args), NULL ,0, format, ap);

    SAMPLE_DEFAULTS(args[0]);
    if(sample_exists(args[0]))
    {
        veejay_change_playback_mode_transition(v, VJ_PLAYBACK_MODE_SAMPLE,args[0] );
    }
    else
    {
        p_no_sample(args[0]);
    }
}

void vj_event_tag_select(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args, sizeof(args), NULL, 0, format, ap);
    STREAM_DEFAULTS(args[0]);
    if(vj_tag_exists(args[0]))
    {
        veejay_change_playback_mode_transition(v, VJ_PLAYBACK_MODE_TAG,args[0]);
    }
    else
    {
        p_no_tag(args[0]);
    }
}


void vj_event_switch_sample_tag(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;

    int last_tag = vj_tag_highest_valid_id();
    int last_sample=sample_highest_valid_id();

    if(last_tag < 1 ) 
        last_tag = 1;
    if(last_sample < 1 )
        last_sample = 1;

    if(!STREAM_PLAYING(v) && !SAMPLE_PLAYING(v))
    {
        if(sample_exists(v->last_sample_id)) 
        {
            veejay_change_playback_mode_transition(v, VJ_PLAYBACK_MODE_SAMPLE, v->last_sample_id);
            return;
        }
        if(vj_tag_exists(v->last_tag_id))
        {
            veejay_change_playback_mode_transition(v, VJ_PLAYBACK_MODE_TAG, v->last_tag_id);
            return;
        }
        if(sample_size() <= 0)
        {
            if(vj_tag_exists( last_tag ))
            {
                veejay_change_playback_mode_transition( v, VJ_PLAYBACK_MODE_TAG, last_tag);
                return;
            }
        }   
    }

    if(SAMPLE_PLAYING(v))
    {
        if(vj_tag_exists(v->last_tag_id))
        {
            veejay_change_playback_mode_transition(v, VJ_PLAYBACK_MODE_TAG, v->last_tag_id);
        }
        else if ( vj_tag_exists(last_tag)) 
            veejay_change_playback_mode_transition(v, VJ_PLAYBACK_MODE_TAG, last_tag);
    }
    else if(STREAM_PLAYING(v))
    {
        if(sample_exists(v->last_sample_id) )
        {
            veejay_change_playback_mode_transition(v, VJ_PLAYBACK_MODE_SAMPLE, v->last_sample_id);
        }
        else if( sample_exists( last_sample ))
        {
            veejay_change_playback_mode_transition(v, VJ_PLAYBACK_MODE_SAMPLE,last_sample);
        }
    }
}

void    vj_event_set_volume(void *ptr, const char format[], va_list ap)
{
    int args[1];    
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] >= 0 && args[0] <= 100)
    {
#ifdef HAVE_JACK
        if(vj_jack_set_volume(args[0]))
        {
            veejay_msg(VEEJAY_MSG_INFO, "Master volume set to %d", args[0]);
        }
        else
        {
            veejay_msg(VEEJAY_MSG_INFO, "Master volume %d stored; it applies when the JACK audio output opens", args[0]);
        }
#else
        veejay_msg(VEEJAY_MSG_ERROR, "Audio support not compiled in");
#endif
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Use a value between 0-100 for audio volume");
    }
}

void vj_event_sample_set_volume(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];

    P_A(args, sizeof(args), NULL, 0, format, ap);
    SAMPLE_DEFAULTS(args[0]);

    if(!sample_exists(args[0])) {
        p_no_sample(args[0]);
        return;
    }

    if(args[1] < 0 || args[1] > 100) {
        veejay_msg(VEEJAY_MSG_ERROR, "Use a value between 0-100 for sample audio volume");
        return;
    }

    if(sample_set_audio_volume(args[0], args[1]) == -1) {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot set sample %d audio volume", args[0]);
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO, "Sample %d audio volume set to %d", args[0], args[1]);
}


void vj_event_audio_mix_mode(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1] = { VJ_AUDIO_MIX_FOLLOW_ROUTE };
    int mode;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    mode = vj_perform_set_audio_mix_mode(v, args[0]);

    switch(mode) {
        case VJ_AUDIO_MIX_ORIGINAL_ONLY:
            veejay_msg(VEEJAY_MSG_INFO, "Audio mixer mode set to original only");
            break;
        case VJ_AUDIO_MIX_EXTERNAL_ONLY:
            veejay_msg(VEEJAY_MSG_INFO, "Audio mixer mode set to external provider only");
            break;
        case VJ_AUDIO_MIX_ORIGINAL_EXTERNAL:
            veejay_msg(VEEJAY_MSG_INFO, "Audio mixer mode set to original + external provider");
            break;
        case VJ_AUDIO_MIX_FOLLOW_ROUTE:
        default:
            veejay_msg(VEEJAY_MSG_INFO, "Audio mixer mode set to follow active route");
            break;
    }
}

void vj_event_audio_mix_crossfade(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1] = { 0 };
    int crossfade;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    crossfade = vj_perform_set_audio_mix_crossfade(v, args[0]);
    veejay_msg(VEEJAY_MSG_INFO,
               "Audio mixer crossfade set to %d (0=original, 100=external provider)",
               crossfade);
}

void vj_event_audio_master_dynamics(void *ptr, const char format[], va_list ap)
{
    int args[3] = { VJ_AUDIO_DYN_DEFAULT_MODE, VJ_AUDIO_DYN_DEFAULT_CEILING, VJ_AUDIO_DYN_DEFAULT_RELEASE };
    int mode;
    int ceiling;
    int release;

    P_A(args, sizeof(args), NULL, 0, format, ap);
    (void)ptr;

    vj_audio_dyn_set(args[0], args[1], args[2]);
    vj_audio_dyn_get(&mode, &ceiling, &release);

    veejay_msg(VEEJAY_MSG_INFO,
               "Master dynamics: %s, ceiling %.1f dBFS, release %d ms",
               mode == VJ_AUDIO_DYN_MODE_LIMITER ? "soft clip and limiter" :
               (mode == VJ_AUDIO_DYN_MODE_SOFT_CLIP ? "soft clip" : "hard clip at full scale"),
               (double)ceiling / 10.0,
               release);
}

void vj_event_set_play_mode(void *ptr, const char format[], va_list ap)
{
    int args[1];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(vj_event_valid_mode(args[0]))
    {
        int mode = args[0];
        /* check if current playing ID is valid for this mode */
        if(mode == VJ_PLAYBACK_MODE_SAMPLE)
        {
            int last_id = sample_highest_valid_id();
            int target_id = v->last_sample_id;
            if(last_id == 0)
            {
                veejay_msg(VEEJAY_MSG_ERROR, "There are no samples. Cannot switch to sample mode");
                return;
            }
            if(!sample_exists(target_id))
                target_id = last_id;
            if(sample_exists(target_id))
            {
                veejay_change_playback_mode_transition(
                    v, VJ_PLAYBACK_MODE_SAMPLE, target_id);
            }
        }
        if(mode == VJ_PLAYBACK_MODE_TAG)
        {
            int last_id = vj_tag_highest_valid_id();
            int target_id = v->last_tag_id;
            if(last_id == 0)
            {
                veejay_msg(VEEJAY_MSG_ERROR, "There are no streams. Cannot switch to stream mode");
                return;
            }
            
            if(!vj_tag_exists(target_id))
                target_id = last_id;
            if(vj_tag_exists(target_id))
            {
                veejay_change_playback_mode_transition(
                    v, VJ_PLAYBACK_MODE_TAG, target_id);
            }
        }
        if(mode == VJ_PLAYBACK_MODE_PLAIN)
        {
            if(vj_has_video(v,v->edit_list) )
                veejay_change_playback_mode_transition( v, VJ_PLAYBACK_MODE_PLAIN, 0);
            else
                veejay_msg(VEEJAY_MSG_ERROR,
                 "There are no video files in the editlist");
        }
    }
    else
    {
        p_invalid_mode();
    }
    
}

void vj_event_sample_new(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;

    if(!PLAIN_PLAYING(v) && !SAMPLE_PLAYING(v)) {
        p_invalid_mode();
        return;
    }

    int args[2];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    editlist *E = SAMPLE_PLAYING(v) ? v->current_edit_list : v->edit_list;
    if(!E || E->is_empty || !E->frame_list || E->video_frames <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot create a sample from an empty EDL");
        return;
    }

    if(args[0] < 0)
        args[0] = v->uc->sample_start;
    if(args[1] < 0)
        args[1] = (int)E->total_frames;

    if(args[0] < 0 || args[1] < args[0] ||
       (uint64_t)args[1] >= (uint64_t)E->video_frames)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Invalid inclusive sample range %d - %d; valid range is 0 - %llu",
                   args[0],
                   args[1],
                   (unsigned long long)E->total_frames);
        return;
    }

    editlist *el = veejay_edit_copy_to_new(v, E, args[0], args[1]);
    if(!el) {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot copy EDL");
        return;
    }

    sample_info *skel = sample_skeleton_new(0, (int)el->total_frames);
    if(!skel) {
        vj_el_free(el);
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to create a new sample");
        return;
    }

    skel->edit_list = el;
    if(sample_store(skel, 0) == 0) {
        veejay_msg(VEEJAY_MSG_INFO,
                   "Created new sample [%d] from inclusive EDL range %d-%d (%ld frames)",
                   skel->sample_id,
                   args[0],
                   args[1],
                   el->video_frames);
    }
    else {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to store new sample");
    }
}

static int vj_event_lock(veejay_t *v) {
    video_playback_setup *settings = v->settings;
    
    pthread_mutex_lock(&settings->mutex);

    return atomic_exchange_int(&settings->state, LAVPLAY_STATE_PAUSED);
}

static void vj_event_unlock(veejay_t *v, int old_state) {
    video_playback_setup *settings = v->settings;
    atomic_store_int(&settings->state, old_state);
    pthread_cond_broadcast(&settings->producer_wait_cv);
    pthread_cond_broadcast(&settings->renderer_wait_cv);

    pthread_mutex_unlock(&settings->mutex);
}

void    vj_event_fullscreen(void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;

    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] == 2)
        args[0] = (v->settings->full_screen ? 0 : 1);

    if(v->sdl == NULL)
        return;

    v->settings->full_screen = args[0] ? 1 : 0;
    atomic_store_int(&v->sdl_output_fullscreen, v->settings->full_screen);

    if(atomic_load_int(&v->sdl_output_initialized)) {
        int state = vj_event_lock(v);
        int applied = vj_sdl_set_fullscreen(v->sdl, v->settings->full_screen);
        vj_event_unlock(v, state);
        if(!applied)
            return;
    }

    veejay_msg(VEEJAY_MSG_INFO,"Video screen is %s",
        (v->settings->full_screen ? "full screen" : "windowed"));
}


void vj_event_set_screen_size(void *ptr, const char format[], va_list ap)
{
    int args[5];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    const int w = args[0];
    const int h = args[1];
    const int x = args[2];
    const int y = args[3];

    if(w < 0 || w > 4096 || h < 0 || h > 4096 ||
       ((w == 0) != (h == 0))) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Invalid SDL window geometry '%d %d %d %d'",
                   w, h, x, y);
        return;
    }

    if(v->sdl == NULL) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "SDL window control unavailable in this build/runtime");
        return;
    }

    if(w == 0 && h == 0) {
        if(!veejay_sdl_output_set(v, 0, 0, 0, x, y))
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to close SDL output");
        else
            veejay_msg(VEEJAY_MSG_INFO, "SDL output close requested");
        return;
    }

    if(!veejay_sdl_output_set(v, 1, w, h, x, y)) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Unable to open/resize SDL window '%d %d %d %d'",
                   w, h, x, y);
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "SDL output open/resize requested: %dx%d at %d,%d",
               w, h, x, y);
}


void    vj_event_promote_me( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    vj_server_client_promote( v->vjs[VEEJAY_PORT_CMD], v->uc->current_link );
}


static void vj_event_audio_beat_user_transport_override(veejay_t *v, int requested_speed)
{
#ifdef HAVE_JACK
    if(!v || !v->settings)
        return;

    vj_audio_beat_user_transport_override(v, &v->settings->audio_beat, requested_speed);
#else
    (void)v;
    (void)requested_speed;
#endif
}

static int vj_event_sync_start_cancel(veejay_t *v)
{
    if(!v || !v->settings)
        return 0;
    return atomic_exchange_int(&v->settings->sync_start_armed, 0);
}

void vj_event_play_stop(void *ptr, const char format[], va_list ap) 
{
    veejay_t *v = (veejay_t*) ptr;
    int canceled_sync_start = vj_event_sync_start_cancel(v);

    if(canceled_sync_start && v && v->settings &&
    atomic_load_int(&v->settings->current_playback_speed) == 0) {
        veejay_msg(VEEJAY_MSG_INFO,
                   "Canceled synchronized playback start; video remains paused");
        return;
    }

    if(STREAM_PLAYING(v))
    {
        if(!vj_event_stream_buffer_require(v))
            return;

        int speed = atomic_load_int(&v->settings->current_playback_speed);
        if(speed != 0)
        {
            v->settings->previous_playback_speed = speed;
            vj_tag_buffer_stop(v->uc->sample_id);
            veejay_set_speed(v, 0, 0);
            vj_event_audio_beat_user_transport_override(v, 0);
            veejay_msg(VEEJAY_MSG_INFO,"Buffered stream is paused");
        }
        else
        {
            int resume = v->settings->previous_playback_speed;
            if(resume == 0)
                resume = 1;
            vj_tag_buffer_set_speed(v->uc->sample_id, resume);
            veejay_set_speed(v, resume, 0);
            const int effective_speed =
                atomic_load_int(&v->settings->current_playback_speed);
            vj_event_audio_beat_user_transport_override(v, effective_speed);
            veejay_msg(VEEJAY_MSG_INFO,"Buffered stream is playing (resumed at speed %d)", resume);
        }
        vj_event_stream_buffer_update_range(v);
        return;
    }

    if(!STREAM_PLAYING(v))
    {
        int speed = atomic_load_int(&v->settings->current_playback_speed);
        if(speed != 0)
        {
            v->settings->previous_playback_speed = speed;
            veejay_set_speed(v, 0,0 );
            vj_event_audio_beat_user_transport_override(v, 0);
            veejay_msg(VEEJAY_MSG_INFO,"Video is paused");
        }
        else
        {
            veejay_set_speed(v, v->settings->previous_playback_speed,0 );
            const int effective_speed =
                atomic_load_int(&v->settings->current_playback_speed);
            vj_event_audio_beat_user_transport_override(v, effective_speed);
            veejay_msg(VEEJAY_MSG_INFO,"Video is playing (resumed at speed %d)", v->settings->previous_playback_speed);
        }
    }
    else
    {
        p_invalid_mode();
    }
}

void vj_event_set_freeze(void *ptr, const char format[], va_list ap) 
{
    veejay_t *v = (veejay_t*) ptr;

    int fx_hold = v->settings->hold_fx;
    if( fx_hold == 0 ) {
        fx_hold = 1;
    }
    else {
        fx_hold = 0;
    }
    v->settings->hold_fx = fx_hold;
    if(fx_hold) {
        v->settings->hold_fx_prev = 0;
        v->settings->output_hold_capture = 1;
    }
    else {
        v->settings->hold_fx_prev = 0;
        v->settings->output_hold_capture = 0;
        v->settings->output_hold_ready = 0;
    }
    veejay_msg(VEEJAY_MSG_INFO, "%s final output", (fx_hold == 0 ? "Unfreeze" : "Freeze"));
}

void vj_event_play_stop_all(void *ptr, const char format[], va_list ap) 
{
    veejay_t *v = (veejay_t*) ptr;
    int canceled_sync_start = vj_event_sync_start_cancel(v);
    const int current_speed =
        atomic_load_int(&v->settings->current_playback_speed);

    if(canceled_sync_start && v && v->settings &&
       current_speed == 0) {
        veejay_msg(VEEJAY_MSG_INFO,
                   "Canceled synchronized playback start; video remains paused");
        return;
    }

    if(STREAM_PLAYING(v))
    {
        vj_tag_set_chain_paused( v->uc->sample_id, current_speed == 0 ? 0 : 1 );
    }
    else if(SAMPLE_PLAYING(v)) {
    int speed = current_speed;
        if(speed != 0)
        {
            v->settings->previous_playback_speed = speed;
            veejay_set_speed(v, 0,0 );
            vj_event_audio_beat_user_transport_override(v, 0);
            sample_set_chain_paused( v->uc->sample_id, 1);
            veejay_msg(VEEJAY_MSG_INFO,"Video is paused");
        }
        else
        {
            veejay_set_speed(v, v->settings->previous_playback_speed,0 );
            const int effective_speed =
                atomic_load_int(&v->settings->current_playback_speed);
            vj_event_audio_beat_user_transport_override(v, effective_speed);
            sample_set_chain_paused( v->uc->sample_id, 0);
            veejay_msg(VEEJAY_MSG_INFO,"Video is playing (resumed at speed %d)", v->settings->previous_playback_speed);
        }

    }
    else
    {
        p_invalid_mode();
    }
}

void vj_event_feedback( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);
    if( args[0] == 0 ) {
        v->settings->feedback = 0;
    } else if ( args[0] == 1 ) {
        v->settings->feedback = 1;
        v->settings->feedback_stage = 1;
    }
    veejay_msg(VEEJAY_MSG_INFO ,"Feedback on main source is %s",
            ( v->settings->feedback ? "enabled" : "disabled") );
}

void    vj_event_render_depth( void *ptr, const char format[] , va_list ap )
{
    int args[1];
    veejay_t *v = (veejay_t*)ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);
    int status = 0;
    int toggle = 0;
    if( args[0] == 2 ) 
        toggle = 1;

    if( args[0] ) { 
        status = 1;
    }

    if( toggle ) {
        if( v->settings->fxdepth == 1 )     
            v->settings->fxdepth = 0;
        else    
            v->settings->fxdepth = 1;   
    } else {
        v->settings->fxdepth = status;
    }
    if( v->settings->fxdepth == 1 ) {
        veejay_msg(VEEJAY_MSG_INFO, "Rendering FX chain on mixing inputs");
    } else {
        veejay_msg(VEEJAY_MSG_INFO, "Not rendering FX chain on mixing inputs");
    }
}

void    vj_event_viewport_composition( void *ptr, const char format[], va_list ap )
{
    (void)ptr;
    (void)format;
    (void)ap;
}

void vj_event_play_reverse(void *ptr, const char format[], va_list ap)
{
    (void)format;
    (void)ap;

    if (!ptr)
        return;

    veejay_t *v = (veejay_t*)ptr;

    if (!v->settings)
        return;

    vj_event_sync_start_cancel(v);

    if (STREAM_PLAYING(v))
    {
        if(!vj_event_stream_buffer_require(v))
            return;

        int speed = atomic_load_int(&v->settings->current_playback_speed);
        if(speed == 0)
            speed = -1;
        else if(speed > 0)
            speed = -speed;

        vj_tag_buffer_set_speed(v->uc->sample_id, speed);
        veejay_set_speed(v, speed, 0);
        vj_event_stream_buffer_update_range(v);
        const int effective_speed =
            atomic_load_int(&v->settings->current_playback_speed);
        vj_event_audio_beat_user_transport_override(v, effective_speed);
        veejay_msg(VEEJAY_MSG_INFO, "Buffered stream is playing in reverse at speed %d", speed);
        return;
    }

    if (!STREAM_PLAYING(v))
    {
        int speed = atomic_load_int(&v->settings->current_playback_speed);

        if (speed == 0)
        {
            speed = -1;
        }
        else if (speed > 0)
        {
            speed = -speed;
        }

        veejay_set_speed(v, speed, 0);
        const int effective_speed =
            atomic_load_int(&v->settings->current_playback_speed);
        vj_event_audio_beat_user_transport_override(v, effective_speed);

        int sfd = v->settings->sfd;
        if (sfd <= 0)
            sfd = 1;

        veejay_msg(
            VEEJAY_MSG_INFO,
            "Video is playing in reverse at speed %.2fx",
            (float)speed / (float)sfd
        );
    }
    else
    {
        p_invalid_mode();
    }
}

void vj_event_play_forward(void *ptr, const char format[], va_list ap)
{
    (void)format;
    (void)ap;

    if (!ptr)
        return;

    veejay_t *v = (veejay_t*)ptr;

    if (!v->settings)
        return;

    vj_event_sync_start_cancel(v);

    if (STREAM_PLAYING(v))
    {
        if(!vj_event_stream_buffer_require(v))
            return;

        int speed = atomic_load_int(&v->settings->current_playback_speed);
        if(speed == 0)
            speed = 1;
        else if(speed < 0)
            speed = -speed;

        vj_tag_buffer_set_speed(v->uc->sample_id, speed);
        veejay_set_speed(v, speed, 0);
        vj_event_stream_buffer_update_range(v);
        const int effective_speed =
            atomic_load_int(&v->settings->current_playback_speed);
        vj_event_audio_beat_user_transport_override(v, effective_speed);
        veejay_msg(VEEJAY_MSG_INFO, "Buffered stream is playing forward at speed %d", speed);
        return;
    }

    if (!STREAM_PLAYING(v))
    {
        int speed = atomic_load_int(&v->settings->current_playback_speed);

        if (speed == 0)
            speed = 1;
        else if (speed < 0)
            speed = -speed;

        veejay_set_speed(v, speed, 0);
        const int effective_speed =
            atomic_load_int(&v->settings->current_playback_speed);
        vj_event_audio_beat_user_transport_override(v, effective_speed);

        int sfd = v->settings->sfd;
        if (sfd <= 0)
            sfd = 1;

        veejay_msg(
            VEEJAY_MSG_INFO,
            "Video is playing forward at speed %.2fx",
            (float)speed / (float)sfd
        );
    }
    else
    {
        p_invalid_mode();
    }
}


void vj_event_play_speed(void *ptr, const char format[], va_list ap)
{
    int args[2];
    veejay_t *v = (veejay_t*) ptr;
    vj_event_sync_start_cancel(v);

    if(STREAM_PLAYING(v))
    {
        P_A(args,sizeof(args),NULL,0,format,ap);
        if(!vj_event_stream_buffer_require(v))
            return;
        vj_tag_buffer_set_speed(v->uc->sample_id, args[0]);
        veejay_set_speed(v, args[0], 0);
        vj_event_stream_buffer_update_range(v);
        const int speed = atomic_load_int(&v->settings->current_playback_speed);
        vj_event_audio_beat_user_transport_override(v, speed);
        veejay_msg(VEEJAY_MSG_INFO, "Buffered stream is playing at speed %d", speed);
        return;
    }

    if(!STREAM_PLAYING(v))
    {
        int speed = 0;
        P_A(args,sizeof(args),NULL,0,format,ap);
        veejay_set_speed(v, args[0],0 );
        speed = atomic_load_int(&v->settings->current_playback_speed);
        vj_event_audio_beat_user_transport_override(v, speed);
        veejay_msg(VEEJAY_MSG_INFO, "Video is playing at speed %d now (%s)",
            speed, speed == 0 ? "paused" : speed < 0 ? "reverse" : "forward" );
    }
    else
    {
        p_invalid_mode();
    }
}

void    vj_event_hold_frame( void *ptr, const char format[], va_list ap )
{
    int args[3];
    veejay_t *v = (veejay_t*) ptr;

    if(SAMPLE_PLAYING(v) || PLAIN_PLAYING(v) || STREAM_PLAYING(v)) {
        P_A( args,sizeof(args),NULL,0,format, ap);

        int frames = args[2];
        if(frames < 0)
            frames = 0;
        else if(frames > 999)
            frames = 999;

        veejay_hold_frame(v, 0, frames);
    } else {
        p_invalid_mode();
    }
}

void vj_event_play_speed_kb(void *ptr, const char format[], va_list ap)
{
    int args[2];
    veejay_t *v = (veejay_t*) ptr;
    vj_event_sync_start_cancel(v);

    if(STREAM_PLAYING(v))
    {
        P_A(args,sizeof(args),NULL,0,format,ap);
        if(!vj_event_stream_buffer_require(v))
            return;
        int speed = abs(args[0]);
        if(atomic_load_int(&v->settings->current_playback_speed) < 0)
            speed = -speed;
        vj_tag_buffer_set_speed(v->uc->sample_id, speed);
        veejay_set_speed(v, speed, 0);
        vj_event_stream_buffer_update_range(v);
        speed = atomic_load_int(&v->settings->current_playback_speed);
        vj_event_audio_beat_user_transport_override(v, speed);
        veejay_msg(VEEJAY_MSG_INFO, "Buffered stream is playing at speed %d", speed);
        return;
    }

    if(!STREAM_PLAYING(v))
    {
        P_A(args,sizeof(args),NULL,0,format,ap);
    
        int speed = abs(args[0]);
        if(atomic_load_int(&v->settings->current_playback_speed) < 0)
            veejay_set_speed( v, -1 * speed,0 );
        else
            veejay_set_speed(v, speed,0 );
        speed = atomic_load_int(&v->settings->current_playback_speed);
        vj_event_audio_beat_user_transport_override(v, speed);
        veejay_msg(VEEJAY_MSG_INFO, "Video is playing at speed %d now (%s)",
            speed, speed == 0 ? "paused" : speed < 0 ? "reverse" : "forward" );
    }
    else
    {
        p_invalid_mode();
    }
}



void vj_event_play_slow(void *ptr, const char format[],va_list ap)
{
    int args[1];
    veejay_t *v = (veejay_t*)ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);
    
    if(STREAM_PLAYING(v))
    {
        if(!vj_event_stream_buffer_require(v))
            return;
        if(args[0] <= 0)
            args[0] = 1;
        vj_tag_buffer_set_slow(v->uc->sample_id, args[0]);
        if(veejay_set_framedup(v, args[0]) > 0)
            veejay_msg(VEEJAY_MSG_INFO,"Buffered stream frames will be repeated %d times", args[0]);
        return;
    }

    if(PLAIN_PLAYING(v) || SAMPLE_PLAYING(v))
    {
        if(args[0] <= 0 )
            args[0] = 1;

        if(veejay_set_framedup(v, args[0]))
        {
            veejay_msg(VEEJAY_MSG_INFO,"A/V frames will be repeated %d times ",args[0]);
        }
        else
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to set frame repeat of %d", args[0]);
        }
    }
    else
    {
        p_invalid_mode();
    }
    
}


void vj_event_set_frame(void *ptr, const char format[], va_list ap)
{
    int args[1];
    veejay_t *v = (veejay_t*) ptr;
    vj_event_sync_start_cancel(v);

    if(STREAM_PLAYING(v))
    {
        P_A(args,sizeof(args),NULL,0,format,ap);
        if(!vj_event_stream_buffer_require(v))
            return;
        if(args[0] == -1)
            args[0] = vj_tag_get_buffer_duration(v->uc->sample_id) - 1;
        vj_tag_buffer_goto(v->uc->sample_id, args[0]);
        vj_event_stream_buffer_update_range(v);
        veejay_set_frame(v, args[0]);
        veejay_msg(VEEJAY_MSG_INFO, "Buffered stream goto frame %d", args[0]);
        return;
    }

    if(!STREAM_PLAYING(v))
    {
        P_A(args,sizeof(args),NULL,0,format,ap);
        if(args[0] == -1 )
            args[0] = v->current_edit_list->total_frames;
        veejay_set_frame(v, args[0]);
#ifdef HAVE_JACK
        vj_event_sample_audio_sync_seek_rearm_current(v, args[0], "set-frame");
#endif
    }
    else
    {
        p_invalid_mode();
    }
}

void vj_event_set_frame_percentage(void *ptr, const char format[], va_list ap)
{
    int args[1];
    veejay_t *v = (veejay_t*) ptr;
    vj_event_sync_start_cancel(v);

    P_A(args,sizeof(args),NULL,0,format,ap);

    int pct = args[0];
    if(pct < 0)
        pct = 0;
    else if(pct > 100)
        pct = 100;

    if(STREAM_PLAYING(v))
    {
        if(!vj_event_stream_buffer_require(v))
            return;
        int duration = vj_tag_get_buffer_duration(v->uc->sample_id);
        if(duration < 1)
            duration = 1;
        int frame = (int)(((float)(duration - 1) * ((float)pct * 0.01f)) + 0.5f);
        vj_tag_buffer_goto(v->uc->sample_id, frame);
        vj_event_stream_buffer_update_range(v);
        veejay_set_frame(v, frame);
        return;
    }

    
    float p = ((float)pct) * 0.01f;

    if(SAMPLE_PLAYING(v))
    {
        int start = sample_get_startFrame(v->uc->sample_id);
        int end   = sample_get_endFrame(v->uc->sample_id);

        if(start < 0 || end < start)
            return;

        int frame = start + (int)(((float)(end - start) * p) + 0.5f);
        veejay_set_frame(v, frame);
#ifdef HAVE_JACK
        vj_event_sample_audio_sync_seek_rearm_current(v, frame, "set-frame-percent");
#endif
        return;
    }

    if(PLAIN_PLAYING(v))
    {
        int end = (v->current_edit_list ? v->current_edit_list->total_frames : 0);
        int frame = (int)(((float)end * p) + 0.5f);
        veejay_set_frame(v, frame);
        return;
    }

    p_invalid_mode();
}


void    vj_event_projection_dec( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(!v->composite) {
        veejay_msg(0,"No viewport active");
        return;
    }

    if(!viewport_mesh_nudge_selected(composite_get_vp(v->composite),
                                      args[0], args[1]))
        veejay_msg(VEEJAY_MSG_WARNING, "Unable to move selected viewport mesh point");
}

void    vj_event_projection_inc( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(!v->composite) {
        veejay_msg(0,"No viewport active");
        return;
    }

    if(!viewport_mesh_nudge_selected(composite_get_vp(v->composite),
                                      args[0], args[1]))
        veejay_msg(VEEJAY_MSG_WARNING, "Unable to move selected viewport mesh point");
}

void vj_event_inc_frame(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    if (STREAM_PLAYING(v))
    {
        if(!vj_event_stream_buffer_require(v))
            return;
        vj_tag_buffer_skip(v->uc->sample_id, args[0]);
        vj_event_stream_buffer_update_range(v);
        veejay_set_frame(v, vj_tag_get_buffer_position(v->uc->sample_id));
        return;
    }

    if (!STREAM_PLAYING(v))
    {
        veejay_increase_frame(v, args[0]);
#ifdef HAVE_JACK
        if(SAMPLE_PLAYING(v))
            vj_event_sample_audio_sync_seek_rearm_current(v, atomic_load_long_long(&v->settings->current_frame_num), "skip-frame");
#endif
    }
    else
    {
        p_invalid_mode();
    }
}

void vj_event_dec_frame(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;
    int args[1];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    if (STREAM_PLAYING(v))
    {
        if(!vj_event_stream_buffer_require(v))
            return;
        vj_tag_buffer_skip(v->uc->sample_id, -args[0]);
        vj_event_stream_buffer_update_range(v);
        veejay_set_frame(v, vj_tag_get_buffer_position(v->uc->sample_id));
        return;
    }

    if (!STREAM_PLAYING(v))
    {
        veejay_increase_frame(v, -args[0]);
#ifdef HAVE_JACK
        if(SAMPLE_PLAYING(v))
            vj_event_sample_audio_sync_seek_rearm_current(v, atomic_load_long_long(&v->settings->current_frame_num), "skip-frame");
#endif
    }
    else
    {
        p_invalid_mode();
    }
}

void vj_event_prev_second(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;  
    int args[1];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    if (STREAM_PLAYING(v))
    {
        if(!vj_event_stream_buffer_require(v))
            return;
        int fps = (v && v->current_edit_list) ? v->current_edit_list->video_fps : 25;
        int frames = args[0] * fps;
        vj_tag_buffer_skip(v->uc->sample_id, -frames);
        vj_event_stream_buffer_update_range(v);
        veejay_set_frame(v, vj_tag_get_buffer_position(v->uc->sample_id));
        return;
    }

    if (!STREAM_PLAYING(v))
    {
        video_playback_setup *s = v->settings;

        long long cur_frame = atomic_load_long_long(&s->current_frame_num);

        long long new_frame = cur_frame - (long long)(args[0] * v->current_edit_list->video_fps);

        veejay_set_frame(v, new_frame);
#ifdef HAVE_JACK
        vj_event_sample_audio_sync_seek_rearm_current(v, new_frame, "skip-second");
#endif
    }
    else
    {
        p_invalid_mode();
    }
}

void vj_event_next_second(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;
    int args[1];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    if (STREAM_PLAYING(v))
    {
        if(!vj_event_stream_buffer_require(v))
            return;
        int fps = (v && v->current_edit_list) ? v->current_edit_list->video_fps : 25;
        int frames = args[0] * fps;
        vj_tag_buffer_skip(v->uc->sample_id, frames);
        vj_event_stream_buffer_update_range(v);
        veejay_set_frame(v, vj_tag_get_buffer_position(v->uc->sample_id));
        return;
    }

    if (!STREAM_PLAYING(v))
    {
        video_playback_setup *s = v->settings;

        long long cur_frame = atomic_load_long_long(&s->current_frame_num);

        long long new_frame = cur_frame + (long long)(args[0] * v->current_edit_list->video_fps);

        veejay_set_frame(v, new_frame);
#ifdef HAVE_JACK
        vj_event_sample_audio_sync_seek_rearm_current(v, new_frame, "skip-second");
#endif
    }
    else
    {
        p_invalid_mode();
    }
}

void vj_event_sample_start(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;
    video_playback_setup *s = v->settings;

    if (SAMPLE_PLAYING(v) || PLAIN_PLAYING(v)) 
    {
        v->uc->sample_start = atomic_load_long_long(&s->current_frame_num);

        veejay_msg(VEEJAY_MSG_INFO, "Change sample starting position to %lld", 
                   v->uc->sample_start);
    }   
    else
    {
        p_invalid_mode();
    }
}

void vj_event_sample_end(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;
    video_playback_setup *s = v->settings;

    if(PLAIN_PLAYING(v) || SAMPLE_PLAYING(v))
    {
        v->uc->sample_end = atomic_load_long_long(&s->current_frame_num);

        if(v->uc->sample_end < v->uc->sample_start)
        {
            long se = v->uc->sample_end;
            v->uc->sample_end = v->uc->sample_start;
            v->uc->sample_start = se;
            veejay_msg(VEEJAY_MSG_WARNING, "Swapped starting and ending positions: %ld - %ld, please set a new starting position", v->uc->sample_start, v->uc->sample_end);
        }

        if(v->uc->sample_end > v->uc->sample_start)
        {
            long vstart = v->uc->sample_start;
            long vend = v->uc->sample_end;

            if(atomic_load_int(&v->settings->current_playback_speed) < 0)
            {
                long tmp = vend;
                vend = vstart;
                vstart = tmp;
            }

            if(vstart < 0)
                vstart = 0;
            if(vend > v->current_edit_list->total_frames)
                vend = v->current_edit_list->total_frames;

            editlist *E = v->edit_list;
            if(SAMPLE_PLAYING(v))
                E = v->current_edit_list;
            editlist *el = veejay_edit_copy_to_new(v, E, vstart, vend);
            if(!el)
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Unable to clone current editlist");
                return;
            }

            long start = 0;
            long end = el->total_frames;

            sample_info *skel = sample_skeleton_new(start, end);
            if(!skel)
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Unable to create a new sample");
                return;
            }

            v->uc->sample_start = v->uc->sample_end;

            skel->edit_list = el;

            if(sample_store(skel,0) == 0)
            {
                veejay_msg(VEEJAY_MSG_INFO, "Created new Sample %d\t [%ld] | %ld-%ld | [%ld]",
                    skel->sample_id,
                    0,
                    start,
                    end,
                    el->total_frames);
            }
            else
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Unable to create a new sample");
            }
        }
    }
    else
    {
        p_invalid_mode();
    }
}

 
void vj_event_goto_end(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    vj_event_sync_start_cancel(v);
    if(STREAM_PLAYING(v))
    {
        if(!vj_event_stream_buffer_require(v))
            return;
        int last = vj_tag_get_buffer_duration(v->uc->sample_id) - 1;
        if(last < 0)
            last = 0;
        vj_tag_buffer_goto(v->uc->sample_id, last);
        vj_event_stream_buffer_update_range(v);
        veejay_set_frame(v, last);
        veejay_msg(VEEJAY_MSG_INFO, "Buffered stream goto newest frame");
        return;
    } 
    if(SAMPLE_PLAYING(v))
    {   
        long target_frame = sample_get_endFrame(v->uc->sample_id);
        veejay_set_frame(v, target_frame);
#ifdef HAVE_JACK
        vj_event_sample_audio_sync_seek_rearm_current(v, target_frame, "goto-end");
#endif
        veejay_msg(VEEJAY_MSG_INFO, "Goto sample's endings position");
    }
    if(PLAIN_PLAYING(v)) 
    {
        veejay_set_frame(v,v->current_edit_list->total_frames);
        veejay_msg(VEEJAY_MSG_INFO, "Goto frame %ld of edit decision list",
                v->edit_list->total_frames);
    }
}

static void vj_event_goto_start_now(veejay_t *v)
{
    if(STREAM_PLAYING(v))
    {
        if(!vj_event_stream_buffer_require(v))
            return;
        vj_tag_buffer_goto(v->uc->sample_id, 0);
        vj_event_stream_buffer_update_range(v);
        veejay_set_frame(v, 0);
        veejay_msg(VEEJAY_MSG_INFO, "Buffered stream goto oldest frame");
        return;
    }
    if(SAMPLE_PLAYING(v))
    {
        long target_frame = sample_get_startFrame(v->uc->sample_id);
        veejay_set_frame(v, target_frame);
#ifdef HAVE_JACK
        vj_event_sample_audio_sync_seek_rearm_current(v, target_frame, "goto-start");
#endif
        veejay_msg(VEEJAY_MSG_INFO, "Goto sample's starting position");
    }
    if(PLAIN_PLAYING(v))
    {
        veejay_set_frame(v, 0);
        veejay_msg(VEEJAY_MSG_INFO, "Goto first frame of edit decision list");
    }
}

void vj_event_goto_start(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    (void)format;
    (void)ap;
    vj_event_sync_start_cancel(v);
    vj_event_goto_start_now(v);
}

static int vj_event_multitrack_effect_id(const char *name, int min_params)
{
    if(!name)
        return -1;

    for(int effect_id = 1; effect_id < 4096; effect_id++) {
        const char *description;

        if(!vje_is_valid(effect_id) ||
           vje_get_num_params(effect_id) < min_params)
            continue;

        description = vje_get_description(effect_id);
        if(description && strcmp(description, name) == 0)
            return effect_id;
    }

    return -1;
}

static int vj_event_multitrack_opacity_effect_id(void)
{
    static int opacity_effect_id = -1;

    if(opacity_effect_id > 0 && vje_is_valid(opacity_effect_id))
        return opacity_effect_id;

    opacity_effect_id = vj_event_multitrack_effect_id("Normal Overlay", 1);
    return opacity_effect_id;
}

static int vj_event_multitrack_shape_effect_id(void)
{
    static int shape_effect_id = -1;

    if(shape_effect_id > 0 && vje_is_valid(shape_effect_id))
        return shape_effect_id;

    shape_effect_id = vj_event_multitrack_effect_id("Shape Wipe", 4);
    return shape_effect_id;
}

static sample_eff_chain *vj_event_multitrack_layer_entry(veejay_t *v,
                                                          int layer)
{
    if(!v || !v->multitrack_chain || layer < 0 || layer > 1)
        return NULL;
    return v->multitrack_chain->fx_chain[layer];
}

static int vj_event_multitrack_configure_effect_layer(veejay_t *v,
                                                       int layer,
                                                       int stream_id,
                                                       int effect_id,
                                                       const int *args,
                                                       int n_args,
                                                       int enabled,
                                                       int opacity_state)
{
    sample_eff_chain *entry = vj_event_multitrack_layer_entry(v, layer);
    int num_params;

    if(!entry || effect_id <= 0 || !vje_is_valid(effect_id))
        return 0;

    if(entry->effect_id != effect_id) {
        if(entry->fx_instance)
            vjert_del_fx(entry, 0, layer, 0);
        entry->effect_id = effect_id;
    }

    num_params = vje_get_num_params(effect_id);
    if(num_params > SAMPLE_MAX_PARAMETERS)
        num_params = SAMPLE_MAX_PARAMETERS;
    for(int i = 0; i < num_params; i++)
        entry->arg[i] = vje_get_param_default(effect_id, i);
    if(args) {
        if(n_args > num_params)
            n_args = num_params;
        for(int i = 0; i < n_args; i++)
            entry->arg[i] = args[i];
    }

    entry->beat_param_mask = 0;
    entry->kf_status = 0;
    entry->kf_type = 0;
    entry->e_flag = enabled ? 1 : 0;

    if(enabled) {
        entry->source_type = VJ_TAG_TYPE_NET;
        entry->channel = stream_id;
    }
    else {
        entry->source_type = VJ_TAG_TYPE_NONE;
        entry->channel = 0;
    }

    opacity_state = opacity_state < 0 ? 0 :
                    (opacity_state > 255 ? 255 : opacity_state);
    if(layer == 0) {
        atomic_store_int(&v->settings->multitrack_layer0_stream_id,
                         enabled ? stream_id : 0);
        atomic_store_int(&v->settings->multitrack_layer0_opacity,
                         opacity_state);
    }
    else {
        atomic_store_int(&v->settings->multitrack_layer1_stream_id,
                         enabled ? stream_id : 0);
        atomic_store_int(&v->settings->multitrack_layer1_opacity,
                         opacity_state);
    }

    return 1;
}

static int vj_event_multitrack_configure_opacity_layer(veejay_t *v,
                                                        int layer,
                                                        int stream_id,
                                                        int opacity,
                                                        int enabled,
                                                        int opacity_effect_id)
{
    int args[1] = { opacity };

    return vj_event_multitrack_configure_effect_layer(v,
                                                       layer,
                                                       stream_id,
                                                       opacity_effect_id,
                                                       args,
                                                       1,
                                                       enabled,
                                                       opacity);
}

static int vj_event_multitrack_configure_shape_layer(veejay_t *v,
                                                      int layer,
                                                      int stream_id,
                                                      int shape,
                                                      int threshold,
                                                      int direction,
                                                      int shape_effect_id)
{
    int args[8] = {
        shape,
        threshold,
        direction ? 1 : 0,
        0,
        0,
        0,
        0,
        0
    };

    return vj_event_multitrack_configure_effect_layer(v,
                                                       layer,
                                                       stream_id,
                                                       shape_effect_id,
                                                       args,
                                                       8,
                                                       1,
                                                       255);
}

static void vj_event_multitrack_finish_cut(veejay_t *v,
                                           int target_stream_id,
                                           int target_layer,
                                           int previous_stream_id,
                                           int opacity_effect_id)
{
    video_playback_setup *settings = v->settings;

    if(target_layer == 0) {
        vj_event_multitrack_configure_opacity_layer(v, 0,
                                                    target_stream_id,
                                                    255, 1,
                                                    opacity_effect_id);
        vj_event_multitrack_configure_opacity_layer(v, 1,
                                                    0, 0, 0,
                                                    opacity_effect_id);
        v->multitrack_chain->enabled = 1;
    }
    else if(target_layer == 1) {
        vj_event_multitrack_configure_opacity_layer(v, 0,
                                                    0, 0, 0,
                                                    opacity_effect_id);
        vj_event_multitrack_configure_opacity_layer(v, 1,
                                                    target_stream_id,
                                                    255, 1,
                                                    opacity_effect_id);
        v->multitrack_chain->enabled = 1;
    }
    else {
        vj_event_multitrack_configure_opacity_layer(v, 0,
                                                    0, 0, 0,
                                                    opacity_effect_id);
        vj_event_multitrack_configure_opacity_layer(v, 1,
                                                    0, 0, 0,
                                                    opacity_effect_id);
        v->multitrack_chain->enabled = 0;
        target_stream_id = 0;
        target_layer = -1;
    }

    atomic_store_int(&settings->multitrack_transition_active, 0);
    atomic_store_int(&settings->multitrack_transition_elapsed, 0);
    atomic_store_int(&settings->multitrack_transition_progress, 255);
    atomic_store_int(&settings->multitrack_transition_layer, -1);
    atomic_store_int(&settings->multitrack_transition_target_layer, -1);
    atomic_store_int(&settings->multitrack_program_stream_id,
                     target_stream_id);
    atomic_store_int(&settings->multitrack_program_layer, target_layer);
    if(previous_stream_id > 0 && !vj_tag_exists(previous_stream_id))
        previous_stream_id = 0;
    atomic_store_int(&settings->multitrack_preview_stream_id,
                     previous_stream_id);
    atomic_store_int(&settings->multitrack_transition_target_stream_id,
                     target_stream_id);
}

void vj_event_multitrack_transition_take(void *ptr,
                                         const char format[],
                                         va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;
    video_playback_setup *settings;
    int args[4] = { 0, 0, VJ_MULTITRACK_TRANSITION_DISSOLVE, 0 };
    int target_stream_id;
    int duration;
    int method;
    int shape;
    int opacity_effect_id;
    int shape_effect_id = -1;
    int transition_effect_id;
    int program_stream_id;
    int program_layer;
    int target_layer = -1;
    int transition_layer = -1;
    int transition_direction = 1;
    int start_value = 0;
    int target_value = 0;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!v || !v->settings || !v->multitrack_chain)
        return;

    settings = v->settings;
    target_stream_id = args[0];
    duration = args[1];
    method = args[2];
    shape = args[3];

    if(method != VJ_MULTITRACK_TRANSITION_SHAPE_WIPE)
        method = VJ_MULTITRACK_TRANSITION_DISSOLVE;
    if(target_stream_id < 0)
        target_stream_id = 0;
    if(target_stream_id > 0) {
        if(!vj_tag_exists(target_stream_id) ||
           vj_tag_get_type(target_stream_id) != VJ_TAG_TYPE_NET) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Cannot take target source: stream %d is not a unicast network source",
                       target_stream_id);
            return;
        }
    }

    if(atomic_load_int(&settings->multitrack_transition_active)) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Cannot start another A/B transition while one is active");
        return;
    }

    opacity_effect_id = vj_event_multitrack_opacity_effect_id();
    if(opacity_effect_id <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Cannot transition: the Normal Overlay effect is unavailable");
        return;
    }

    if(method == VJ_MULTITRACK_TRANSITION_SHAPE_WIPE) {
        int max_shape;

        shape_effect_id = vj_event_multitrack_shape_effect_id();
        if(shape_effect_id <= 0) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Cannot transition: the Shape Wipe effect is unavailable");
            return;
        }

        max_shape = (int)vje_get_param_max_limit(shape_effect_id, 0);
        if(max_shape < 0) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Cannot transition: no Shape Wipe masks are available");
            return;
        }
        if(shape < 0)
            shape = vj_event_random_inclusive(max_shape);
        else if(shape > max_shape)
            shape = max_shape;
    }
    else {
        shape = 0;
    }

    duration = duration < 0 ? 0 : (duration > 36000 ? 36000 : duration);
    program_stream_id = atomic_load_int(&settings->multitrack_program_stream_id);
    program_layer = atomic_load_int(&settings->multitrack_program_layer);
    if(program_layer < -1 || program_layer > 1) {
        program_layer = -1;
        program_stream_id = 0;
    }

    if(target_stream_id == program_stream_id)
        return;

    atomic_store_int(&settings->multitrack_opacity_effect_id,
                     opacity_effect_id);
    atomic_store_int(&settings->multitrack_transition_method, method);
    atomic_store_int(&settings->multitrack_transition_shape, shape);

    if(duration <= 1) {
        if(target_stream_id <= 0)
            target_layer = -1;
        else if(program_layer == 0)
            target_layer = 1;
        else
            target_layer = 0;

        vj_event_multitrack_finish_cut(v,
                                       target_stream_id,
                                       target_layer,
                                       program_stream_id,
                                       opacity_effect_id);
        v->uc->chain_changed = 1;
        veejay_msg(VEEJAY_MSG_INFO,
                   "Cut on-air output from %s to %s",
                   program_stream_id > 0 ? "unicast source" : "master",
                   target_stream_id > 0 ? "unicast source" : "master");
        return;
    }

    transition_effect_id = method == VJ_MULTITRACK_TRANSITION_SHAPE_WIPE ?
                           shape_effect_id : opacity_effect_id;

    if(program_layer < 0) {
        if(target_stream_id <= 0)
            return;
        target_layer = 0;
        transition_layer = 0;
        transition_direction = 1;
        vj_event_multitrack_configure_opacity_layer(v, 1,
                                                    0, 0, 0,
                                                    opacity_effect_id);
        if(method == VJ_MULTITRACK_TRANSITION_SHAPE_WIPE) {
            start_value = 0;
            target_value = 256;
            if(!vj_event_multitrack_configure_shape_layer(v, 0,
                                                          target_stream_id,
                                                          shape,
                                                          start_value,
                                                          transition_direction,
                                                          shape_effect_id))
                return;
        }
        else {
            start_value = 0;
            target_value = 255;
            if(!vj_event_multitrack_configure_opacity_layer(v, 0,
                                                            target_stream_id,
                                                            start_value, 1,
                                                            opacity_effect_id))
                return;
        }
    }
    else if(program_layer == 0) {
        if(target_stream_id <= 0) {
            target_layer = -1;
            transition_layer = 0;
            transition_direction = 0;
            vj_event_multitrack_configure_opacity_layer(v, 1,
                                                        0, 0, 0,
                                                        opacity_effect_id);
            if(method == VJ_MULTITRACK_TRANSITION_SHAPE_WIPE) {
                start_value = 0;
                target_value = 256;
                if(!vj_event_multitrack_configure_shape_layer(v, 0,
                                                              program_stream_id,
                                                              shape,
                                                              start_value,
                                                              transition_direction,
                                                              shape_effect_id))
                    return;
            }
            else {
                start_value = atomic_load_int(
                    &settings->multitrack_layer0_opacity);
                target_value = 0;
                if(!vj_event_multitrack_configure_opacity_layer(v, 0,
                                                                program_stream_id,
                                                                start_value, 1,
                                                                opacity_effect_id))
                    return;
            }
        }
        else {
            target_layer = 1;
            transition_layer = 1;
            transition_direction = 1;
            if(method == VJ_MULTITRACK_TRANSITION_SHAPE_WIPE) {
                start_value = 0;
                target_value = 256;
                if(!vj_event_multitrack_configure_shape_layer(v, 1,
                                                              target_stream_id,
                                                              shape,
                                                              start_value,
                                                              transition_direction,
                                                              shape_effect_id))
                    return;
            }
            else {
                start_value = 0;
                target_value = 255;
                if(!vj_event_multitrack_configure_opacity_layer(v, 1,
                                                                target_stream_id,
                                                                start_value, 1,
                                                                opacity_effect_id))
                    return;
            }
        }
    }
    else {
        if(target_stream_id <= 0) {
            target_layer = -1;
            transition_layer = 1;
            transition_direction = 0;
            vj_event_multitrack_configure_opacity_layer(v, 0,
                                                        0, 0, 0,
                                                        opacity_effect_id);
            if(method == VJ_MULTITRACK_TRANSITION_SHAPE_WIPE) {
                start_value = 0;
                target_value = 256;
                if(!vj_event_multitrack_configure_shape_layer(v, 1,
                                                              program_stream_id,
                                                              shape,
                                                              start_value,
                                                              transition_direction,
                                                              shape_effect_id))
                    return;
            }
            else {
                start_value = atomic_load_int(
                    &settings->multitrack_layer1_opacity);
                target_value = 0;
                if(!vj_event_multitrack_configure_opacity_layer(v, 1,
                                                                program_stream_id,
                                                                start_value, 1,
                                                                opacity_effect_id))
                    return;
            }
        }
        else {
            target_layer = 0;
            transition_layer = 1;
            transition_direction = 0;
            if(!vj_event_multitrack_configure_opacity_layer(v, 0,
                                                            target_stream_id,
                                                            255, 1,
                                                            opacity_effect_id))
                return;
            if(method == VJ_MULTITRACK_TRANSITION_SHAPE_WIPE) {
                start_value = 0;
                target_value = 256;
                if(!vj_event_multitrack_configure_shape_layer(v, 1,
                                                              program_stream_id,
                                                              shape,
                                                              start_value,
                                                              transition_direction,
                                                              shape_effect_id))
                    return;
            }
            else {
                start_value = atomic_load_int(
                    &settings->multitrack_layer1_opacity);
                target_value = 0;
                if(!vj_event_multitrack_configure_opacity_layer(v, 1,
                                                                program_stream_id,
                                                                start_value, 1,
                                                                opacity_effect_id))
                    return;
            }
        }
    }

    v->multitrack_chain->enabled = 1;
    atomic_store_int(&settings->multitrack_transition_effect_id,
                     transition_effect_id);
    atomic_store_int(&settings->multitrack_transition_direction,
                     transition_direction);
    atomic_store_int(&settings->multitrack_transition_duration, duration);
    atomic_store_int(&settings->multitrack_transition_elapsed, 0);
    atomic_store_int(&settings->multitrack_transition_start_opacity,
                     start_value);
    atomic_store_int(&settings->multitrack_transition_target_opacity,
                     target_value);
    atomic_store_int(&settings->multitrack_transition_progress, 0);
    atomic_store_int(&settings->multitrack_transition_layer,
                     transition_layer);
    atomic_store_int(&settings->multitrack_transition_target_layer,
                     target_layer);
    atomic_store_int(&settings->multitrack_transition_from_stream_id,
                     program_stream_id);
    atomic_store_int(&settings->multitrack_transition_target_stream_id,
                     target_stream_id);
    atomic_store_int(&settings->multitrack_preview_stream_id,
                     target_stream_id);
    atomic_store_int(&settings->multitrack_transition_active, 1);

    v->uc->chain_changed = 1;
    veejay_msg(VEEJAY_MSG_INFO,
               "Transitioning on-air output from %s to %s using %s%s",
               program_stream_id > 0 ? "unicast source" : "master",
               target_stream_id > 0 ? "unicast source" : "master",
               method == VJ_MULTITRACK_TRANSITION_SHAPE_WIPE ?
                   "Shape Wipe" : "Dissolve",
               method == VJ_MULTITRACK_TRANSITION_SHAPE_WIPE ?
                   " mask" : "");
}

void vj_event_play_sync_adjust(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;
    int args[1];
    int adjustment;

    P_A(args, sizeof(args), NULL, 0, format, ap);
    if(!v || !v->settings)
        return;

    adjustment = args[0];
    if(adjustment < -4)
        adjustment = -4;
    else if(adjustment > 4)
        adjustment = 4;

    atomic_store_int(&v->settings->sync_adjust_frames, adjustment);
}

void vj_event_play_sync_start(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    video_playback_setup *settings;
    int args[2];
    long long target_us;
    struct timespec now;
    long long now_us;

    if(!v || !v->settings)
        return;

    P_A(args, sizeof(args), NULL, 0, format, ap);
    if(args[0] <= 0 || args[1] < 0 || args[1] >= 1000000) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Invalid synchronized start timestamp %d.%06d",
                   args[0],
                   args[1]);
        return;
    }

    settings = v->settings;
    target_us = ((long long)args[0] * 1000000LL) + args[1];
    clock_gettime(CLOCK_REALTIME, &now);
    now_us = ((long long)now.tv_sec * 1000000LL) +
             ((long long)now.tv_nsec / 1000LL);

    if(target_us <= now_us)
        target_us = now_us + 1000LL;

    settings->previous_playback_speed = 1;
    veejay_set_speed(v, 0, 0);
    vj_event_goto_start_now(v);

    atomic_store_long_long(&settings->sync_start_realtime_us, target_us);
    atomic_store_int(&settings->sync_start_speed, 1);
    atomic_store_int(&settings->sync_start_armed, 1);

    veejay_msg(VEEJAY_MSG_INFO,
               "Synchronized playback start armed for %d.%06d",
               args[0],
               args[1]);
}

void    vj_event_sample_rand_start( void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    video_playback_setup *settings = v->settings;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    settings->randplayer.timer =
        (args[0] == RANDTIMER_FRAME) ? RANDTIMER_FRAME : RANDTIMER_LENGTH;
    settings->randplayer.next_id = 0;
    settings->randplayer.next_mode = VJ_PLAYBACK_MODE_SAMPLE;
    settings->randplayer.min_delay = 0;
    settings->randplayer.max_delay = 0;
    settings->randplayer.mode = RANDMODE_SAMPLE;

    vj_perform_randomize(v);

    if(settings->randplayer.mode == RANDMODE_SAMPLE) {
        veejay_msg(VEEJAY_MSG_INFO, "Started sample randomizer, %s",
                (settings->randplayer.timer == RANDTIMER_FRAME ?
                 "freestyling" : "playing full length of gambled samples"));
    }
}

void    vj_event_sample_rand_stop( void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    video_playback_setup *settings = v->settings;

    if(settings->randplayer.mode != RANDMODE_INACTIVE)
        veejay_msg(VEEJAY_MSG_INFO, "Stopped sample randomizer");
    else
        veejay_msg(VEEJAY_MSG_ERROR, "Sample randomizer not started");

    settings->randplayer.mode = RANDMODE_INACTIVE;
    settings->randplayer.next_id = 0;
    settings->randplayer.next_mode = VJ_PLAYBACK_MODE_SAMPLE;
    settings->randplayer.min_delay = 0;
    settings->randplayer.max_delay = 0;
}

void vj_event_sample_set_rand_loop(void *ptr, const char format[], va_list ap)
{
    int args[2];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    SAMPLE_DEFAULTS(args[0]);

    if(v->seq && v->seq->active && sample_exists(args[0])) {
        sample_set_loop_stats(args[0], 0);
        sample_set_loops(args[0], -1);
    }

    if( args[1] == -1 )
    {
        if( sample_exists(args[0]) )
        {
            int cur_loop = sample_get_looptype(args[0]);
            if( cur_loop == 4 ) {
                sample_set_looptype(args[0],3 );
            }
            else {
                sample_set_looptype(args[0],4 );
            }
            cur_loop = sample_get_looptype(args[0]);

            veejay_msg(VEEJAY_MSG_INFO,"Sample %d loop type is now %s", args[0], (cur_loop == 3 ? "Random" : "Play once and keep playing last frame" ) );
        }
        else
        {   
            p_no_sample(args[0]);
        }

    }
}

void vj_event_sample_set_loop_type(void *ptr, const char format[], va_list ap)
{
    int args[2];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    SAMPLE_DEFAULTS(args[0]);

    if(!sample_exists(args[0])) {
        p_no_sample(args[0]);
        return;
    }

    if(v->seq && v->seq->active) {
        sample_set_loop_stats(args[0], 0);
        sample_set_loops(args[0], -1);
        if(args[1] == 0)
            args[1] = 4;
    }

    if(args[1] == -1) {
        int lp = sample_get_looptype(args[0]);
        if( lp == 1 && args[1] == -1 )
            lp = 2;
        else if ( lp >= 2 && args[1] == -1 )
            lp = 1;

        sample_set_looptype( args[0], lp );

        veejay_msg(VEEJAY_MSG_INFO, "Sample %d loop type is now %s",args[0],
                    ( lp==1 ? "Normal Looping" : lp==2 ? "Pingpong Looping" : "No Looping" ) );

    }
    else if(args[1] >= 0 && args[1] <= 4)
    {
        int lp = sample_set_looptype( args[0] , args[1]);
        lp = sample_get_looptype(args[0]);
        switch(lp)
        {
            case 0: veejay_msg(VEEJAY_MSG_INFO, "Play once");break;
            case 1: veejay_msg(VEEJAY_MSG_INFO, "Normal looping");break;
            case 2: veejay_msg(VEEJAY_MSG_INFO, "Pingpong looping");break;
            case 3: veejay_msg(VEEJAY_MSG_INFO, "Random frame");break;
            case 4: veejay_msg(VEEJAY_MSG_INFO, "Play once (no pause)");break;
        }
    }
}

void vj_event_sample_set_slow_mode(void *ptr, const char format[], va_list ap)
{
    int args[2] = { 0, 0 };
    veejay_t *v = (veejay_t*) ptr;
    static const char *names[] = { "Blend", "Hold", "Motion" };
    P_A(args,sizeof(args),NULL,0,format,ap);

    SAMPLE_DEFAULTS(args[0]);

    if(!sample_exists(args[0])) {
        p_no_sample(args[0]);
        return;
    }

    if(sample_set_slow_mode(args[0], args[1]) != 1) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Slow motion mode must be 0 (blend), 1 (hold) or 2 (motion)");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO, "Sample %d slow motion mode is now %s",
               args[0], names[args[1]]);
}

void    vj_event_sample_set_position( void *ptr, const char format[], va_list ap )
{
    int args[3];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0, format, ap);

    SAMPLE_DEFAULTS(args[0]);

    if(!sample_exists(args[0]))
    {
        p_no_sample(args[0]);
        return;
    }

    int entry = args[1];
    if( entry == -1 )
        entry = sample_get_selected_entry(args[0]);

    if(entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid FX chain entry %d for sample %d", entry, args[0]);
        return;
    }

    int src = sample_get_chain_source(args[0], entry);
    if(src != VJ_TAG_TYPE_NONE)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
            "FX entry %d of sample %d does not use a sample source", entry, args[0]);
        return;
    }

    int cha = sample_get_chain_channel( args[0], entry );
    if(!sample_exists(cha))
    {
        p_no_sample(cha);
        return;
    }

    int pos = sample_get_resume( cha );
    if(pos < 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot read frame position of sample %d", cha);
        return;
    }

    pos += args[2];

    if(sample_set_resume( cha, pos ) <= 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to change frame position of sample %d", cha);
        return;
    }

    pos = sample_get_resume(cha);

    veejay_msg(VEEJAY_MSG_INFO, "Changed frame position to %d for sample %d on FX entry %d (only)", pos,cha,entry );
}


void    vj_event_sample_skip_frame(void *ptr, const char format[], va_list ap)
{
    int args[2];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0,format, ap);

    SAMPLE_DEFAULTS(args[0]);

    if(!sample_exists(args[0]))
    {
        p_no_sample(args[0]);
        return;
    }

    int job = sample_highest();
    int i   = 1;
    int k   = 0;
    for( i = 1; i <= job; i ++ ) {
        sample_info *si = sample_get( i );
        if(!si)
          continue;

        //@ find the mixing ID in all effect chains , frame offset is FX chain attribute
        for( k = 0; k < SAMPLE_MAX_EFFECTS; k ++ ) {
            if( si->effect_chain[k]->effect_id > 0 && // active
                    si->effect_chain[k]->source_type == 0 &&     // sample (=0)
                si->effect_chain[k]->channel == args[0] ) { // ID
                //@ vars needed for range check
                int channel = si->effect_chain[k]->channel;
                int start = sample_get_startFrame(channel);
                int end   = sample_get_endFrame(channel);

                if(start < 0 || end < start)
                    continue;

                //@ skip frame = increment current with offset in args[1]
                int cur = sample_get_resume(channel) + args[1];

                //@ check range, in absolute frame coordinates
                if( cur > end )
                    cur = end;
                else if( cur < start )
                    cur = start;

                sample_set_resume_override(channel, cur);

                veejay_msg(VEEJAY_MSG_DEBUG,
                    "Set offset of mixing sample #%d (%d-%d) on chain entry %d of sample %d to %d",
                        channel,start,end, k,i, cur );
            }
        }
    }
}


void vj_event_sample_set_speed(void *ptr, const char format[], va_list ap)
{
    int args[2];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0, format, ap);

    SAMPLE_DEFAULTS(args[0]);

    if( sample_set_speed(args[0], args[1]) != -1)
    {
        veejay_msg(VEEJAY_MSG_INFO, "Changed speed of sample %d to %d",args[0],args[1]);
    }
}

void vj_event_set_transition(void *ptr, const char format[], va_list ap)
{
    int args[5];
    veejay_t *v = (veejay_t*) ptr;
    P_A( args, sizeof(args), NULL, 0, format, ap );

    int playmode = args[0];
    int sample_id = args[1];

    if(playmode != VJ_PLAYBACK_MODE_SAMPLE && playmode != VJ_PLAYBACK_MODE_TAG) {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid playback (%d) mode on setting transition", playmode);
        return;
    }

    if(playmode == VJ_PLAYBACK_MODE_SAMPLE) {
        SAMPLE_DEFAULTS(sample_id);
    }
    else {
        STREAM_DEFAULTS(sample_id);
    }

    int transition_active = args[2];
    int transition_shape = args[3];
    int transition_length = args[4];

    if( playmode == VJ_PLAYBACK_MODE_SAMPLE ) {
        if(transition_length > 0)
            sample_set_transition_length( sample_id, transition_length );

        sample_set_transition_shape( sample_id, transition_shape );
        sample_set_transition_active( sample_id, transition_active );
    }

    if( playmode == VJ_PLAYBACK_MODE_TAG ) {
        if(transition_length > 0)
            vj_tag_set_transition_length( sample_id, transition_length );
        vj_tag_set_transition_shape( sample_id, transition_shape );
        vj_tag_set_transition_active( sample_id, transition_active );
    }

    veejay_msg(VEEJAY_MSG_DEBUG,"%s %d set transition active %d, shape %d, length %d",
            (playmode == VJ_PLAYBACK_MODE_SAMPLE ? "Sample"  : "Stream"),
            sample_id, transition_active, transition_shape, transition_length );
}
void vj_event_sample_move_marker(void *ptr, const char format[], va_list ap)
{
    int args[2];
    veejay_t *v = (veejay_t*) ptr;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    SAMPLE_DEFAULTS(args[0]);

    sample_info *s = sample_get(args[0]);
    if (s == NULL) {
        p_no_sample(args[0]);
        return;
    }

    const int first = s->first_frame;
    const int last  = s->last_frame;
    const int available = last - first + 1;

    if (available <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid sample bounds %d - %d", first, last);
        return;
    }

    int pos1 = s->marker_start;
    int pos2 = s->marker_end;

    if (pos1 == 0 && pos2 == 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "No marker set");
        return;
    }

    if (pos2 < pos1) {
        int tmp = pos1;
        pos1 = pos2;
        pos2 = tmp;
    }

    if (pos1 < first) pos1 = first;
    if (pos1 > last)  pos1 = last;
    if (pos2 < first) pos2 = first;
    if (pos2 > last)  pos2 = last;

    int span = pos2 - pos1 + 1;
    if (span < 1)
        span = 1;
    if (available > 1 && span < 2)
        span = 2;
    if (span > available)
        span = available;

    int center = args[1];
    if (center < first)
        center = first;
    if (center > last)
        center = last;

    const int left_span  = (span - 1) / 2;
    const int right_span = (span - 1) - left_span;

    int marker_start = center - left_span;
    int marker_end   = center + right_span;

    if (marker_start < first) {
        marker_start = first;
        marker_end = marker_start + span - 1;
    }

    if (marker_end > last) {
        marker_end = last;
        marker_start = marker_end - span + 1;
    }

    if (marker_start < first)
        marker_start = first;

    if (marker_end > last)
        marker_end = last;

    if (sample_set_marker(args[0], marker_start, marker_end)) {
        veejay_msg(VEEJAY_MSG_INFO,
            "Move marker selection to %d - %d",
            marker_start,
            marker_end);
        vj_event_reanchor_live_sequence_marker(v, args[0]);
    }
    else {
        veejay_msg(VEEJAY_MSG_ERROR,
            "Cannot move marker selection to %d - %d for sample %d",
            marker_start,
            marker_end,
            args[0]);
    }
}

void vj_event_sample_grow_marker(void *ptr, const char format[], va_list ap)
{
    int args[2];
    veejay_t *v = (veejay_t*)ptr;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    SAMPLE_DEFAULTS(args[0]);

    sample_info *s = sample_get(args[0]);
    if (s == NULL) {
        p_no_sample(args[0]);
        return;
    }

    const int first = s->first_frame;
    const int last  = s->last_frame;
    const int available = last - first + 1;

    if (available <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid sample bounds %d - %d", first, last);
        return;
    }

    int pos1 = s->marker_start;
    int pos2 = s->marker_end;

    if (pos1 == 0 && pos2 == 0) {
        pos1 = first;
        pos2 = last;
    }

    if (pos2 < pos1) {
        int tmp = pos1;
        pos1 = pos2;
        pos2 = tmp;
    }

    if (pos1 < first) pos1 = first;
    if (pos1 > last)  pos1 = last;
    if (pos2 < first) pos2 = first;
    if (pos2 > last)  pos2 = last;

    int span = pos2 - pos1 + 1;
    if (span < 1)
        span = 1;

    int new_span = span * 2;
    if (available > 1 && new_span < 2)
        new_span = 2;
    if (new_span > available)
        new_span = available;

    const int center2 = pos1 + pos2;

    int npos1 = (center2 - new_span + 1) / 2;
    int npos2 = npos1 + new_span - 1;

    if (npos1 < first) {
        npos1 = first;
        npos2 = npos1 + new_span - 1;
    }

    if (npos2 > last) {
        npos2 = last;
        npos1 = npos2 - new_span + 1;
    }

    if (npos1 < first) npos1 = first;
    if (npos2 > last)  npos2 = last;

    if (sample_set_marker(args[0], npos1, npos2)) {
        veejay_msg(VEEJAY_MSG_INFO,
            "Grow marker selection to %d - %d",
            npos1,
            npos2);
        vj_event_reanchor_live_sequence_marker(v, args[0]);
    }
    else {
        veejay_msg(VEEJAY_MSG_ERROR,
            "Cannot grow marker selection to %d - %d for sample %d",
            npos1,
            npos2,
            args[0]);
    }
}

void vj_event_sample_shrink_marker(void *ptr, const char format[], va_list ap)
{
    int args[2];
    veejay_t *v = (veejay_t*)ptr;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    SAMPLE_DEFAULTS(args[0]);

    sample_info *s = sample_get(args[0]);
    if (s == NULL) {
        p_no_sample(args[0]);
        return;
    }

    const int first = s->first_frame;
    const int last  = s->last_frame;
    const int available = last - first + 1;

    if (available <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid sample bounds %d - %d", first, last);
        return;
    }

    int pos1 = s->marker_start;
    int pos2 = s->marker_end;

    if (pos1 == 0 && pos2 == 0) {
        pos1 = first;
        pos2 = last;
    }

    if (pos2 < pos1) {
        int tmp = pos1;
        pos1 = pos2;
        pos2 = tmp;
    }

    if (pos1 < first) pos1 = first;
    if (pos1 > last)  pos1 = last;
    if (pos2 < first) pos2 = first;
    if (pos2 > last)  pos2 = last;

    int span = pos2 - pos1 + 1;
    if (span < 1)
        span = 1;

    int new_span = (span + 1) / 2;
    if (available > 1 && new_span < 2)
        new_span = 2;
    if (new_span > available)
        new_span = available;

    const int center2 = pos1 + pos2;

    int npos1 = (center2 - new_span + 1) / 2;
    int npos2 = npos1 + new_span - 1;

    if (npos1 < first) {
        npos1 = first;
        npos2 = npos1 + new_span - 1;
    }

    if (npos2 > last) {
        npos2 = last;
        npos1 = npos2 - new_span + 1;
    }

    if (npos1 < first) npos1 = first;
    if (npos2 > last)  npos2 = last;

    if (sample_set_marker(args[0], npos1, npos2)) {
        veejay_msg(VEEJAY_MSG_INFO,
            "Shrink marker selection to %d - %d",
            npos1,
            npos2);
        vj_event_reanchor_live_sequence_marker(v, args[0]);
    }
    else {
        veejay_msg(VEEJAY_MSG_ERROR,
            "Cannot shrink marker selection to %d - %d for sample %d",
            npos1,
            npos2,
            args[0]);
    }
}

void vj_event_sample_set_marker_start(void *ptr, const char format[], va_list ap) 
{
    int args[2];
    veejay_t *v = (veejay_t*)ptr;
    
    P_A(args,sizeof(args),NULL,0,format,ap);
    
    SAMPLE_DEFAULTS(args[0]);

    if( sample_exists(args[0]) )
    {
        if( sample_set_marker_start( args[0], args[1] ) )
        {
            veejay_msg(VEEJAY_MSG_INFO, "Sample %d marker starting position set at %d", args[0],args[1]);
            vj_event_reanchor_live_sequence_marker(v, args[0]);
        }
        else
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Cannot set marker position %d for sample %d",args[1],args[0]);
        }
    }
    else
    {
        p_no_sample( args[0] );
    }   
}


void vj_event_sample_set_marker_end(void *ptr, const char format[], va_list ap) 
{
    int args[2];
    veejay_t *v = (veejay_t*) ptr;
    
    P_A(args,sizeof(args),NULL,0,format,ap);
    
    SAMPLE_DEFAULTS(args[0]);

    if( sample_exists(args[0]) )
    {
        if( sample_set_marker_end( args[0], args[1] ) )
        {
            veejay_msg(VEEJAY_MSG_INFO, "Sample %d marker ending position set at position %d", args[0],args[1]);
            vj_event_reanchor_live_sequence_marker(v, args[0]);
        }
        else
        {
            veejay_msg(VEEJAY_MSG_INFO, "Marker position out side of sample boundaries");
        }
    }
    else
    {
        p_no_sample(args[0]);
    }
}


void vj_event_sample_set_marker(void *ptr, const char format[], va_list ap) 
{
    int args[3];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);
    
    SAMPLE_DEFAULTS(args[0]);

    if( sample_exists(args[0]) )
    {
        if( sample_set_marker( args[0], args[1],args[2] ) )
        {
            veejay_msg(VEEJAY_MSG_INFO, "Sample %d marker starting position at %d, ending position at %d", args[0],args[1],args[2]);
            vj_event_reanchor_live_sequence_marker(v, args[0]);
        }
        else
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Cannot set marker %d-%d for sample %d",args[1],args[2],args[0]);
        }
    }
    else
    {
        p_no_sample( args[0] );
    }   
}


void vj_event_sample_set_marker_clear(void *ptr, const char format[],va_list ap) 
{
    int args[1];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    SAMPLE_DEFAULTS(args[0]);

    sample_info *s = sample_get(args[0]);
    if(s)
    {
        const int had_marker = (s->marker_end > 0 && s->marker_start >= 0);
        if( sample_marker_clear( args[0] ) )
        {
            veejay_msg(VEEJAY_MSG_INFO, "Sample %d marker cleared", args[0]);
            if(had_marker) {
                vj_event_mark_sample_audio_jump(v, args[0]);
                vj_event_reanchor_live_sequence_marker(v, args[0]);
            }
        }
    }
    else
    {
        p_no_sample(args[0]);
    }   
}

void vj_event_sample_set_dup(void *ptr, const char format[], va_list ap)
{
    int args[2];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    SAMPLE_DEFAULTS(args[0]);

    if( sample_exists(args[0])) 
    {
        if( args[1] <= 0 )
            args[1] = 1;
        if( sample_set_framedup( args[0], args[1] ) != -1) 
        {
            veejay_msg(VEEJAY_MSG_INFO, "Sample %d frame repeat set to %d", args[0],args[1]);
        }
        else
        {
            veejay_msg(VEEJAY_MSG_ERROR,"Cannot set frame repeat to %d for sample %d",args[0],args[1]);
        }
    }
    else
    {
        p_no_sample(args[0]);
    }
}

void vj_event_mixing_sample_set_speed(void *ptr, const char format[], va_list ap)
{
    int args[1];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0,format, ap);

    if(SAMPLE_PLAYING(v)) {
        int entry= sample_get_selected_entry( v->uc->sample_id );
        int type = sample_get_chain_source( v->uc->sample_id, entry );
        if(type == 0) {
            int sample_id = sample_get_chain_channel( v->uc->sample_id, entry );
            sample_set_speed( sample_id, args[0] );
            veejay_msg(VEEJAY_MSG_INFO, "Changed speed of mixing sample %d to %d on entry %d",sample_id,args[0], entry);
        }
    }
    if(STREAM_PLAYING(v)) {
        int entry = vj_tag_get_selected_entry( v->uc->sample_id );
        int type = vj_tag_get_chain_source( v->uc->sample_id, entry );
        if( type == 0 ) {
            int sample_id = vj_tag_get_chain_channel( v->uc->sample_id, entry );
            sample_set_speed( sample_id, args[0] );
            veejay_msg(VEEJAY_MSG_INFO, "Changed speed of mixing sample %d to %d on entry %d",sample_id,args[0], entry);
        }
    }
}

void vj_event_mixing_sample_set_dup(void *ptr, const char format[], va_list ap)
{
    int args[1];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),NULL,0,format, ap);

    if(SAMPLE_PLAYING(v)) {
        int entry= sample_get_selected_entry( v->uc->sample_id );
        int type = sample_get_chain_source( v->uc->sample_id, entry );
        if(type == 0) {
            int sample_id = sample_get_chain_channel( v->uc->sample_id, entry );
            sample_set_framedup( sample_id, args[0] );
            veejay_msg(VEEJAY_MSG_INFO, "Changed frame duplication of mixing sample %d to %d on entry %d",sample_id,args[0], entry);
        }
    }
    if(STREAM_PLAYING(v)) {
        int entry = vj_tag_get_selected_entry( v->uc->sample_id );
        int type = vj_tag_get_chain_source( v->uc->sample_id, entry );
        if( type == 0 ) {
            int sample_id = vj_tag_get_chain_channel( v->uc->sample_id, entry );
            sample_set_framedup( sample_id, args[0] );
            veejay_msg(VEEJAY_MSG_INFO, "Changed frame duplication of mixing sample %d to %d on entry %d",sample_id,args[0], entry);
        }
    }
}

void    vj_event_tag_set_descr( void *ptr, const char format[], va_list ap)
{
    char str[TAG_MAX_DESCR_LEN];
    int args[2];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),str,sizeof(str),format,ap);

    if(!STREAM_PLAYING(v))
    {
        p_invalid_mode();
        return;
    }

    STREAM_DEFAULTS(args[0]);

    if( vj_tag_set_description(args[0],str) == 1)
        veejay_msg(VEEJAY_MSG_INFO, "Changed stream title to '%s'", str );
    else
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot change title of stream %d to '%s'", args[0], str );
}

void vj_event_sample_set_descr(void *ptr, const char format[], va_list ap)
{
    char str[SAMPLE_MAX_DESCR_LEN];
    int args[5];
    veejay_t *v = (veejay_t*) ptr;
    P_A(args,sizeof(args),str,sizeof(str),format,ap);

    SAMPLE_DEFAULTS(args[0]);

    if(sample_set_description(args[0],str) == 1)
        veejay_msg(VEEJAY_MSG_INFO, "Changed sample title to %s",str);
    else
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot change title of sample %d to '%s'", args[0],str );
}

#ifdef HAVE_XML2
void vj_event_send_samplelist_blob(void *ptr, const char format[], va_list ap)
{
    (void)format;
    (void)ap;

    veejay_t *v = (veejay_t*)ptr;
    size_t b64_len = 0;
    char *b64 = vj_event_samplelist_to_base64(v, &b64_len);

    size_t payload_len = 0;
    char *payload = vj_event_pack_samplelist_b64_arg(b64, b64_len, &payload_len);
    if(b64)
        free(b64);

    if(!payload || payload_len == 0 || payload_len > VJ_SAMPLELIST_REPLY_MAX) {
        SEND_MSG(v, "000000");
        if(payload)
            free(payload);
        return;
    }

    char header[7];
    snprintf(header, sizeof(header), "%06zu", payload_len);
    SEND_MSG(v, header);
    SEND_DATA(v, payload, payload_len);
    free(payload);
}

void vj_event_sample_load_list_b64(void *ptr, const char format[], va_list ap)
{
    (void)format;

    veejay_t *v = (veejay_t*)ptr;
    char *arg = va_arg(ap, char*);
    const char *b64 = NULL;
    size_t b64_len = 0;

    if(!v)
        return;

    if(v->master_origin_explicit && v->master_origin && v->master_origin_port > 0) {
        veejay_msg(VEEJAY_MSG_DEBUG,
                   "Ignored network samplelist blob on connected preview/editor instance");
        return;
    }

    if(!vj_event_parse_samplelist_b64_arg(arg, &b64, &b64_len)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid network samplelist blob header");
        return;
    }

    if(vj_event_load_samplelist_base64_len(v, b64, b64_len)) {
        veejay_msg(VEEJAY_MSG_INFO,
                   "Loaded network samplelist blob (%zu base64 bytes)",
                   b64_len);
    }
    else {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to load network samplelist blob");
    }
}

void vj_event_sample_sync_list_to_master(void *ptr, const char format[], va_list ap)
{
    (void)format;
    (void)ap;

    veejay_t *v = (veejay_t*)ptr;

    if(!v || !v->uc)
        return;

    if(v->is_master) {
        veejay_msg(VEEJAY_MSG_WARNING,
                   "Samplelist network sync ignored on master; connect the client to the preview/editor instance");
        return;
    }

    if(!v->master_origin || v->master_origin_port <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Samplelist network sync needs a preview/editor instance started with --connect");
        return;
    }

    size_t b64_len = 0;
    char *b64 = vj_event_samplelist_to_base64(v, &b64_len);
    if(!b64 || b64_len == 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to serialize samplelist for network sync");
        if(b64)
            free(b64);
        return;
    }

    if(v->master_client == NULL) {
        v->master_client = vj_client_alloc();
        if(vj_client_connect(v->master_client, v->master_origin, NULL, v->master_origin_port) != 1) {
            vj_client_close(v->master_client);
            vj_client_free(v->master_client);
            v->master_client = NULL;
        }
    }

    if(!v->master_client) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Unable to connect to master %s:%d for samplelist network sync",
                   v->master_origin, v->master_origin_port);
        free(b64);
        return;
    }

    size_t payload_len = 0;
    char *payload = vj_event_pack_samplelist_b64_arg(b64, b64_len, &payload_len);
    free(b64);

    if(!payload || payload_len == 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to pack samplelist blob for VIMS");
        if(payload)
            free(payload);
        return;
    }

    if(!vj_event_send_long_vims(v->master_client, VIMS_SAMPLE_LOAD_SAMPLELIST_B64, payload, payload_len)) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Failed to send samplelist blob to master %s:%d",
                   v->master_origin, v->master_origin_port);
        vj_client_close(v->master_client);
        vj_client_free(v->master_client);
        v->master_client = NULL;
    }
    else {
        veejay_msg(VEEJAY_MSG_INFO,
                   "Sent samplelist blob to master %s:%d (%zu base64 bytes)",
                   v->master_origin, v->master_origin_port, b64_len);
    }

    free(payload);
}

void vj_event_sample_save_list(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    char str[1024];
    P_A(NULL,0,str,sizeof(str),format,ap);
    if(sample_writeToFile( str, v->composite,v->seq,v->font, v->uc->sample_id, v->uc->playback_mode) )
    {
        veejay_msg(VEEJAY_MSG_INFO, "Saved %d samples to file '%s'", sample_size(), str);
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Error saving samples to file %s", str);
    }
}

void vj_event_sample_load_list(void *ptr, const char format[], va_list ap)
{
    char str[1024];
    veejay_t *v = (veejay_t*) ptr;
    P_A( NULL,0, str,sizeof(str), format, ap);

    int id = 0;
    int mode = 0;
    
    if( sample_readFromFile( str, v->composite,v->seq, v->font, v->edit_list,&id, &mode,SAMPLE_LOAD_REPLACE ) )
    {
        if(id > 0 && mode >= 0) {
            v->uc->sample_id = id;
            v->uc->playback_mode = mode;
        }
        veejay_msg(VEEJAY_MSG_INFO, "Loaded samplelist from file '%s'", str);
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to load samples from file '%s", str);
    }
}
#endif

static const char *vj_event_record_audio_source_name(int source)
{
    switch(source)
    {
        case VJ_RECORD_AUDIO_SOURCE_AUTO:
            return "auto";

        case VJ_RECORD_AUDIO_SOURCE_ORIGINAL:
            return "original";

        case VJ_RECORD_AUDIO_SOURCE_EXTERNAL:
            return "sync-source";

        case VJ_RECORD_AUDIO_SOURCE_SILENCE:
            return "silence";

        default:
            return "unknown";
    }
}

void vj_event_record_audio_source(void *ptr, const char format[], va_list ap)
{
#ifndef HAVE_JACK
    return;
#endif

    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { VJ_RECORD_AUDIO_SOURCE_AUTO };
    int source;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!v || !v->settings)
        return;

    source = args[0];

    if(source < VJ_RECORD_AUDIO_SOURCE_AUTO)
        source = VJ_RECORD_AUDIO_SOURCE_AUTO;
    else if(source > VJ_RECORD_AUDIO_SOURCE_SILENCE)
        source = VJ_RECORD_AUDIO_SOURCE_SILENCE;

    veejay_set_record_audio_source(v, source );

    veejay_msg(VEEJAY_MSG_INFO,
               "[REC] audio-policy=%s(%d) effective=%s sync-enabled=%d source=%d mode=%d mute=%d",
               vj_event_record_audio_source_name(source),
               source,
               vj_perform_record_effective_audio_source_name(v),
               vj_audio_sync_is_enabled(&v->settings->audio_sync),
               atomic_load_int(&v->settings->audio_sync.source),
               atomic_load_int(&v->settings->audio_sync.mode),
               atomic_load_int(&v->settings->audio_mute));
}

void vj_event_sample_rec_start( void *ptr, const char format[], va_list ap)
{
    char tmp[255];
    veejay_t *v = (veejay_t *)ptr;
    video_playback_setup *s = v->settings;
    int args[2];
    int result = 0;
    int record_sample_id = v->uc->sample_id;
    char prefix[SAMPLE_MAX_DESCR_LEN];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(s->sample_record && s->sample_record_id > 0 && sample_encoder_active(s->sample_record_id))
    {
        veejay_msg(VEEJAY_MSG_WARNING, "Sample recorder is already active for sample %d", s->sample_record_id);
        return;
    }

    if(s->sample_record)
    {
        s->sample_record = 0;
        s->sample_record_id = 0;
        s->sample_record_switch = 0;
    }

    if( !SAMPLE_PLAYING(v))
    {
        if(!STREAM_PLAYING(v) && !v->seq->active) {
            p_invalid_mode();
            return;
        }
    }
    else if( !STREAM_PLAYING(v))
    {
        if(!SAMPLE_PLAYING(v) && !v->seq->active) {
            p_invalid_mode();
            return;
        }
    }
    
    int format_ = _recorder_format;
    if(format_==-1)
    {
        veejay_msg(VEEJAY_MSG_ERROR,"Select a video codec first");
        return; 
    }

    if( !v->seq->active )
    {
        sample_get_description(record_sample_id, prefix );
    }
    else
    {
        if( v->seq->rec_id )
        {
            veejay_msg(0, "Already recording the sequence");
            return;
        }
        else
        {
            snprintf( prefix,sizeof(prefix), "sequence_");
        }
    }

    if(!veejay_create_temp_file(prefix, tmp))
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to create temporary file, Record aborted" );
        return;
    }

    if( args[0] == 0 )
    {
        if(!v->seq->active )
        {
            args[0] = sample_get_longest(record_sample_id);
        }
        else
        {
            vj_sequence_store_active_bank(v->seq);
            args[0] = vj_sequence_selected_duration(v);
        }
        veejay_msg(VEEJAY_MSG_DEBUG, "\tRecording %d frames (sequencer is %s)", args[0],
                (v->seq->active ? "active" : "inactive"));
    }
    
    if(args[0] <= 1 )
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Cowardly refusing to record less than 2 frames");
        return;
    }

    /* A recording always begins at relative frame 0: the first slot of the
     * sequence, or the first frame of the sample in its playing direction. */
    if( v->seq->active )
        veejay_sample_set_initial_positions( v );

    if( sample_init_encoder(record_sample_id, tmp, format_, v->effect_frame1, v->current_edit_list, args[0]) == 1)
    {
        if( !v->seq->active && SAMPLE_PLAYING(v) )
        {
            long rel0 = veejay_sample_rewind(v, record_sample_id);
            if(rel0 >= 0)
                veejay_msg(VEEJAY_MSG_DEBUG, "Sample %d rewound to frame %ld for recording", record_sample_id, rel0);
        }
#ifdef HAVE_JACK
        vj_perform_record_audio_source_reset(v);
#endif
        if(v->recording)
            atomic_store_int(&v->recording->video.valid, 0);
        s->sample_record_id = record_sample_id;
        s->sample_record_switch = args[1];
        result = 1;
        if(v->use_osd)
        {
            veejay_msg(VEEJAY_MSG_INFO,"Turned off OSD, recording now");
            v->use_osd = 0;
        }
#ifdef HAVE_JACK
        veejay_msg(VEEJAY_MSG_INFO,
                   "[REC] sample start id=%d frames=%d format=%s audio=%s policy=%s autoplay=%d",
                   s->sample_record_id,
                   args[0],
                   vj_avcodec_get_encoder_name(format_),
                   vj_perform_record_effective_audio_source_name(v),
                   vj_event_record_audio_source_name(atomic_load_int(&s->record_audio_source)),
                   args[1]);
#else
        veejay_msg(VEEJAY_MSG_INFO, "Sample recording started , record %d frames from sample %d and %s",
                args[0],s->sample_record_id, (args[1] == 1 ? "play new sample" : "dont play new sample" ));
#endif
    }
    else
    {
        if( STREAM_PLAYING(v) && !vj_tag_exists(record_sample_id) )
            veejay_msg(VEEJAY_MSG_ERROR,"issue #60: You need a sample which identifier matches that of the current playing stream... ");

        veejay_msg(VEEJAY_MSG_ERROR,"Unable to start sample recorder");
        sample_reset_encoder(record_sample_id);
        result = 0;
        s->sample_record = 0;
        s->sample_record_id = 0;
        s->sample_record_switch = 0;
        v->seq->rec_id = 0;
        return;
    }   

    if(result == 1)
    {
        s->sample_record = 1;
        s->sample_record_switch = args[1];
    }

    if( v->seq->active )
    {
        v->seq->rec_id = record_sample_id;
    }
}

void vj_event_sample_rec_stop(void *ptr, const char format[], va_list ap) 
{
    char avi_file[1024] = { 0 };
    veejay_t *v = (veejay_t*)ptr;
    video_playback_setup *s = v->settings;
    int stop_sample = s->sample_record_id;
    int play_now = s->sample_record_switch;
    int ns = 0;
    int frames = 0;

    if(stop_sample <= 0 && v->seq->rec_id > 0)
        stop_sample = v->seq->rec_id;

    if(!s->sample_record || stop_sample <= 0 || !sample_encoder_active(stop_sample))
    {
        veejay_msg(VEEJAY_MSG_WARNING, "Sample recorder is not active");
        s->sample_record = 0;
        s->sample_record_id = 0;
        s->sample_record_switch = 0;
        v->seq->rec_id = 0;
        return;
    }

    frames = sample_get_encoded_frames(stop_sample);

    if(sample_stop_encoder(stop_sample) != 1)
    {
        veejay_msg(VEEJAY_MSG_WARNING, "Sample recorder was not active for sample %d", stop_sample);
        s->sample_record = 0;
        s->sample_record_id = 0;
        s->sample_record_switch = 0;
        v->seq->rec_id = 0;
        return;
    }

    if(sample_get_encoded_file(stop_sample, avi_file) <= 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Sample recorder %d has no completed output file", stop_sample);
    }
    else
    {
        ns = veejay_edit_addmovie_sample(v, avi_file, 0);
        vj_audio_mux_record_committed(v, stop_sample, ns);
        if(ns > 0)
        {
            veejay_msg(VEEJAY_MSG_INFO, "Loaded file '%s' to new sample %d", avi_file, ns);
            veejay_msg(VEEJAY_MSG_INFO,
                       "[REC] sample stop id=%d frames=%d file=%s",
                       stop_sample,
                       frames,
                       avi_file);
        }
        else
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to append file %s to EDL", avi_file);
        }
    }

    sample_reset_encoder(stop_sample);
    s->sample_record = 0;
    s->sample_record_id = 0;
    s->sample_record_switch = 0;
    v->seq->rec_id = 0;

    if(play_now && ns > 0)
        veejay_change_playback_mode(v, VJ_PLAYBACK_MODE_SAMPLE, ns);
}

void vj_event_sample_rel_start(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;
    int args[4];
    int real_start;
    int real_end;
    int s_start;
    int s_end;

    P_A(args,sizeof(args),NULL,0,format,ap);
    SAMPLE_DEFAULTS(args[0]);

    if(!sample_exists(args[0]))
    {
        p_no_sample(args[0]);
        return;
    }

    if(!vj_event_sample_get_real_range(args[0], &real_start, &real_end))
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot read real range of sample %d", args[0]);
        return;
    }

    s_start = real_start + args[1];
    s_end   = real_end   + args[2];

    if(s_end <= s_start)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
            "Sample %d range %d-%d is invalid", args[0], s_start, s_end);
        return;
    }

    int ok;
    if(s_end > real_end)
        ok = sample_set_endframe(args[0], s_end) && sample_set_startframe(args[0], s_start);
    else
        ok = sample_set_startframe(args[0], s_start) && sample_set_endframe(args[0], s_end);

    if(ok)
    {
        constrain_sample( v, args[0] );
        veejay_msg(VEEJAY_MSG_INFO, "Sample update start %d end %d",
            s_start,s_end);
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR,
            "Unable to update sample %d range to %d-%d", args[0], s_start, s_end);
    }
}


void vj_event_sample_set_start(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;
    int args[2];
    int real_start;
    int real_end;
    P_A(args,sizeof(args),NULL,0,format,ap);

    SAMPLE_DEFAULTS(args[0]);

    if(!sample_exists(args[0]))
    {
        p_no_sample(args[0]);
        return;
    }

    if(!vj_event_sample_get_real_range(args[0], &real_start, &real_end))
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot read real range of sample %d", args[0]);
        return;
    }

    if( args[1] < real_end ) {
        if( sample_set_startframe(args[0],args[1] ) ) {
            if(vj_event_sample_get_real_range(args[0], &real_start, &real_end))
                veejay_msg(VEEJAY_MSG_INFO, "Sample starting frame updated to frame %d", real_start);
            else
                veejay_msg(VEEJAY_MSG_INFO, "Sample starting frame updated");
        }
        else
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to update sample %d 's starting position to %d",args[0],args[1]);
        }
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Sample %d's starting position %d must be smaller than ending position %d",
            args[0],args[1], real_end);
    }
}


void vj_event_sample_set_end(void *ptr, const char format[] , va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;
    int args[2];
    int real_start;
    int real_end;
    P_A(args,sizeof(args),NULL,0,format,ap);

    SAMPLE_DEFAULTS(args[0]);

    if(!sample_exists(args[0]))
    {
        p_no_sample(args[0]);
        return;
    }

    if(args[1] == -1)
        args[1] = sample_video_length( args[0] );

    if(args[1] <= 0 )
    {
        veejay_msg(0, "Impossible to set ending position %d for sample %d", args[1],args[0] );
        return;
    }

    if(!vj_event_sample_get_real_range(args[0], &real_start, &real_end))
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot read real range of sample %d", args[0]);
        return;
    }

    if( args[1] > real_start )
    {
        if(sample_set_endframe(args[0],args[1]))
        {
            constrain_sample( v, args[0] );
            if(vj_event_sample_get_real_range(args[0], &real_start, &real_end))
                veejay_msg(VEEJAY_MSG_INFO,"Sample ending frame updated to frame %d", real_end);
            else
                veejay_msg(VEEJAY_MSG_INFO,"Sample ending frame updated");
        }
        else
        {
            veejay_msg(0, "Impossible to set ending position %d for sample %d", args[1],args[0] );
        }
    }
    else
    {
        veejay_msg(0, "Ending position must be greater than start position");
    }
}


static void vj_event_cancel_transition_target(veejay_t *v,
                                               int target_type,
                                               int target_id)
{
    if(v && v->settings &&
       atomic_load_int(&v->settings->transition.active) &&
       v->settings->transition.next_type == target_type &&
       v->settings->transition.next_id == target_id)
    {
        vj_perform_reset_transition(v);
    }
}

void vj_event_sample_del(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);
    int deleted_sample = 0;

    if(SAMPLE_PLAYING(v) && v->uc->sample_id == args[0])
    {
        veejay_msg(VEEJAY_MSG_INFO,"Cannot delete sample while playing");
        return;
    }

    vj_event_cancel_transition_target(v,
                                      VJ_PLAYBACK_MODE_SAMPLE,
                                      args[0]);

    if(sample_del(args[0]))
    {
        veejay_msg(VEEJAY_MSG_INFO, "Deleted sample %d", args[0]);
        deleted_sample = args[0];

        if(v->seq) {
            int sequence_changed = 0;

            vj_sequence_store_active_bank(v->seq);

            for(int bank = 0; bank < VJ_SEQUENCE_BANKS; bank++) {
                int bank_changed = 0;

                for(int i = 0; i < MAX_SEQUENCES; i++) {
                    seq_sample_t *entry = &v->seq->banks[bank].samples[i];

                    if(entry->sample_id == deleted_sample && entry->type == 0) {
                        entry->sample_id = 0;
                        entry->type = 0;
                        bank_changed = 1;
                    }
                }

                if(bank_changed) {
                    v->seq->banks[bank].size =
                        vj_sequence_count_slots(v->seq->banks[bank].samples);
                    v->seq->banks[bank].revision =
                        vj_sequence_next_revision(v->seq->banks[bank].revision);
                    sequence_changed = 1;
                }
            }

            if(sequence_changed) {
                v->seq->revision = vj_sequence_next_revision(v->seq->revision);

                if(vj_sequence_bank_valid(v->seq->queued_bank) &&
                   v->seq->banks[v->seq->queued_bank].size == 0)
                    v->seq->queued_bank = -1;

                vj_sequence_load_bank(v->seq, v->seq->active_bank);
                vj_event_rearm_sequence_transition(v);
            }
        }

        sample_verify_delete( args[0] , 0 );
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to delete sample %d",args[0]);
    }
}

void vj_event_sample_copy(void *ptr, const char format[] , va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);

    SAMPLE_DEFAULTS(args[0]);

    if(!sample_exists(args[0])) {
        p_no_sample(args[0]);
        return;
    }

    int new_sample = sample_copy(args[0]);
    if(new_sample <= 0)
        veejay_msg(VEEJAY_MSG_ERROR, "Failed to copy sample %d", args[0]);
    else
        veejay_msg(VEEJAY_MSG_INFO, "Copied sample %d to sample %d", args[0], new_sample);
}

void vj_event_sample_clear_all(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    if( SAMPLE_PLAYING(v)) {
        if( !vj_has_video(v,v->edit_list) ) {
            veejay_msg(VEEJAY_MSG_WARNING,"There are no video frames in plain mode");
            if( vj_tag_highest_valid_id() > 0 ) {
                veejay_msg(VEEJAY_MSG_WARNING,"Switching to stream 1 to clear all samples");
                veejay_change_playback_mode( v, VJ_PLAYBACK_MODE_TAG, 1 );
            } else {
                veejay_msg(VEEJAY_MSG_ERROR, "Nothing to fallback to, cannot delete all samples");
                return;
            }
        } else {
            veejay_change_playback_mode( v, VJ_PLAYBACK_MODE_PLAIN, 0 );
        }
    }

    sample_del_all(v->edit_list);
    vj_font_set_dict( v->font, NULL );

    if(v->settings && v->settings->transition.next_type == VJ_PLAYBACK_MODE_SAMPLE &&
       v->settings->transition.next_id > 0 &&
       atomic_load_int(&v->settings->transition.active))
    {
        vj_perform_reset_transition(v);
    }

    if(v->seq) {
        if(!vj_sequence_bank_valid(v->seq->active_bank))
            v->seq->active_bank = 0;

        veejay_memset(v->seq->samples, 0,
                      sizeof(seq_sample_t) * MAX_SEQUENCES);

        for(int bank = 0; bank < VJ_SEQUENCE_BANKS; bank++) {
            veejay_memset(v->seq->banks[bank].samples, 0,
                          sizeof(seq_sample_t) * MAX_SEQUENCES);
            v->seq->banks[bank].size = 0;
            v->seq->banks[bank].current = 0;
            v->seq->banks[bank].revision =
                vj_sequence_next_revision(v->seq->banks[bank].revision);
        }

        v->seq->active = 0;
        v->seq->current = 0;
        v->seq->size = 0;
        v->seq->queued_bank = -1;
        v->seq->selected_bank_mask = (1 << v->seq->active_bank);
        v->seq->revision = vj_sequence_next_revision(v->seq->revision);
        vj_event_rearm_sequence_transition(v);
    }

    veejay_msg(VEEJAY_MSG_INFO, "Deleted all samples");
} 

void vj_event_chain_enable(void *ptr, const char format[], va_list ap) 
{
    veejay_t *v = (veejay_t*)ptr;
    if(SAMPLE_PLAYING(v))
    {
        sample_set_effect_status(v->uc->sample_id, 1);
    }
    else
    {
        if(STREAM_PLAYING(v))
        {
            vj_tag_set_effect_status(v->uc->sample_id, 1);
        } else {
            p_invalid_mode();
            return;
        }
    }
    veejay_msg(VEEJAY_MSG_INFO, "Enabled effect chain");
}


void vj_event_stream_set_buffer_length(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    int stream_id = vj_event_resolve_stream_id(v, args[0]);
    if(!vj_tag_exists(stream_id)) {
        p_no_tag(stream_id);
        return;
    }

    if(args[1] < 0)
        args[1] = 0;

    if(!vj_tag_set_buffer_length(stream_id, args[1])) {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to set stream %d trickplay buffer to %d frames", stream_id, args[1]);
        return;
    }

    const int actual_length = vj_tag_get_buffer_length(stream_id);

    if(v && v->uc && STREAM_PLAYING(v) && v->uc->sample_id == stream_id) {
        int duration = vj_tag_get_buffer_duration(stream_id);
        int transport_length = (actual_length > 0) ?
                               (duration > 0 ? duration : 1) :
                               vj_tag_get_n_frames(stream_id);
        if(transport_length < 1)
            transport_length = 1;
        atomic_store_long_long(&v->settings->min_frame_num, 0);
        atomic_store_long_long(&v->settings->max_frame_num, (long long)(transport_length - 1));
        atomic_store_long_long(&v->settings->current_frame_num, 0);
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "Stream %d trickplay buffer length is %d frames",
               stream_id, actual_length);
}

void vj_event_stream_buffer_forward(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);
    int stream_id = vj_event_resolve_stream_id(v, args[0]);
    if(!vj_tag_buffer_play_forward(stream_id)) { p_no_tag(stream_id); return; }
    if(v && v->uc && STREAM_PLAYING(v) && v->uc->sample_id == stream_id)
        veejay_set_speed(v, vj_tag_get_buffer_speed(stream_id), 0);
    vj_event_stream_buffer_sync_current(v, stream_id);
}

void vj_event_stream_buffer_backward(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);
    int stream_id = vj_event_resolve_stream_id(v, args[0]);
    if(!vj_tag_buffer_play_reverse(stream_id)) { p_no_tag(stream_id); return; }
    if(v && v->uc && STREAM_PLAYING(v) && v->uc->sample_id == stream_id)
        veejay_set_speed(v, vj_tag_get_buffer_speed(stream_id), 0);
    vj_event_stream_buffer_sync_current(v, stream_id);
}

void vj_event_stream_buffer_stop(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);
    int stream_id = vj_event_resolve_stream_id(v, args[0]);
    if(!vj_tag_buffer_stop(stream_id)) { p_no_tag(stream_id); return; }
    if(v && v->uc && STREAM_PLAYING(v) && v->uc->sample_id == stream_id)
        veejay_set_speed(v, 0, 0);
    vj_event_stream_buffer_sync_current(v, stream_id);
}

void vj_event_stream_buffer_set_speed(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);
    int stream_id = vj_event_resolve_stream_id(v, args[0]);
    if(!vj_tag_buffer_set_speed(stream_id, args[1])) { p_no_tag(stream_id); return; }
    if(v && v->uc && STREAM_PLAYING(v) && v->uc->sample_id == stream_id)
        veejay_set_speed(v, args[1], 0);
    vj_event_stream_buffer_sync_current(v, stream_id);
}

void vj_event_stream_buffer_set_slow(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);
    int stream_id = vj_event_resolve_stream_id(v, args[0]);
    if(!vj_tag_buffer_set_slow(stream_id, args[1])) { p_no_tag(stream_id); return; }
    if(v && v->uc && STREAM_PLAYING(v) && v->uc->sample_id == stream_id)
        veejay_set_framedup(v, args[1]);
    vj_event_stream_buffer_sync_current(v, stream_id);
}

void vj_event_stream_buffer_set_frame(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);
    int stream_id = vj_event_resolve_stream_id(v, args[0]);
    if(args[1] == -1)
        args[1] = vj_tag_get_buffer_duration(stream_id) - 1;
    if(!vj_tag_buffer_goto(stream_id, args[1])) { p_no_tag(stream_id); return; }
    vj_event_stream_buffer_sync_current(v, stream_id);
}

void vj_event_stream_buffer_skip_frame(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);
    int stream_id = vj_event_resolve_stream_id(v, args[0]);
    if(!vj_tag_buffer_skip(stream_id, args[1])) { p_no_tag(stream_id); return; }
    vj_event_stream_buffer_sync_current(v, stream_id);
}

void vj_event_stream_buffer_skip_second(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);
    int stream_id = vj_event_resolve_stream_id(v, args[0]);
    int fps = (v && v->current_edit_list) ? v->current_edit_list->video_fps : 25;
    int frames = args[1] * fps;
    if(!vj_tag_buffer_skip(stream_id, frames)) { p_no_tag(stream_id); return; }
    vj_event_stream_buffer_sync_current(v, stream_id);
}

void vj_event_stream_buffer_prev_second(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);
    int stream_id = vj_event_resolve_stream_id(v, args[0]);
    int fps = (v && v->current_edit_list) ? v->current_edit_list->video_fps : 25;
    int frames = args[1] * fps;
    if(!vj_tag_buffer_skip(stream_id, -frames)) { p_no_tag(stream_id); return; }
    vj_event_stream_buffer_sync_current(v, stream_id);
}

void    vj_event_stream_set_length( void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(STREAM_PLAYING(v))
    {
        if(args[0] > 0 && args[0] < 2160000 ) //fictious length is maximum 1 day
        {
            vj_tag_set_n_frames(v->uc->sample_id, args[0]);
            if(vj_tag_buffer_active(v->uc->sample_id)) {
                int duration = vj_tag_get_buffer_duration(v->uc->sample_id);
                if(duration < 1)
                    duration = 1;
                atomic_store_long_long(&v->settings->min_frame_num, 0);
                atomic_store_long_long(&v->settings->max_frame_num, (long long)(duration - 1));
            } else {
                atomic_store_long_long(&v->settings->min_frame_num, 0);
                atomic_store_long_long(&v->settings->max_frame_num, (long long)(args[0] - 1));
            }
            constrain_stream( v, v->uc->sample_id, (long) args[0]);
        }
        else
          veejay_msg(VEEJAY_MSG_ERROR, "Fictitious length must be 0 - 2160000");
    }
    else
        p_invalid_mode();
}

void vj_event_chain_disable(void *ptr, const char format[], va_list ap) 
{
    veejay_t *v = (veejay_t*)ptr;
    if(SAMPLE_PLAYING(v) )
    {
        sample_set_effect_status(v->uc->sample_id, 0);
        veejay_msg(VEEJAY_MSG_INFO, "Effect chain on sample %d is disabled",v->uc->sample_id);
    }
    else
    {
        if(STREAM_PLAYING(v) )
        {
            vj_tag_set_effect_status(v->uc->sample_id, 0);
            veejay_msg(VEEJAY_MSG_INFO, "Effect chain on stream %d is enabled",v->uc->sample_id);
        }
        else
            p_invalid_mode();
    }
}

void vj_event_sample_chain_enable(void *ptr, const char format[], va_list ap) 
{
    veejay_t *v = (veejay_t*)ptr;
    int args[4];
    P_A(args,sizeof(args),NULL,0,format,ap);

    SAMPLE_DEFAULTS(args[0]);

    if(sample_exists(args[0]))
    {
        sample_set_effect_status(args[0], 1);
        veejay_msg(VEEJAY_MSG_INFO, "Effect chain on Sample %d is enabled",args[0]);
    }
}

void    vj_event_all_samples_chain_toggle(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);
    if(SAMPLE_PLAYING(v))
    {
        int i;
        int n = sample_highest_valid_id();
        for(i=1; i <= n; i++)
            sample_set_effect_status( i, args[0] );
        veejay_msg(VEEJAY_MSG_INFO, "Effect Chain on all samples %s", (args[0]==0 ? "Disabled" : "Enabled"));
    }
    else
    {
        if(STREAM_PLAYING(v))
        {
            int i;  
            int n = vj_tag_highest_valid_id();
            for(i=1; i <= n; i++)
                vj_tag_set_effect_status(i,args[0]);
            veejay_msg(VEEJAY_MSG_INFO, "Effect Chain on all streams %s", (args[0]==0 ? "Disabled" : "Enabled"));
        }
        else
            p_invalid_mode();
    }
}

void vj_event_tag_chain_enable(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[4];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(!STREAM_PLAYING(v))
    {
        p_invalid_mode();   
        return;
    }

    STREAM_DEFAULTS(args[0]);   

    if(vj_tag_exists(args[0]))
    {
        vj_tag_set_effect_status(args[0], 1);
        veejay_msg(VEEJAY_MSG_INFO, "Effect chain on stream %d is enabled",args[0]);
    }
    else
        p_no_tag(args[0]);

}
void vj_event_tag_chain_disable(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    STREAM_DEFAULTS(args[0]);

    if(vj_tag_exists(args[0]))
    {
        vj_tag_set_effect_status(args[0], 0);
        veejay_msg(VEEJAY_MSG_INFO, "Effect chain on stream %d is disabled",args[0]);
    }
    else
    {
        p_no_tag(args[0]);
    }

}

void vj_event_sample_chain_disable(void *ptr, const char format[], va_list ap) 
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] == 0)
    {
        args[0] = v->uc->sample_id;
    }
    
    if(SAMPLE_PLAYING(v) && sample_exists(args[0]))
    {
        sample_set_effect_status(args[0], 0);
        veejay_msg(VEEJAY_MSG_INFO, "Effect chain on sample %d is disabled",args[0]);
    }
    if(STREAM_PLAYING(v) && vj_tag_exists(args[0]))
    {
        vj_tag_set_effect_status(args[0], 0);
        veejay_msg(VEEJAY_MSG_INFO, "Effect chain on stream %d is disabled",args[0]);
    }
}


void vj_event_chain_toggle(void *ptr, const char format[], va_list ap) 
{
    veejay_t *v = (veejay_t*)ptr;
    if(SAMPLE_PLAYING(v))
    {
        int flag = sample_get_effect_status(v->uc->sample_id);
        if(flag == 0) 
        {
            sample_set_effect_status(v->uc->sample_id,1); 
        }
        else
        {
            sample_set_effect_status(v->uc->sample_id,0);
        }
        veejay_msg(VEEJAY_MSG_INFO, "Effect chain is %s", (sample_get_effect_status(v->uc->sample_id) ? "enabled" : "disabled"));
    }
    if(STREAM_PLAYING(v))
    {
        int flag = vj_tag_get_effect_status(v->uc->sample_id);
        if(flag == 0)   
        {
            vj_tag_set_effect_status(v->uc->sample_id,1); 
        }
        else
        {
            vj_tag_set_effect_status(v->uc->sample_id,0);
        }
        veejay_msg(VEEJAY_MSG_INFO, "Effect chain is %s", (vj_tag_get_effect_status(v->uc->sample_id) ? "enabled" : "disabled"));
    }
}

void vj_event_chain_entry_video_toggle(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(SAMPLE_PLAYING(v))
    {
        SAMPLE_DEFAULTS(args[0]);
        if(sample_exists(args[0]))
        {
            if(args[1] == -1) args[1] = sample_get_selected_entry(args[0]);
            int status = !sample_get_chain_status(args[0],args[1]);
            if(sample_set_chain_status(args[0],args[1], status)!=-1)
            {
                veejay_msg(VEEJAY_MSG_INFO, "Sample %d: Video on chain entry %d is %s",args[0],args[1],
                    status == 1 ? "Enabled" : "Disabled" );
            }
        }
        else
            p_no_sample(args[0]);
    }
    if(STREAM_PLAYING(v))
    {
        STREAM_DEFAULTS(args[0]);

        if(vj_tag_exists(args[0]))
        {
            if(args[1] == -1) args[1] = vj_tag_get_selected_entry(args[0]);
            int status = !vj_tag_get_chain_status(args[0],args[1]);
            if(vj_tag_set_chain_status(args[0],args[1],status)!=-1)
            {
                veejay_msg(VEEJAY_MSG_INFO, "Stream %d: Video on chain entry %d is %s",args[0],args[1],
                    status == 1 ? "Enabled" : "Disabled" );
            }
        }
        else
            p_no_tag(args[0]);
    }
}



void enable_chain_entry_video(void *ptr, const char format[], va_list ap, int enable_chain)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args), NULL,0,format,ap);

    if(SAMPLE_PLAYING(v)) 
    {
        SAMPLE_DEFAULTS(args[0]);
        if(sample_exists(args[0]))
        {
            if(args[1] == -1) args[1] = sample_get_selected_entry(args[0]);

            if(sample_set_chain_status(args[0],args[1],enable_chain) != -1)
            {
                v->uc->chain_changed = 1;
                veejay_msg(VEEJAY_MSG_INFO, "Sample %d: Video on chain entry %d is %s",args[0],args[1],
                    ( sample_get_chain_status(args[0],args[1]) == 1 ? "Enabled" : "Disabled"));
            }
        }
        else
            p_no_sample(args[0]);
    }
    if(STREAM_PLAYING(v))
    {
        STREAM_DEFAULTS(args[0]);

        if(vj_tag_exists(args[0]))
        {
            if(args[1] == -1) args[1] = vj_tag_get_selected_entry(args[0]);

            if(vj_tag_set_chain_status(args[0],args[1],enable_chain)!=-1)
            {
                v->uc->chain_changed = 1;
                veejay_msg(VEEJAY_MSG_INFO, "Stream %d: Video on chain entry %d is %s",args[0],args[1],
                    vj_tag_get_chain_status(args[0],args[1]) == 1 ? "Enabled" : "Disabled" );
            }
        }
        else
            p_no_tag(args[0]);
    }
}

void vj_event_chain_entry_enable_video(void *ptr, const char format[], va_list ap)
{
    enable_chain_entry_video(ptr, format, ap, 1);
    return;
}
void vj_event_chain_entry_disable_video(void *ptr, const char format[], va_list ap)
{
    enable_chain_entry_video(ptr, format, ap, 0);
    return;
}

static void vj_event_chain_global_reset(sample_eff_chain **fx_chain) {
    for(int i=0; i < SAMPLE_MAX_EFFECTS; i++)
    {
        if(fx_chain[i]->fx_instance)
            vjert_del_fx( fx_chain[i] ,0,i,0);

       
        if( fx_chain[i]->source_type == 1 && 
            vj_tag_get_active( fx_chain[i]->channel ) &&
            vj_tag_get_type( fx_chain[i]->channel ) == VJ_TAG_TYPE_NET ) {
                 vj_tag_disable( fx_chain[i]->channel );
        }
    }

}

void vj_event_chain_global_copy(void *ptr, const char format[], va_list ap)
{
    int fx = 0;
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    SAMPLE_DEFAULTS(args[0]);
    int enabled = args[1];

    if(enabled < 0) enabled = 0;
    if(enabled > 2) enabled = 2;
    

    sample_eff_chain **src = NULL;
    if(SAMPLE_PLAYING(v)) {
        src = sample_get_effect_chain( args[0] );
    } else if (STREAM_PLAYING(v)) {
        src = vj_tag_get_effect_chain( args[0] );
    }

    if(src == NULL && enabled) {
        veejay_msg(0, "Global FX chain only available in Sample or Stream mode");
        return;
    }

    v->global_chain->origin_id = args[0];
    v->global_chain->origin_mode = SAMPLE_PLAYING(v) ? VJ_PLAYBACK_MODE_SAMPLE : STREAM_PLAYING(v) ? VJ_PLAYBACK_MODE_TAG : VJ_PLAYBACK_MODE_PLAIN;

    vj_event_chain_global_reset(v->global_chain->fx_chain);

    for( int i = 0; i < SAMPLE_MAX_EFFECTS; i ++ ) {
        if( src[i]->effect_id <= 0 )
            continue;
        veejay_memcpy(v->global_chain->fx_chain[i], src[i], sizeof(sample_eff_chain));
        v->global_chain->fx_chain[i]->fx_instance = NULL;
        v->global_chain->fx_chain[i]->kf = NULL;
        fx ++;
    }

    if(fx > 0 ) {
        veejay_msg(VEEJAY_MSG_INFO, "Copied %dx FX to render as global FX chain",fx,args[0]);
        v->global_chain->enabled = enabled;
    }
}

void vj_event_chain_global(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    SAMPLE_DEFAULTS(args[0]);
    int enabled = args[1];

    if(enabled < 0) enabled = 0;
    if(enabled > 2) enabled = 2;
    
    v->global_chain->enabled = enabled;
    int is_after = (enabled == 2);

    veejay_msg(VEEJAY_MSG_DEBUG, "Global FX Chain is %s and renders %s the current FX chain" , (enabled ? "enabled" : "disabled"), (is_after? "after" :"before"));
}

void    vj_event_chain_fade_follow(void *ptr, const char format[], va_list ap )
{
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if( args[0] == 0 || args[0] == 1 ) {
        vj_perform_follow_fade( ptr, args[0] );
    }
}

void    vj_event_manual_chain_fade(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[3];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] == 0 && (SAMPLE_PLAYING(v) || STREAM_PLAYING(v)) )
    {
        SAMPLE_DEFAULTS(args[0]);
    }

    if( args[1] < 0 || args[1] > 255)
    {
        veejay_msg(VEEJAY_MSG_DEBUG,"Invalid opacity range %d use [0-255]", args[1]);
        //clamp values
        if(args[1] < 0)
            args[1] = 0;
        if(args[1] > 255)
            args[1] = 255;
    }

    args[1] = args[1];

    if( SAMPLE_PLAYING(v) && sample_exists(args[0])) 
    {
        if( sample_set_manual_fader( args[0], args[1] ) )
        {
            veejay_msg(VEEJAY_MSG_DEBUG, "Set chain fader opacity %f",sample_get_fader_val( args[0]));
        }
    }
    if (STREAM_PLAYING(v) && vj_tag_exists(args[0])) 
    {
        if( vj_tag_set_manual_fader( args[0], args[1] ) )
        {
            veejay_msg(VEEJAY_MSG_DEBUG, "Set chain fader opacity %f",vj_tag_get_fader_val(args[0]));
        }
    }
}

void    vj_event_chain_fade_alpha(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args), NULL,0,format,ap);

    if(args[0] == 0 && (SAMPLE_PLAYING(v) || STREAM_PLAYING(v)) )
    {
        SAMPLE_DEFAULTS(args[0]);
    }

    if( SAMPLE_PLAYING(v) && sample_exists(args[0])) 
    {
        sample_set_fade_alpha( args[0], args[1] );
    }
    if (STREAM_PLAYING(v) && vj_tag_exists(args[0])) 
    {
        vj_tag_set_fade_alpha( args[0], args[1] );
    }
}

void    vj_event_chain_fade_method(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] == 0 && (SAMPLE_PLAYING(v) || STREAM_PLAYING(v)) )
    {
        SAMPLE_DEFAULTS(args[0]);
    }

    if( SAMPLE_PLAYING(v) && sample_exists(args[0])) 
    {
        sample_set_fade_method( args[0], args[1] );
    }
    if (STREAM_PLAYING(v) && vj_tag_exists(args[0])) 
    {
        vj_tag_set_fade_method( args[0], args[1] );
    }
}

void    vj_event_chain_fade_entry(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);


    if(args[0] == 0 && (SAMPLE_PLAYING(v) || STREAM_PLAYING(v)) )
    {
        SAMPLE_DEFAULTS(args[0]);
    }

    if( SAMPLE_PLAYING(v) && sample_exists(args[0])) 
    {
        sample_set_fade_entry( args[0], args[1] );
    }
    if (STREAM_PLAYING(v) && vj_tag_exists(args[0])) 
    {
        vj_tag_set_fade_entry( args[0], args[1] );
    }
}

void vj_event_chain_fade_kf_status(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[3];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] == 0 && (SAMPLE_PLAYING(v) || STREAM_PLAYING(v)))
        SAMPLE_DEFAULTS(args[0]);

    if(args[1] < 0) args[1] = 0;
    if(args[1] > 1) args[1] = 1;

    if(SAMPLE_PLAYING(v) && sample_exists(args[0])) {
        sample_chain_fade_set_kf_status(args[0], args[1], args[2]);
        if(sample_get_chain_fade_kf_port(args[0]))
            keyframe_set_param_status(args[0], VJ_KF_ENTRY_CHAIN_FADE, VJ_KF_PARAM_CHAIN_OPACITY, args[1], 1);
        veejay_msg(VEEJAY_MSG_INFO, "Sample %d chain opacity curve is %s", args[0], args[1] ? "enabled" : "disabled");
    }
    else if(STREAM_PLAYING(v) && vj_tag_exists(args[0])) {
        vj_tag_chain_fade_set_kf_status(args[0], args[1], args[2]);
        if(vj_tag_get_chain_fade_kf_port(args[0]))
            keyframe_set_param_status(args[0], VJ_KF_ENTRY_CHAIN_FADE, VJ_KF_PARAM_CHAIN_OPACITY, args[1], 0);
        veejay_msg(VEEJAY_MSG_INFO, "Stream %d chain opacity curve is %s", args[0], args[1] ? "enabled" : "disabled");
    }
}

void vj_event_chain_fade_kf_clear(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] == 0 && (SAMPLE_PLAYING(v) || STREAM_PLAYING(v)))
        SAMPLE_DEFAULTS(args[0]);

    if(SAMPLE_PLAYING(v) && sample_exists(args[0])) {
        sample_chain_fade_clear_kf(args[0]);
        veejay_msg(VEEJAY_MSG_INFO, "Sample %d chain opacity curve cleared", args[0]);
    }
    else if(STREAM_PLAYING(v) && vj_tag_exists(args[0])) {
        vj_tag_chain_fade_clear_kf(args[0]);
        veejay_msg(VEEJAY_MSG_INFO, "Stream %d chain opacity curve cleared", args[0]);
    }
}

void vj_event_chain_fade_kf_audio(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[4];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] == 0 && (SAMPLE_PLAYING(v) || STREAM_PLAYING(v)))
        SAMPLE_DEFAULTS(args[0]);

    if(SAMPLE_PLAYING(v) && sample_exists(args[0])) {
        sample_chain_fade_audio(args[0], args[1], args[2], args[3]);
        veejay_msg(VEEJAY_MSG_INFO, "Sample %d chain opacity audio response mode=%d source=%d amount=%d", args[0], args[1], args[2], args[3]);
    }
    else if(STREAM_PLAYING(v) && vj_tag_exists(args[0])) {
        vj_tag_chain_fade_audio(args[0], args[1], args[2], args[3]);
        veejay_msg(VEEJAY_MSG_INFO, "Stream %d chain opacity audio response mode=%d source=%d amount=%d", args[0], args[1], args[2], args[3]);
    }
}

void vj_event_geometry_config(void *ptr, const char format[], va_list ap)
{
    int args[3] = { 0, 24, 3 };
    (void) ptr;

    P_A(args,sizeof(args),NULL,0,format,ap);

    if(!vj_geometry_configure(args[0], args[1], args[2])) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Geometry: source must be 0..3, threshold 1..255, minimum blob size 1..100");
        return;
    }

    static const char *names[] = { "off", "motion blobs", "external points", "motion blobs and external points" };
    veejay_msg(VEEJAY_MSG_INFO, "Geometry source %s, threshold %d, minimum blob size %d",
               names[args[0]], args[1], args[2]);
}

void vj_event_geometry_points(void *ptr, const char format[], va_list ap)
{
    int args[1] = { 0 };
    char str[1024];
    (void) ptr;

    str[0] = '\0';
    P_A(args,sizeof(args),str,sizeof(str),format,ap);

    const int n = vj_geometry_set_points(str);
    veejay_msg(VEEJAY_MSG_DEBUG, "Geometry: %d external points", n);
}

void vj_event_fx_transport(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[3];
    vj_fx_transport_t *t = NULL;
    long long range_start = 0, range_end = 0;
    const char *what = NULL;

    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] == 0 && (SAMPLE_PLAYING(v) || STREAM_PLAYING(v)))
        SAMPLE_DEFAULTS(args[0]);

    if(SAMPLE_PLAYING(v) && sample_exists(args[0])) {
        t = sample_get_fx_transport(args[0]);
        if(t && !sample_fx_transport_range(args[0], &range_start, &range_end))
            t = NULL;
        what = "Sample";
    }
    else if(STREAM_PLAYING(v) && vj_tag_exists(args[0])) {
        t = vj_tag_get_fx_transport(args[0]);
        if(t && !vj_tag_fx_transport_range(args[0], &range_start, &range_end))
            t = NULL;
        what = "Stream";
    }

    if(!t) {
        p_invalid_mode();
        return;
    }

    if(!vj_fx_transport_set(t, args[1], args[2], range_start, range_end)) {
        veejay_msg(VEEJAY_MSG_ERROR, "%s %d FX transport: invalid value %d for property %d",
                   what, args[0], args[2], args[1]);
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO, "%s %d FX transport %s: property %d = %d (cursor %d)",
               what, args[0], vj_fx_transport_mode_name(t->mode), args[1], args[2],
               vj_fx_transport_get(t, VJ_FX_TRANSPORT_PROP_CURSOR));
}

void vj_event_chain_fade_in(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args), NULL,0,format,ap);

    if(args[0] == 0 && (SAMPLE_PLAYING(v) || STREAM_PLAYING(v)) )
    {
        SAMPLE_DEFAULTS(args[0]);
    }

    if( args[1] == 0 ) 
        args[1] = 1; //@forward

    if( SAMPLE_PLAYING(v) && sample_exists(args[0])) 
    {
        if( sample_set_fader_active( args[0], args[1],1 ) )
        {
            veejay_msg(VEEJAY_MSG_INFO, "Chain Fade In from sample to full effect chain in %d frames. Per frame %2.4f",
                args[1], sample_get_fader_inc(args[0]));
        }
    }
    if (STREAM_PLAYING(v) && vj_tag_exists(args[0])) 
    {
        if( vj_tag_set_fader_active( args[0], args[1],1 ) )
        {
            veejay_msg(VEEJAY_MSG_INFO,"Chain Fade In from stream to full effect chain in %d frames. Per frame %2.4f",
                args[1], sample_get_fader_inc(args[0]));
        }
    }
}

void vj_event_chain_fade_out(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args), NULL,0,format,ap);

    if(args[0] == 0 && (SAMPLE_PLAYING(v) || STREAM_PLAYING(v)) )
    {
        SAMPLE_DEFAULTS(args[0]);
    }

    if( args[1] == 0 ) //@backward
        args[1] = -1;

    if( SAMPLE_PLAYING(v) && sample_exists(args[0])) 
    {
        if( sample_set_fader_active( args[0], args[1],-1 ) )
        {
            veejay_msg(VEEJAY_MSG_INFO, "Chain Fade Out from sample to full effect chain in %d frames. Per frame %2.2f",
                args[1], sample_get_fader_inc(args[0]));
        }
    }
    if (STREAM_PLAYING(v) && vj_tag_exists(args[0])) 
    {
        if( vj_tag_set_fader_active( args[0], args[1],-1 ) )
        {
            veejay_msg(VEEJAY_MSG_INFO,"Chain Fade Out from stream to full effect chain in %d frames. Per frame %2.2f",
                args[1], sample_get_fader_inc(args[0]));
        }
    }
}

void vj_event_chain_clear(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] == 0 && (SAMPLE_PLAYING(v) || STREAM_PLAYING(v)) )
    {
        SAMPLE_DEFAULTS(args[0]);
    }

    if( SAMPLE_PLAYING(v) && sample_exists(args[0])) 
    {
        int i;
        for(i=0; i < SAMPLE_MAX_EFFECTS;i++)
        {
            int effect = sample_get_effect_any(args[0],i);
            if(vje_is_valid(effect))
            {
                sample_chain_remove(args[0],i);
                veejay_msg(VEEJAY_MSG_INFO,"Sample %d: Deleted effect %s from entry %d",
                    args[0],vje_get_description(effect), i);
            }
        }
        v->uc->chain_changed = 1;
    }
    if (STREAM_PLAYING(v) && vj_tag_exists(args[0])) 
    {
        int i;
        for(i=0; i < SAMPLE_MAX_EFFECTS;i++)
        {
            int effect = vj_tag_get_effect_any(args[0],i);
            if(vje_is_valid(effect))
            {
                vj_tag_chain_remove(args[0],i);
                veejay_msg(VEEJAY_MSG_INFO,"Stream %d: Deleted effect %s from entry %d",    
                    args[0],vje_get_description(effect), i);
            }
        }
        v->uc->chain_changed = 1;
    }
}

void vj_event_chain_entry_del(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(SAMPLE_PLAYING(v)) 
    {
        SAMPLE_DEFAULTS(args[0]);

        if(sample_exists(args[0]))
        {
            if(args[1] == -1) args[1] = sample_get_selected_entry(args[0]);
            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Chain index out of boundaries: %d", args[1]);
                return;
            }

            int effect = sample_get_effect_any(args[0],args[1]);
            if( vje_is_valid(effect)) 
            {
                sample_chain_remove(args[0],args[1]);
                v->uc->chain_changed = 1;
                veejay_msg(VEEJAY_MSG_INFO,"Sample %d: Deleted effect %s from entry %d",
                    args[0],vje_get_description(effect), args[1]);
            }
        }
    }

    if (STREAM_PLAYING(v))
    {
        STREAM_DEFAULTS(args[0]);   

        if(vj_tag_exists(args[0]))      
        {
            if(args[1] == -1) args[1] = vj_tag_get_selected_entry(args[0]);
            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Chain index out of boundaries: %d", args[1]);
                return;
            }

            int effect = vj_tag_get_effect_any(args[0],args[1]);
            if(vje_is_valid(effect))
            {
                vj_tag_chain_remove(args[0],args[1]);
                v->uc->chain_changed = 1;
                veejay_msg(VEEJAY_MSG_INFO,"Stream %d: Deleted effect %s from entry %d",    
                    args[0],vje_get_description(effect), args[1]);
            }
        }
    }
}

void vj_event_chain_entry_set_defaults(void *ptr, const char format[], va_list ap) 
{
    /* not implemented: kept so the event table entry remains valid */
}

void vj_event_chain_entry_set(void *ptr, const char format[], va_list ap)
{
    vj_event_chain_entry_preset(ptr, format, ap);
}


static int vj_event_remap_chain_index(int value, int source, int destination)
{
    if(value == source)
        return destination;
    if(value == destination)
        return source;
    return value;
}

void vj_event_chain_entry_swap(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[3];

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(v_chi(args[1]) || v_chi(args[2])) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Cannot swap FX chain entries %d and %d: index out of bounds",
                   args[1], args[2]);
        return;
    }

    if(args[1] == args[2])
        return;

    if(SAMPLE_PLAYING(v)) {
        SAMPLE_DEFAULTS(args[0]);

        if(!sample_exists(args[0])) {
            p_no_sample(args[0]);
            return;
        }

        if(!sample_chain_swap(args[0], args[1], args[2])) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Cannot swap sample %d FX chain entries %d and %d",
                       args[0], args[1], args[2]);
            return;
        }

        v->uc->chain_changed = 1;
        return;
    }

    if(STREAM_PLAYING(v)) {
        STREAM_DEFAULTS(args[0]);

        if(!vj_tag_exists(args[0])) {
            p_no_tag(args[0]);
            return;
        }

        sample_eff_chain **chain = vj_tag_get_effect_chain(args[0]);
        if(!chain || !chain[args[1]] || !chain[args[2]]) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Cannot access stream %d FX chain entries %d and %d",
                       args[0], args[1], args[2]);
            return;
        }

        sample_eff_chain *entry = chain[args[1]];
        chain[args[1]] = chain[args[2]];
        chain[args[2]] = entry;

        int type = 0;
        int fader = 0;
        int fx = 0;
        int rec = 0;
        int active = 0;
        int method = 0;
        int fade_entry = -1;
        int alpha = 0;
        vj_tag_var(args[0], &type, &fader, &fx, &rec, &active,
                   &method, &fade_entry, &alpha);
        vj_tag_set_fade_entry(args[0],
                              vj_event_remap_chain_index(fade_entry, args[1], args[2]));

        v->uc->chain_changed = 1;
        return;
    }

    p_invalid_mode();
}

void vj_event_chain_entry_select(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args,sizeof(args), NULL,0,format,ap);

    if( SAMPLE_PLAYING(v)  )
    {
        if(args[0] >= 0 && args[0] < SAMPLE_MAX_EFFECTS)
        {
            if( sample_set_selected_entry( v->uc->sample_id, args[0])) 
            {
            veejay_msg(VEEJAY_MSG_INFO,"Selected entry %d [%s]",
              sample_get_selected_entry(v->uc->sample_id), 
              vje_get_description( 
                sample_get_effect_any(v->uc->sample_id,sample_get_selected_entry(v->uc->sample_id))));
            }
        }
    }
    if ( STREAM_PLAYING(v))
    {
        if(args[0] >= 0 && args[0] < SAMPLE_MAX_EFFECTS)
        {
            if( vj_tag_set_selected_entry(v->uc->sample_id,args[0]))
            {
                veejay_msg(VEEJAY_MSG_INFO, "Selected entry %d [%s]",
                vj_tag_get_selected_entry(v->uc->sample_id),
                vje_get_description( 
                    vj_tag_get_effect_any(v->uc->sample_id,vj_tag_get_selected_entry(v->uc->sample_id))));
            }
        }   
    }
}

void vj_event_entry_up(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);
    if(SAMPLE_PLAYING(v) || STREAM_PLAYING(v))
    {
        int effect_id=-1;
        int c=-1;
        int flag=-1;

        if(SAMPLE_PLAYING(v))
        {
            c = sample_get_selected_entry(v->uc->sample_id) + args[0];
            c = ((c % SAMPLE_MAX_EFFECTS) + SAMPLE_MAX_EFFECTS) % SAMPLE_MAX_EFFECTS;
            sample_set_selected_entry( v->uc->sample_id, c);
            effect_id = sample_get_effect_any(v->uc->sample_id, c );
            flag = sample_get_chain_status(v->uc->sample_id,c);
        }
        if(STREAM_PLAYING(v))
        {
            c = vj_tag_get_selected_entry(v->uc->sample_id)+args[0];
            c = ((c % SAMPLE_MAX_EFFECTS) + SAMPLE_MAX_EFFECTS) % SAMPLE_MAX_EFFECTS;
            vj_tag_set_selected_entry(v->uc->sample_id,c);
            effect_id = vj_tag_get_effect_any(v->uc->sample_id,c);
            flag = vj_tag_get_chain_status(v->uc->sample_id,c);
        }

        veejay_msg(VEEJAY_MSG_INFO, "Entry %d has effect %s %s",
            c, vje_get_description(effect_id), (flag==0 ? "Disabled" : "Enabled"));

    }
}

void vj_event_entry_down(void *ptr, const char format[] ,va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);
    if(SAMPLE_PLAYING(v) || STREAM_PLAYING(v)) 
    {
        int effect_id=-1;
        int c = -1;
        int flag=-1;
        
        if(SAMPLE_PLAYING(v))
        {
            c = sample_get_selected_entry( v->uc->sample_id ) - args[0];
            c = ((c % SAMPLE_MAX_EFFECTS) + SAMPLE_MAX_EFFECTS) % SAMPLE_MAX_EFFECTS;
            sample_set_selected_entry( v->uc->sample_id, c);
            effect_id = sample_get_effect_any(v->uc->sample_id, c );
            flag = sample_get_chain_status(v->uc->sample_id,c);
        }
        if(STREAM_PLAYING(v))
        {
            c = vj_tag_get_selected_entry(v->uc->sample_id) - args[0];
            c = ((c % SAMPLE_MAX_EFFECTS) + SAMPLE_MAX_EFFECTS) % SAMPLE_MAX_EFFECTS;
            vj_tag_set_selected_entry(v->uc->sample_id,c);
            effect_id = vj_tag_get_effect_any(v->uc->sample_id,c);
            flag = vj_tag_get_chain_status(v->uc->sample_id,c);
        }
        veejay_msg(VEEJAY_MSG_INFO , "Entry %d has effect %s %s",
            c, vje_get_description(effect_id), (flag==0 ? "Disabled" : "Enabled"));
    }
}

void vj_event_chain_entry_set_narg_val(void *ptr,const char format[], va_list ap)
{
    int args[MAX_ARGUMENTS];
    char str[4096];
    int value = 0;
    veejay_t *v = (veejay_t*)ptr;

    veejay_memset(args,0,sizeof(int) * MAX_ARGUMENTS); 

    P_A(args,sizeof(args),str,sizeof(str),format,ap);    

    if( sscanf( str, "%d" , &value ) != 1 )
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid value" );
        return;
    }

    if(SAMPLE_PLAYING(v)) 
    {
        SAMPLE_DEFAULTS(args[0]);

        if(sample_exists(args[0]))
        {
            if(args[1] == -1) args[1] = sample_get_selected_entry(args[0]);

            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Chain index out of boundaries: %d", args[1]);
                return;
            }
    
            int effect = sample_get_effect_any(args[0], args[1]);
            int num_p   = vje_get_num_params(effect);
            if( args[2] > num_p ) {
                args[2] = num_p;
            }

            float min = vje_get_param_min_limit(effect, args[2]);
            float max = vje_get_param_max_limit(effect, args[2]);
            float val = min + (max * ((float) value / 100.0f));

            if(sample_set_effect_arg(args[0],args[1],args[2],(int) val )==-1)   
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Error setting argument %d value %d for %s",args[2],(int)val,vje_get_description(effect));
            }
            v->uc->chain_changed = 1;
        }
    }
    else if( STREAM_PLAYING(v)) 
    {
        STREAM_DEFAULTS(args[0]);

        if(vj_tag_exists(args[0])) 
        {
            if(args[1] == -1) args[1] = vj_tag_get_selected_entry(args[0]);
            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Chain index out of boundaries: %d", args[1]);
                return;
            }

            int effect = vj_tag_get_effect_any(args[0], args[1]);
            int num_p   = vje_get_num_params(effect);
            if( args[2] > num_p ) {
                args[2] = num_p;
            }

            float min = vje_get_param_min_limit(effect, args[2]);
            float max = vje_get_param_max_limit(effect, args[2]);

            float val = min + (max * ((float)value/100.0f));

            if(vj_tag_set_effect_arg(args[0],args[1],args[2],(int) val)==-1)
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Error setting argument %d value %d for %s",args[2],(int)val,vje_get_description(effect));
            }
            v->uc->chain_changed = 1;
        }
    }

}

void vj_event_chain_entry_preset(void *ptr,const char format[], va_list ap)
{
    int args[MAX_ARGUMENTS];
    char str[1024] = { 0 };
    veejay_t *v = (veejay_t*)ptr;
    int value_count = 0;

    veejay_memset(args, 0, sizeof(args));
    P_A(args, sizeof(args), str, sizeof(str), format, ap);

    char *end = str;

    while(value_count < (MAX_ARGUMENTS - 4)) {
        char *next;
        long value = strtol(end, &next, 10);

        if(end == next)
            break;

        args[4 + value_count] = (int)value;
        value_count++;
        end = next;
    }

    int real_id = args[2];
    int num_p = vje_get_num_params(real_id);

    if(num_p < 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Cannot set invalid effect %d",
                   real_id);
        return;
    }

    if(num_p > (MAX_ARGUMENTS - 4))
        num_p = MAX_ARGUMENTS - 4;

    if(value_count == 0) {
        for(int i = 0; i < num_p; i++)
            args[4 + i] = vje_get_param_default(real_id, i);
    }

    if(SAMPLE_PLAYING(v))
    {
        SAMPLE_DEFAULTS(args[0]);

        if(sample_exists(args[0]))
        {
            if(args[1] == -1)
                args[1] = sample_get_selected_entry(args[0]);

            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR,
                           "Chain index out of bounds: %d",
                           args[1]);
                return;
            }

            if(sample_chain_add(args[0], args[1], real_id, args[3]))
            {
                sample_eff_chain **chain =
                    sample_get_effect_chain(args[0]);

                if(chain && chain[args[1]])
                    chain[args[1]]->beat_param_mask =
                        SAMPLE_BEAT_PARAM_MASK_ALL;

                for(int i = 0; i < num_p; i++)
                {
                    int value = args[4 + i];

                    if(vje_is_param_value_valid(real_id, i, value) &&
                       sample_set_effect_arg(args[0],
                                             args[1],
                                             i,
                                             value) == -1)
                    {
                        veejay_msg(VEEJAY_MSG_ERROR,
                                   "Error setting argument %d value %d for %s",
                                   i,
                                   value,
                                   vje_get_description(real_id));
                    }
                }

                v->uc->chain_changed = 1;
            }
            else
            {
                veejay_msg(VEEJAY_MSG_ERROR,
                           "Cannot set effect %d on sample %d chain %d",
                           real_id,
                           args[0],
                           args[1]);
            }
        }

        return;
    }

    if(STREAM_PLAYING(v))
    {
        STREAM_DEFAULTS(args[0]);

        if(vj_tag_exists(args[0]))
        {
            if(args[1] == -1)
                args[1] = vj_tag_get_selected_entry(args[0]);

            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR,
                           "Chain index out of bounds: %d",
                           args[1]);
                return;
            }

            if(vj_tag_set_effect(args[0], args[1], real_id, args[3]))
            {
                sample_eff_chain **chain =
                    vj_tag_get_effect_chain(args[0]);

                if(chain && chain[args[1]])
                    chain[args[1]]->beat_param_mask =
                        SAMPLE_BEAT_PARAM_MASK_ALL;

                for(int i = 0; i < num_p; i++)
                {
                    int value = args[4 + i];

                    if(vje_is_param_value_valid(real_id, i, value) &&
                       vj_tag_set_effect_arg(args[0],
                                             args[1],
                                             i,
                                             value))
                    {
                        veejay_msg(VEEJAY_MSG_DEBUG,
                                   "Changed parameter %d to %d (%s)",
                                   i,
                                   value,
                                   vje_get_description(real_id));
                    }
                }

                v->uc->chain_changed = 1;
            }
            else
            {
                veejay_msg(VEEJAY_MSG_ERROR,
                           "Cannot set effect %d on stream %d chain %d",
                           real_id,
                           args[0],
                           args[1]);
            }
        }

        return;
    }

    p_invalid_mode();
}


void vj_event_chain_entry_src_toggle(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    if(SAMPLE_PLAYING(v))
    {
        int entry = sample_get_selected_entry(v->uc->sample_id);
        int src = sample_get_chain_source(v->uc->sample_id, entry);
        int cha = sample_get_chain_channel( v->uc->sample_id, entry );
        if(src == 0 ) // source is sample, toggle to stream
        {
            if(!vj_tag_exists(cha))
            {
                cha = vj_tag_highest_valid_id();
                if(cha <= 0)
                {
                    veejay_msg(VEEJAY_MSG_ERROR, "No streams to mix with");
                    return;
                }
            }
            veejay_msg(VEEJAY_MSG_DEBUG, "Switched from source Sample to Stream");
            //src = vj_tag_get_type(cha);
            src = 1;
        }
        else
        {
            if(!sample_exists(cha))
            {
                cha = sample_highest_valid_id();
                if(cha<=0)
                {
                    veejay_msg(VEEJAY_MSG_ERROR, "No samples to mix with");
                    return;
                }
            }
            veejay_msg(VEEJAY_MSG_DEBUG, "Switched from source Stream to Sample");
            src = 0;
        }
        sample_set_chain_source(v->uc->sample_id,entry,src);
        sample_set_chain_channel(v->uc->sample_id,entry,cha);
		if(v->bezerk)
	    	sample_set_resume_override( v->uc->sample_id, -1 );
        veejay_msg(VEEJAY_MSG_INFO, "Chain entry %d uses %s %d", entry,(src==VJ_TAG_TYPE_NONE ? "Sample":"Stream"), cha);
    } 

    if(STREAM_PLAYING(v))
    {
        int entry = vj_tag_get_selected_entry(v->uc->sample_id);
        int src = vj_tag_get_chain_source(v->uc->sample_id, entry);
        int cha = vj_tag_get_chain_channel( v->uc->sample_id, entry );
        char description[100];

        if(src == VJ_TAG_TYPE_NONE ) // mix sample, change to stream
        {
            if(!vj_tag_exists(cha))
            {
                cha = vj_tag_highest_valid_id();
                if(cha <= 0)
                {
                    veejay_msg(VEEJAY_MSG_ERROR, "No streams to mix with");
                    return;
                }
            }
            src = 1;
        }
        else
        {
            if(!sample_exists(cha))
            {
                cha = sample_highest_valid_id();
                if(cha<=0)
                {
                    veejay_msg(VEEJAY_MSG_ERROR, "No samples to mix with");
                    return;
                }
            }
            src = 0;
        }
        vj_tag_set_chain_source(v->uc->sample_id,entry,src);
        vj_tag_set_chain_channel(v->uc->sample_id,entry,cha);
		if( src == VJ_TAG_TYPE_NONE && v->bezerk ) {
	    	sample_set_resume_override( cha, -1 );
		}
        vj_tag_get_descriptive(cha, description);
        veejay_msg(VEEJAY_MSG_INFO, "Chain entry %d uses %s %d (%s)", entry,( src == 0 ? "Sample" : "Stream" ), cha,description);
    } 
}

void vj_event_chain_entry_source(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[3];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(SAMPLE_PLAYING(v)) 
    {
        SAMPLE_DEFAULTS(args[0]);

        if(sample_exists(args[0]))
        {
            if(args[1] == -1) args[1] = sample_get_selected_entry(args[0]);
            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Chain index out of boundaries: %d", args[1]);
                return;
            }

            int src = args[2];
            int c = sample_get_chain_channel(args[0],args[1]);
            if(src == VJ_TAG_TYPE_NONE)
            {
                if(!sample_exists(c))
                {
                    c = sample_highest_valid_id();
                    if(c<=0)
                    {
                        veejay_msg(VEEJAY_MSG_ERROR, "You should create a sample first\n");
                        return;
                    }
                }
            }
            else
            {
                if(!vj_tag_exists(c) )
                {
                    c = vj_tag_highest_valid_id();
                    if(c<=0)
                    {
                        veejay_msg(VEEJAY_MSG_ERROR, "You should create a stream first (there are none)");
                        return;
                    }
                    src = vj_tag_get_type(c);
                }
            }

            if(c > 0)
            {
               sample_set_chain_channel(args[0],args[1], c);
               sample_set_chain_source (args[0],args[1],src);
               int sample_offset = sample_get_resume(args[0]);
               int sample_speed = 0;
               if( src == VJ_TAG_TYPE_NONE ) {
					sample_speed = sample_get_speed(c);
					if( v->bezerk ) sample_set_resume_override( c, -1 );
			   }
               veejay_msg(VEEJAY_MSG_INFO, "Mixing with source (%s %d) at speed %d position %d", 
                   src == VJ_TAG_TYPE_NONE ? "sample" : "stream",c,sample_speed,sample_offset);
            }
                
        }
    }
    if(STREAM_PLAYING(v))
    {
        STREAM_DEFAULTS(args[0]);

        if(vj_tag_exists(args[0]))
        {
            if(args[1] == -1) args[1] = vj_tag_get_selected_entry(args[0]);
            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Chain index out of boundaries: %d", args[1]);
                return;
            }

            int src = args[2];
            int c = vj_tag_get_chain_channel(args[0],args[1]);

            if(src == VJ_TAG_TYPE_NONE)
            {
                if(!sample_exists(c))
                {
                    c = sample_highest_valid_id();
                    if(c<=0)
                    {
                        veejay_msg(VEEJAY_MSG_ERROR, "You should create a sample first\n");
                        return;
                    }
                }
            }
            else
            {
                if(!vj_tag_exists(c) )
                {
                    c = vj_tag_highest_valid_id();
                    if(c<=0)
                    {
                        veejay_msg(VEEJAY_MSG_ERROR, "You should create a stream first (there are none)");
                        return;
                    }
                    src = vj_tag_get_type(c);
                }
            }

            if(c > 0)
            {
               vj_tag_set_chain_channel(args[0],args[1], c);
               vj_tag_set_chain_source (args[0],args[1],src);

               int sample_speed = 1;
			   int sample_offset = 0;
			   if( src == VJ_TAG_TYPE_NONE ) {
					sample_speed = sample_get_speed(c);
					sample_offset = sample_get_resume(c);
					if(v->bezerk) sample_set_resume_override( c, -1 );
			   }

               veejay_msg(VEEJAY_MSG_INFO, "Mixing with source (%s %d) at speed %d position %d", 
                    src==VJ_TAG_TYPE_NONE ? "sample" : "stream",c,sample_speed, sample_offset);
            }   
        }
    }
}

#define clamp_channel( a, b, c ) ( ( a < b ? c : (a >= c ? b : a )))

void vj_event_chain_entry_channel_dec(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1];
    P_A(args,sizeof(args), NULL, 0,format,ap);

    if(SAMPLE_PLAYING(v))
    { 
        int entry = sample_get_selected_entry(v->uc->sample_id);
        int cha = sample_get_chain_channel(v->uc->sample_id,entry);
        int src = sample_get_chain_source(v->uc->sample_id,entry);
        int old = cha;
        if(src==VJ_TAG_TYPE_NONE)
        {   //decrease sample id
            cha = cha - args[0];
            if( sample_size() <= 0 )
            {
                veejay_msg(0, "No samples to mix with");
                return;
            }
            clamp_channel(
                cha,
                1,
                sample_highest_valid_id() );

            if( !sample_exists( cha ) )
                cha = old;
        }
        else    
        {
            cha = cha - args[0];
            if( vj_tag_size() <= 0 )
            {
                veejay_msg(0, "No streams to mix with");
                return;
            }
            clamp_channel(
                cha,
                1,
                vj_tag_highest_valid_id() );

            if( !vj_tag_exists( cha ))
                cha = old;
        }
        sample_set_chain_channel( v->uc->sample_id, entry, cha );
		if(src == VJ_TAG_TYPE_NONE && v->bezerk ) sample_set_resume_override( cha, -1 );
        
		veejay_msg(VEEJAY_MSG_INFO, "Chain entry %d uses %s %d",entry,
                (src==VJ_TAG_TYPE_NONE ? "Sample" : "Stream"),cha);
             
    }
    if(STREAM_PLAYING(v))
    {
        int entry = vj_tag_get_selected_entry(v->uc->sample_id);
        int cha   = vj_tag_get_chain_channel(v->uc->sample_id,entry);
        int src   = vj_tag_get_chain_source(v->uc->sample_id,entry);
        int old = cha;  
        char description[100];

        if(src==VJ_TAG_TYPE_NONE)
        {   //decrease sample id
            cha = cha - args[0];
            if( sample_size() <= 0 )
            {
                veejay_msg(0, "No samples to mix with");
                return;
            }
            clamp_channel(
                cha,
                1,
                sample_highest_valid_id() );
            if( !sample_exists(cha ) )
                cha = old;
        }
        else    
        {
            cha = cha - args[0];
            if( vj_tag_size() <= 0 )
            {
                veejay_msg(0, "No streams to mix with");
                return;
            }
            clamp_channel(
                cha,
                1,
                vj_tag_highest_valid_id() );
            if(! vj_tag_exists( cha ))
                cha = old;
        }

        vj_tag_set_chain_channel( v->uc->sample_id, entry, cha );
        vj_tag_get_descriptive( cha, description);
        if( src == VJ_TAG_TYPE_NONE && v->bezerk ) sample_set_resume_override( cha, -1 );
        veejay_msg(VEEJAY_MSG_INFO, "Chain entry %d uses Stream %d (%s)",entry,cha,description);
    }

}

void vj_event_chain_entry_channel_inc(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1];
    P_A(args,sizeof(args), NULL,0,format,ap);

    if(SAMPLE_PLAYING(v))
    {
        int entry = sample_get_selected_entry(v->uc->sample_id);
        int cha = sample_get_chain_channel(v->uc->sample_id,entry);
        int src = sample_get_chain_source(v->uc->sample_id,entry);
        int old = cha;
        if(src==VJ_TAG_TYPE_NONE)
        {   //decrease sample id
            cha = cha + args[0];
            if( sample_size() <= 0 )
            {
                veejay_msg(0, "No samples to mix with");
                return;
            }
            clamp_channel(
                cha,
                1,
                sample_highest_valid_id() );
            if( !sample_exists( cha ) )
                cha = old;
        }
        else    
        {
            cha = cha + args[0];
            if( vj_tag_size() <= 0 )
            {
                veejay_msg(0, "No streams to mix with");
                return;
            }
            clamp_channel(
                cha,
                1,
                vj_tag_highest_valid_id() );
            if( !vj_tag_exists(cha) )
                cha = old;
        }
    
        sample_set_chain_channel( v->uc->sample_id, entry, cha );
        if( src == VJ_TAG_TYPE_NONE && v->bezerk ) sample_set_resume_override( cha, -1 );
        veejay_msg(VEEJAY_MSG_INFO, "Chain entry %d uses %s %d",entry,
            (src==VJ_TAG_TYPE_NONE ? "Sample" : "Stream"),cha);
    }
    if(STREAM_PLAYING(v))
    {
        int entry = vj_tag_get_selected_entry(v->uc->sample_id);
        int cha   = vj_tag_get_chain_channel(v->uc->sample_id,entry);
        int src   = vj_tag_get_chain_source(v->uc->sample_id,entry);
        int old   = cha;
        char description[100];

        if(src==0)
        {   //decrease sample id
            cha = cha + args[0];
            if( sample_size() <= 0 )
            {
                veejay_msg(0, "No samples to mix with");
                return;
            }
            clamp_channel(
                cha,
                1,
                sample_highest_valid_id() );
            if( !sample_exists( cha ) )
                cha = old;
        }
        else    
        {
            cha = cha + args[0];
            if( vj_tag_size() <= 0 )
            {
                veejay_msg(0, "No streams to mix with");
                return;
            }
            clamp_channel(
                cha,
                1,
                vj_tag_highest_valid_id() );
            if( !vj_tag_exists( cha ))
                cha = old;
        }

        vj_tag_set_chain_channel( v->uc->sample_id, entry, cha );
        vj_tag_get_descriptive( cha, description);
        if( src == VJ_TAG_TYPE_NONE && v->bezerk ) sample_set_resume_override( cha, -1 );
        veejay_msg(VEEJAY_MSG_INFO, "Chain entry %d uses %s %d (%s)",entry, (src == VJ_TAG_TYPE_NONE ? "Sample" : "Stream" ),
            vj_tag_get_chain_channel(v->uc->sample_id,entry),description);
    }
}

void vj_event_chain_entry_channel(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[3];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(SAMPLE_PLAYING(v)) 
    {
        SAMPLE_DEFAULTS(args[0]);

        if(sample_exists(args[0]))
        {
            if(args[1] == -1) args[1] = sample_get_selected_entry(args[0]);
            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Chain index out of bounds: %d", args[1]);
                return;
            }

            int src = sample_get_chain_source( args[0],args[1]);
            int err = 1;
            if(src == VJ_TAG_TYPE_NONE && sample_exists(args[2]))
            {
                err = 0;
            }
            if(src != VJ_TAG_TYPE_NONE && vj_tag_exists(args[2]))
            {
                err = 0;
            }   
            if(err == 0 && sample_set_chain_channel(args[0],args[1], args[2])>= 0)  
            {
                if(src == VJ_TAG_TYPE_NONE && v->bezerk ) sample_set_resume_override( args[2], -1 );
                veejay_msg(VEEJAY_MSG_INFO, "Selected input channel (%s %d)",
                  (src == VJ_TAG_TYPE_NONE ? "sample" : "stream"),args[2]);
            }
            else
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Invalid channel (%s %d) given",
                    (src ==VJ_TAG_TYPE_NONE ? "sample" : "stream") , args[2]);
            }

        }
    }
    if(STREAM_PLAYING(v))
    {
        STREAM_DEFAULTS(args[0]);

        if(vj_tag_exists(args[0]))
        {
            if(args[1] == -1) args[1] = vj_tag_get_selected_entry(args[0]);
            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Chain index out of boundaries: %d", args[1]);
                return;
            }

            int src = vj_tag_get_chain_source(args[0],args[1]);
            int err = 1;
            if( src == VJ_TAG_TYPE_NONE && sample_exists( args[2]))
                err = 0;
            if( src != VJ_TAG_TYPE_NONE && vj_tag_exists( args[2] ))
                err = 0;

            if( err == 0 && vj_tag_set_chain_channel(args[0],args[1],args[2])>=0)
            {
                if( src == VJ_TAG_TYPE_NONE && v->bezerk ) sample_set_resume_override( args[2], -1 );
                veejay_msg(VEEJAY_MSG_INFO, "Selected input channel (%s %d)",
                (src==VJ_TAG_TYPE_NONE ? "sample" : "stream"), args[2]);
            }
            else
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Invalid channel (%s %d) given",
                    (src ==VJ_TAG_TYPE_NONE ? "sample" : "stream") , args[2]);
            }
        }
    }
}

void vj_event_chain_entry_srccha(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[4];
    P_A(args,sizeof(args), NULL,0,format,ap);

    if(SAMPLE_PLAYING(v)) 
    {
        SAMPLE_DEFAULTS(args[0]);

        if(sample_exists(args[0]))
        {
            if(args[1] == -1) args[1] = sample_get_selected_entry(args[0]);
            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Chain index out of boundaries: %d", args[1]);
                return;
            }

            int source = args[2];
            int channel_id = args[3];
            int err = 1;
            if( source == VJ_TAG_TYPE_NONE && sample_exists(channel_id))
                err = 0;
            if( source != VJ_TAG_TYPE_NONE && vj_tag_exists(channel_id))
                err = 0;

    
            if( err == 0 &&
                sample_set_chain_source(args[0],args[1],source)!=-1 &&
                sample_set_chain_channel(args[0],args[1],channel_id) != -1)
            {
                veejay_msg(VEEJAY_MSG_INFO, "Selected input channel (%s %d) to mix in",
                    (source == VJ_TAG_TYPE_NONE ? "sample" : "stream") , channel_id);
                if( source != VJ_TAG_TYPE_NONE ) {
                    int slot = sample_has_cali_fx( args[0]);//@sample
                    if( slot >= 0 ) {
                        sample_cali_prepare( args[0],slot,channel_id);
                        veejay_msg(VEEJAY_MSG_DEBUG, "Using calibration data of stream %d",channel_id);
                    }
                }
				else if( v->bezerk ) {
		    		sample_set_resume_override( channel_id, -1 );
				}
            }
            else
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Invalid channel (%s %d) given",
                    (source ==VJ_TAG_TYPE_NONE ? "sample" : "stream") , args[2]);
            }
        }
    }
    if(STREAM_PLAYING(v))
    {
        STREAM_DEFAULTS(args[0]);

        if(vj_tag_exists(args[0])) 
        {
            if(args[1] == -1) args[1] = vj_tag_get_selected_entry(args[0]);
        
            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Chain index out of boundaries: %d", args[1]);
                return;
            }

            int source = args[2];
            int channel_id = args[3];
            int err = 1;
            if( source == VJ_TAG_TYPE_NONE && sample_exists(channel_id))
                err = 0;
            if( source != VJ_TAG_TYPE_NONE && vj_tag_exists(channel_id))
                err = 0;

            //@ if there is CALI in FX chain,
            //@ call cali_prepare and pass channel id

                
            if( err == 0 &&
                vj_tag_set_chain_source(args[0],args[1],source)!=-1 &&
                vj_tag_set_chain_channel(args[0],args[1],channel_id) != -1)
            {
                veejay_msg(VEEJAY_MSG_INFO, "Selected input channel (%s %d) to mix in",
                    (source == VJ_TAG_TYPE_NONE ? "sample" : "stream") , channel_id);
                
                if( source != VJ_TAG_TYPE_NONE ) {
                    int slot = vj_tag_has_cali_fx( args[0]);
                    if( slot >= 0 ) {
                        vj_tag_cali_prepare( args[0],slot, channel_id);
                    }
                }
				else if ( v->bezerk ) {
					sample_set_resume_override( channel_id, -1 );
				}
            }
            else
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Invalid channel (%s %d) given",
                    (source ==VJ_TAG_TYPE_NONE ? "sample" : "stream") , args[2]);
            }
        }   
    }

}


void vj_event_chain_arg_inc(void *ptr, const char format[], va_list ap) 
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(SAMPLE_PLAYING(v)) 
    {
        int c = sample_get_selected_entry(v->uc->sample_id);
        int effect = sample_get_effect_any(v->uc->sample_id, c);
        int val = sample_get_effect_arg(v->uc->sample_id,c,args[0]);
        if ( vje_is_valid( effect  ) )
        {
            const char *effect_descr = vje_get_description(effect);
            const char *effect_param_descr = vje_get_param_description(effect,args[0]);
            int tval = val + args[1];
            if( tval > vje_get_param_max_limit( effect,args[0] ) )
                tval = vje_get_param_min_limit( effect,args[0]);
            else
                if( tval < vje_get_param_min_limit( effect,args[0] ) )
                    tval = vje_get_param_max_limit( effect,args[0] );
            if(sample_set_effect_arg( v->uc->sample_id, c,args[0],tval)!=-1 )
            {
                if(!v->log_suppression)
                    veejay_msg(VEEJAY_MSG_INFO,"Set \"%s\" parameter %d \"%s\" value %d",effect_descr, args[0], effect_param_descr, tval);
            }
        }
    }

    if(STREAM_PLAYING(v)) 
    {
        int c = vj_tag_get_selected_entry(v->uc->sample_id);
        int effect = vj_tag_get_effect_any(v->uc->sample_id, c);
        int val = vj_tag_get_effect_arg(v->uc->sample_id, c, args[0]);

        const char *effect_descr = vje_get_description(effect);
        const char *effect_param_descr = vje_get_param_description(effect,args[0]);
        int tval = val + args[1];

        if( tval > vje_get_param_max_limit( effect,args[0] ))
            tval = vje_get_param_min_limit( effect,args[0] );
        else
            if( tval < vje_get_param_min_limit( effect,args[0] ))
                tval = vje_get_param_max_limit( effect,args[0] );

        if(vj_tag_set_effect_arg(v->uc->sample_id, c, args[0], tval) )
        {
            if(!v->log_suppression)
                veejay_msg(VEEJAY_MSG_INFO,"Set \"%s\" parameter %d \"%s\" value %d",effect_descr, args[0], effect_param_descr, tval );
        }
    }
}

void vj_event_chain_entry_set_arg_val(void *ptr, const char format[], va_list ap)
{
    int args[4];
    veejay_t *v = (veejay_t*)ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);
    
    if(SAMPLE_PLAYING(v)) 
    {
        SAMPLE_DEFAULTS(args[0]);

        if(sample_exists(args[0]))
        {
            if(args[1] == -1) args[1] = sample_get_selected_entry(args[0]);
            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Chain index out of boundaries: %d", args[1]);
                return;
            }

            int effect = sample_get_effect_any( args[0], args[1] );
            const char *effect_descr = vje_get_description(effect);
            const char *effect_param_descr = vje_get_param_description(effect,args[2]);
            if( vje_is_param_value_valid(effect,args[2],args[3]) )
            {
                if(sample_set_effect_arg( args[0], args[1], args[2], args[3])) {
                    veejay_msg(VEEJAY_MSG_INFO, "Set \"%s\" parameter %d \"%s\" to %d on Entry %d of Sample %d",
                               effect_descr, args[2], effect_param_descr, args[3],args[1],args[0]);
                }
            }
            else
            {
                veejay_msg(VEEJAY_MSG_ERROR, " \"%s\"  parameter %d \"%s\" with value %d invalid for Chain Entry %d of Sample %d",
                           effect_descr, args[2], effect_param_descr, args[3], args[1], args[0] );
            }
        } else { veejay_msg(VEEJAY_MSG_ERROR, "Sample %d does not exist", args[0]); }
    }
    if(STREAM_PLAYING(v))
    {
        STREAM_DEFAULTS(args[0]);

        if(vj_tag_exists(args[0]))
        {
            if(args[1] == -1) args[1] = vj_tag_get_selected_entry(args[0]);
            if(v_chi(args[1]))
            {
                veejay_msg(VEEJAY_MSG_ERROR, "Chain index out of boundaries: %d", args[1]);
                return;
            }

            int effect = vj_tag_get_effect_any(args[0],args[1] );
            const char *effect_descr = vje_get_description(effect);
            const char *effect_param_descr = vje_get_param_description(effect,args[2]);
            if ( vje_is_param_value_valid( effect,args[2],args[3] ) )
            {
                if(vj_tag_set_effect_arg(args[0],args[1],args[2],args[3])) {
                    veejay_msg(VEEJAY_MSG_INFO,"Set \"%s\" parameter %d \"%s\" to %d on Entry %d of Stream %d",
                               effect_descr, args[2], effect_param_descr, args[3],args[2],args[1]);
                }
            }
            else {
                veejay_msg(VEEJAY_MSG_ERROR, "\"%s\" parameter %d \"%s\" with value %d for Chain Entry %d invalid for Stream %d",
                           effect_descr, args[2], effect_param_descr, args[3], args[1],args[0]);
            }
        }
        else {
            veejay_msg(VEEJAY_MSG_ERROR,"Stream %d does not exist", args[0]);
        }
    }
}

static editlist *vj_event_el_edit_target(veejay_t *v, const char *operation)
{
    editlist *el = NULL;

    if(SAMPLE_PLAYING(v)) {
        if(!sample_usable_edl(v->uc->sample_id)) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Cannot %s: this sample type has no editable EDL",
                       operation);
            return NULL;
        }
        el = sample_get_editlist(v->uc->sample_id);
    }
    else if(PLAIN_PLAYING(v)) {
        el = v->edit_list;
    }
    else {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Cannot %s the EDL in stream playback mode",
                   operation);
        return NULL;
    }

    if(!el) {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot %s: no Edit List", operation);
        return NULL;
    }

    return el;
}

static int vj_event_el_inclusive_range_valid(editlist *el,
                                              int start,
                                              int end,
                                              const char *operation)
{
    if(!el || el->is_empty || !el->frame_list || el->video_frames <= 0 ||
       start < 0 || end < start || (uint64_t)end >= (uint64_t)el->video_frames)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Invalid inclusive range for %s: %d-%d; valid range is 0-%llu",
                   operation,
                   start,
                   end,
                   (unsigned long long)((el && el->video_frames > 0) ?
                                        el->video_frames - 1 : 0));
        return 0;
    }

    return 1;
}

static void vj_event_el_sync_after_mutation(veejay_t *v, editlist *el)
{
    if(!v || !el)
        return;

    if(SAMPLE_PLAYING(v)) {
        const int end = el->is_empty ? 0 : (int)el->total_frames;
        sample_set_startframe(v->uc->sample_id, 0);
        sample_set_endframe(v->uc->sample_id, end);
        constrain_sample(v, v->uc->sample_id);
    }
}

void vj_event_el_cut(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    editlist *el = vj_event_el_edit_target(v, "cut");
    if(!el || !vj_event_el_inclusive_range_valid(el, args[0], args[1], "cut"))
        return;

    if(veejay_edit_cut(v, el, args[0], args[1])) {
        vj_event_el_sync_after_mutation(v, el);
        veejay_msg(VEEJAY_MSG_INFO,
                   "Cut inclusive EDL range %d-%d into the clipboard",
                   args[0],
                   args[1]);
    }
}

void vj_event_el_copy(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    editlist *el = vj_event_el_edit_target(v, "copy");
    if(!el || !vj_event_el_inclusive_range_valid(el, args[0], args[1], "copy"))
        return;

    if(veejay_edit_copy(v, el, args[0], args[1])) {
        veejay_msg(VEEJAY_MSG_INFO,
                   "Copied inclusive EDL range %d-%d into the clipboard",
                   args[0],
                   args[1]);
    }
}

void vj_event_el_del(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    editlist *el = vj_event_el_edit_target(v, "delete from");
    if(!el || !vj_event_el_inclusive_range_valid(el, args[0], args[1], "delete"))
        return;

    if(veejay_edit_delete(v, el, args[0], args[1])) {
        vj_event_el_sync_after_mutation(v, el);
        veejay_msg(VEEJAY_MSG_INFO,
                   "Deleted inclusive EDL range %d-%d",
                   args[0],
                   args[1]);
    }
}

void vj_event_el_crop(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    editlist *el = vj_event_el_edit_target(v, "crop");
    if(!el || !vj_event_el_inclusive_range_valid(el, args[0], args[1], "crop"))
        return;

    const int keep_start = args[0];
    const int keep_end = args[1];
    int ok = 1;

    if(keep_start > 0)
        ok = veejay_edit_delete(v, el, 0, keep_start - 1);

    const long retained_end = (long)keep_end - (long)keep_start;
    if(ok && retained_end < (long)el->total_frames)
        ok = veejay_edit_delete(v, el, retained_end + 1, (long)el->total_frames);

    if(!ok) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Unable to crop EDL to inclusive range %d-%d",
                   keep_start,
                   keep_end);
        return;
    }

    vj_event_el_sync_after_mutation(v, el);
    veejay_set_frame(v, 0);
    veejay_msg(VEEJAY_MSG_INFO,
               "Cropped EDL to inclusive range %d-%d (%ld frames)",
               keep_start,
               keep_end,
               el->video_frames);
}

void vj_event_el_paste_at(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    editlist *el = vj_event_el_edit_target(v, "paste into");
    if(!el)
        return;

    const long max_destination = el->is_empty ? 0 : el->video_frames;
    if(args[0] < 0 || (long)args[0] > max_destination) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Paste position %d is outside insertion range 0-%ld",
                   args[0],
                   max_destination);
        return;
    }

    if(veejay_edit_paste(v, el, args[0])) {
        vj_event_el_sync_after_mutation(v, el);
        veejay_msg(VEEJAY_MSG_INFO,
                   "Pasted EDL clipboard at insertion position %d",
                   args[0]);
    }
}

void vj_event_el_move_range(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[3];
    long final_start;
    long length;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    editlist *el = vj_event_el_edit_target(v, "move within");
    if(!el || !vj_event_el_inclusive_range_valid(el, args[0], args[1], "move"))
        return;

    if(args[2] < 0 || (long)args[2] > el->video_frames) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Move insertion boundary %d is outside range 0-%ld",
                   args[2], el->video_frames);
        return;
    }

    length = (long)args[1] - (long)args[0] + 1;
    if(args[2] < args[0])
        final_start = args[2];
    else if(args[2] > args[1] + 1)
        final_start = (long)args[2] - length;
    else
        final_start = args[0];

    if(veejay_edit_move(v, el, args[0], args[1], args[2])) {
        vj_event_el_sync_after_mutation(v, el);
        veejay_set_frame(v, final_start);
        veejay_msg(VEEJAY_MSG_INFO,
                   "Moved inclusive EDL range %d-%d to insertion boundary %d",
                   args[0], args[1], args[2]);
    }
}

void vj_event_el_save_editlist(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    char str[1024];
    int args[2];

    P_A(args, sizeof(args), str, sizeof(str), format, ap);

    if(STREAM_PLAYING(v)) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Cannot save an Edit List in stream playback mode");
        return;
    }

    if(!PLAIN_PLAYING(v) && !SAMPLE_PLAYING(v)) {
        p_invalid_mode();
        return;
    }

    if(veejay_save_all(v, str, args[0], args[1]))
        veejay_msg(VEEJAY_MSG_INFO, "Saved EditList as %s", str);
    else
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to save EditList as %s", str);
}

void vj_event_el_load_editlist(void *ptr, const char format[], va_list ap)
{
    veejay_msg(VEEJAY_MSG_ERROR, "EditList: Load not implemented");
}


void vj_event_el_add_video(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int start = -1;
    char str[1024];
    P_A(NULL,0,str,sizeof(str),format,ap);

    if(SAMPLE_PLAYING(v))
    {
        if( !sample_usable_edl( v->uc->sample_id ))
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Cannot append video to a picture sample");
            return;
        }
    }

    if ( veejay_edit_addmovie(v,v->current_edit_list,str,start ))
        veejay_msg(VEEJAY_MSG_INFO, "Added video file %s to EditList",str); 
    else
        veejay_msg(VEEJAY_MSG_INFO, "Unable to add file %s to EditList",str); 
}

void vj_event_el_add_video_sample(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    char str[1024];
    int args[2];
    P_A(args,sizeof(args),str,sizeof(str),format,ap);

    int new_sample_id = args[0];
    if(new_sample_id == 0 )
    {
        veejay_msg(VEEJAY_MSG_INFO, "Create new sample from %s",
            str );
    }
    else
    {
        veejay_msg(VEEJAY_MSG_INFO, "Append %s to current sample",
            str );
    }
    new_sample_id = veejay_edit_addmovie_sample(v,str,new_sample_id );
    if(new_sample_id <= 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to open %s", str );
        new_sample_id = 0;
    }
}

void vj_event_tag_del(void *ptr, const char format[] , va_list ap ) 
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);
    
    if(STREAM_PLAYING(v) && v->uc->sample_id == args[0])
    {
        veejay_msg(VEEJAY_MSG_INFO,"Cannot delete stream while playing");
    }
    else 
    {
        if(vj_tag_exists(args[0]))  
        {
            vj_event_cancel_transition_target(v,
                                              VJ_PLAYBACK_MODE_TAG,
                                              args[0]);
            int i;
            for( i = 0; i < MAX_SEQUENCES ; i ++ ) {
                if( v->seq->samples[i].sample_id == args[0] && v->seq->samples[i].type != 0 ) {
                    v->seq->samples[i].sample_id = 0;
                    v->seq->samples[i].type = 0;
                }
            }

            if(vj_tag_del(args[0],0))
            {
                veejay_msg(VEEJAY_MSG_INFO, "Deleted stream %d", args[0]);
                vj_tag_verify_delete( args[0], 1 );
            }
        }   
    }
}

void vj_event_tag_toggle(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);
    if(STREAM_PLAYING(v))
    {
        int active = vj_tag_get_active(v->uc->sample_id);
        vj_tag_set_active( v->uc->sample_id, !active);
        veejay_msg(VEEJAY_MSG_INFO, "Stream is %s", (vj_tag_get_active(v->uc->sample_id) ? "active" : "disabled"));
    }
}

void    vj_event_tag_new_generator( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    char str[255];
    int args[2];
    P_A(args,sizeof(args),str,sizeof(str),format,ap);

    int id = veejay_create_tag(v, VJ_TAG_TYPE_GENERATOR, str, v->nstreams,0,args[0]);

    if( id <= 0 ) {
        veejay_msg(0,"Error launching plugin '%s'", str );
    }
}

#ifdef USE_GDK_PIXBUF
void vj_event_tag_new_picture(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    char str[255];
    P_A(NULL,0,str,sizeof(str),format,ap);

    int id = veejay_create_tag(v, VJ_TAG_TYPE_PICTURE, str, v->nstreams,0,0);

    if(id <= 0 )
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to create new Picture stream");
}
#endif

#ifdef SUPPORT_READ_DV2
void    vj_event_tag_new_dv1394(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(args[0] == -1) args[0] = 63;
    veejay_msg(VEEJAY_MSG_DEBUG, "Try channel %d", args[0]);
    int id = veejay_create_tag(v, VJ_TAG_TYPE_DV1394, "/dev/dv1394", v->nstreams,0, args[0]);
    if( id <= 0)
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to create new DV1394 stream");
}
#endif

void    vj_event_v4l_blackframe( void *ptr, const char format[] , va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;

    int args[4];
    P_A(args,sizeof(args),NULL,0,format,ap);
    
    int id = args[0];
    if( id == 0 ) {
        if( STREAM_PLAYING(v) )
            id = v->uc->sample_id;
    }

    if( id == 0 ) {
        return;
    }

    if( args[1] == 0 ) {
        vj_tag_drop_blackframe(id);
    } else {
        vj_tag_grab_blackframe(id, args[1], args[2],args[3]);
    }
}

void    vj_event_cali_write_file( void *ptr, const char format[], va_list ap)
{
    char str[1024];
    int args[2];
    veejay_t *v = (veejay_t*) ptr;

    P_A(args,sizeof(args),str,sizeof(str),format,ap);

    int id = args[0];
    if( id == 0 ) {
        if(STREAM_PLAYING(v))
            id = v->uc->sample_id;
    }
    if( vj_tag_exists( id ) ){
        if(vj_tag_cali_write_file( id, str, v->current_edit_list )) {
            veejay_msg(VEEJAY_MSG_INFO, "Saved calibration file to %s", str );
        } 
    }
    else {
      p_no_tag(id);
    }
}

void    vj_event_stream_new_clone( void *ptr, const char format[], va_list ap )
{
    int args[1];
    veejay_t *v = (veejay_t*) ptr;

    P_A(args,sizeof(args),NULL,0,format,ap);
    STREAM_DEFAULTS(args[0]);

    if(!vj_tag_exists(args[0])) {
        p_no_tag(args[0]);
        return;
    }

    int id = veejay_create_tag(v, VJ_TAG_TYPE_CLONE, NULL, v->nstreams, args[0], args[0]);

    if(id <= 0)
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to create a clone of stream %d", args[0]);
    else
        veejay_msg(VEEJAY_MSG_INFO, "Created stream %d as a clone of stream %d", id, args[0]);
}

void    vj_event_stream_new_cali( void *ptr, const char format[], va_list ap)
{
    char str[1024];
    int args[2];
    veejay_t *v = (veejay_t*) ptr;

    P_A(args,sizeof(args),str,sizeof(str),format,ap);


    int id = veejay_create_tag(
            v, VJ_TAG_TYPE_CALI, 
            str, 
            v->nstreams, 
            0,0);
    if(id > 0 )
        v->nstreams++;

    if( id <= 0 )
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to create load calibration file '%s'",str);
    else    
        veejay_msg(VEEJAY_MSG_INFO, "Loaded calibration file to Stream %d",id );


}

void vj_event_tag_new_avformat(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;

    char input[1024];
    P_A(NULL,0, input,sizeof(input),format,ap);

    int id = vj_tag_new(VJ_TAG_TYPE_AVFORMAT, input, v->nstreams,
                v->edit_list,
                v->pixel_format,
                -1,
                -1,
                v->settings->composite );

        if(id > 0 )
            v->nstreams++;

    if( id <= 0 )
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to create new video stream ");
}

void vj_event_tag_new_v4l(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    char filename[255];
    P_A(args,sizeof(args),NULL,0,format,ap);

    snprintf(filename,sizeof(filename), "video%d", args[0]);

    int id = vj_tag_new(VJ_TAG_TYPE_V4L,
                filename,
                v->nstreams,
                v->edit_list,
                v->pixel_format,
                args[1],
                args[0],
                v->settings->composite );

    if(id > 0 )
        v->nstreams++;

    if( id <= 0 )
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to create new Video4Linux stream ");
}

static int vj_event_unicast_host_matches(const char *a, const char *b)
{
    const int a_loopback = a &&
        (strcasecmp(a, "localhost") == 0 ||
         strcmp(a, "127.0.0.1") == 0 ||
         strcmp(a, "::1") == 0);
    const int b_loopback = b &&
        (strcasecmp(b, "localhost") == 0 ||
         strcmp(b, "127.0.0.1") == 0 ||
         strcmp(b, "::1") == 0);

    if(!a || !b)
        return 0;
    return strcasecmp(a, b) == 0 || (a_loopback && b_loopback);
}

static int vj_event_find_unicast_stream(const char *hostname, int port)
{
    int highest;

    if(!hostname || !hostname[0] || port <= 0)
        return 0;

    highest = vj_tag_highest();
    for(int id = 1; id <= highest; id++) {
        vj_tag *tag;

        if(!vj_tag_exists(id) || vj_tag_get_type(id) != VJ_TAG_TYPE_NET)
            continue;

        tag = vj_tag_get(id);
        if(tag && tag->video_channel == port &&
           vj_event_unicast_host_matches(tag->source_name, hostname))
            return id;
    }

    return 0;
}

void vj_event_tag_new_net(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;

    char str[255];
    int args[2];

    P_A(args,sizeof(args), str, sizeof(str), format,ap);

    if(v->instance_role == VJ_INSTANCE_ROLE_OUTPUT) {
        if(!veejay_output_switch_source(v, str, args[0]))
            veejay_msg(VEEJAY_MSG_ERROR,
                       "[OUTPUT] Unable to switch to unicast video source %s:%d",
                       str, args[0]);
        return;
    }

    if( strncasecmp( str, "localhost",9 ) == 0 || strncasecmp( str, "127.0.0.1",9 ) == 0 )
    {
        if( args[0] == v->uc->port )
        {   
            veejay_msg(0, "Try another port number, I am listening on this one");
            return;
        }
    }

    int existing_id = vj_event_find_unicast_stream(str, args[0]);
    if(existing_id > 0) {
        vj_tag_set_last_tag(existing_id);
        veejay_msg(VEEJAY_MSG_INFO,
                   "Reusing existing unicast stream %d for %s:%d",
                   existing_id,
                   str,
                   args[0]);
        return;
    }
    
    int id = veejay_create_tag(v, VJ_TAG_TYPE_NET, str, v->nstreams, args[0],0);

    if(id <= 0)
        veejay_msg(VEEJAY_MSG_ERROR, "Failed to create unicast stream");
}

void vj_event_tag_new_mcast(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;

    char str[255];
    int args[3];

    P_A(args,sizeof(args), str,sizeof(str), format,ap);

    int id = veejay_create_tag(v, VJ_TAG_TYPE_MCAST, str, v->nstreams, args[0],0);

    if( id <= 0)
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to create new multicast stream");

}



void vj_event_tag_new_color(void *ptr, const char format[], va_list ap)
{
    veejay_t *v= (veejay_t*) ptr;
    int args[4];
    P_A(args,sizeof(args),NULL,0,format,ap);

    int i;
    for(i = 0 ; i < 3; i ++ )
        CLAMPVAL( args[i] );

    
    int id =  vj_tag_new( VJ_TAG_TYPE_COLOR, NULL, -1, v->edit_list,v->pixel_format, -1,0 , v->settings->composite);
    if(id > 0)
    {
        vj_tag_set_stream_color( id, args[0],args[1],args[2] );
    }   

    if( id <= 0 )
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to create new solid color stream");

}

void vj_event_tag_new_y4m(void *ptr, const char format[], va_list ap)
{
    veejay_t *v= (veejay_t*) ptr;
    char str[255];
    P_A(NULL,0, str,sizeof(str), format,ap);
    int id  = veejay_create_tag(v, VJ_TAG_TYPE_YUV4MPEG, str, v->nstreams,0,0);

    if( id <= 0 )
        veejay_msg(VEEJAY_MSG_INFO, "Unable to create new Yuv4mpeg stream");
}
void vj_event_v4l_set_brightness(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args), NULL,0,format,ap);
    
    STREAM_DEFAULTS(args[0]);
    
    if(vj_tag_exists(args[0]) && STREAM_PLAYING(v))
    {
        if(vj_tag_set_brightness(args[0],args[1]))
        {
            veejay_msg(VEEJAY_MSG_DEBUG,"Set brightness to %d",args[1]);
        }
    }
    
}

void    vj_event_vp_proj_toggle(void *ptr, const char format[],va_list ap )
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1] = { -1 };
    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!v->composite) {
        veejay_msg(0, "No viewport active");
        return;
    }

    const int current = composite_get_status(v->composite) ? 1 : 0;
    const int mode = (args[0] < 0) ? !current : (args[0] ? 1 : 0);
    composite_set_status(v->composite, mode);

    veejay_msg(VEEJAY_MSG_INFO,
               "Projection transform is now %s on startup",
               mode ? "active" : "inactive");
}

void    vj_event_vp_stack( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!v->composite) {
        veejay_msg(0, "No viewport active");
        return;
    }

    int mode;
    if(args[1] == 1)
        mode = (v->settings->composite == 1) ? 0 : 1;
    else
        mode = args[0] ? 1 : 0;

    if(v->settings->composite == 2 && mode != 2) {
        composite_set_ui(v->composite, 0);
        if(v->use_osd == 3)
            v->use_osd = 0;
    }

    v->settings->composite = mode;
    veejay_msg(VEEJAY_MSG_INFO,
               "Live projection is %s", mode ? "enabled" : "disabled");
}

void    vj_event_vp_set_points( void *ptr, const char format[], va_list ap )
{
    int args[4];
    veejay_t *v = (veejay_t*)ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(!v->composite) {
        veejay_msg(0, "No viewport active");
        return;
    }

    void *viewport = composite_get_vp(v->composite);

    if(args[0] == 0) {
        if(!viewport_mesh_set_grid(viewport, args[2], args[3])) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Invalid viewport mesh grid %dx%d", args[2], args[3]);
            return;
        }
        veejay_msg(VEEJAY_MSG_INFO,
                   "Viewport mesh grid set to %dx%d", args[2], args[3]);
        return;
    }

    const int point_count = viewport_mesh_point_count(viewport);
    if(args[0] < 1 || args[0] > point_count) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Invalid viewport mesh point %d, expected 1-%d",
                   args[0], point_count);
        return;
    }
    if(args[1] == 0) {
        if(!viewport_mesh_select_point(viewport, args[0])) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Unable to select viewport mesh point %d", args[0]);
            return;
        }
        return;
    }

    if(args[1] < 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "Scale must be zero or greater");
        return;
    }

    if(!viewport_mesh_set_point_scaled(viewport,
                                       args[0], args[1], args[2], args[3])) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Unable to set viewport mesh point %d", args[0]);
        return;
    }
}

void vj_event_vp_get_points(void *ptr, const char format[], va_list ap)
{
    (void)format;
    (void)ap;

    veejay_t *v = (veejay_t*)ptr;
    if(!v || !v->composite) {
        if(v)
            SEND_MSG(v, "00000000");
        return;
    }

    void *viewport = composite_get_vp(v->composite);
    viewport_mesh_state_t state;
    if(!viewport_mesh_get_state(viewport, &state) || state.point_count <= 0) {
        SEND_MSG(v, "00000000");
        return;
    }

    const int scale = 10000;
    const size_t body_capacity = 256u + ((size_t)state.point_count * 32u);
    char *body = (char*)vj_malloc(body_capacity);
    if(!body) {
        SEND_MSG(v, "00000000");
        return;
    }

    int written = snprintf(body, body_capacity,
                           "VPM1 %d %d %d %d %d %d %d %d %d %d %d %d %d %d",
                           composite_get_ui(v->composite) ? 1 : 0,
                           composite_get_status(v->composite) ? 1 : 0,
                           v->settings->composite,
                           state.columns, state.rows,
                           state.selected_point, state.point_count,
                           state.output_width, state.output_height,
                           state.source_x, state.source_y,
                           state.source_width, state.source_height,
                           scale);
    if(written < 0 || (size_t)written >= body_capacity) {
        free(body);
        SEND_MSG(v, "00000000");
        return;
    }

    size_t used = (size_t)written;
    for(int point = 1; point <= state.point_count; point++) {
        int x = 0;
        int y = 0;
        if(!viewport_mesh_get_point_scaled(viewport, point, scale, &x, &y)) {
            free(body);
            SEND_MSG(v, "00000000");
            return;
        }

        written = snprintf(body + used, body_capacity - used, " %d %d", x, y);
        if(written < 0 || (size_t)written >= body_capacity - used) {
            free(body);
            SEND_MSG(v, "00000000");
            return;
        }
        used += (size_t)written;
    }

    char *packet = (char*)vj_malloc(used + 9u);
    if(!packet) {
        free(body);
        SEND_MSG(v, "00000000");
        return;
    }

    snprintf(packet, used + 9u, "%08zu%s", used, body);
    SEND_MSG(v, packet);
    free(packet);
    free(body);
}

void    vj_event_v4l_get_info(void *ptr, const char format[] , va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    STREAM_DEFAULTS(args[0]);

    char send_msg[128];
    char message[125];

    snprintf(send_msg, sizeof(send_msg), "000");

    if(vj_tag_exists(args[0]))
    {
        int values[21];
        veejay_memset(values,0,sizeof(values));
        if(vj_tag_get_v4l_properties( args[0], values )) 
        {
            snprintf(message,sizeof(message), "%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d",
                values[0],values[1],values[2],values[3],values[4],values[5],values[6],values[7],values[8],values[9],
                values[10],values[11],values[12],values[13],values[14],values[15],values[16],values[17],values[18],values[19],values[20]    );
            FORMAT_MSG(send_msg, message);
        }
    }

    SEND_MSG( v,send_msg );
}

void vj_event_v4l_set_contrast(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args), NULL,0,format,ap);

    STREAM_DEFAULTS(args[0]);

    if(vj_tag_exists(args[0]) && STREAM_PLAYING(v))
    {
        if(vj_tag_set_contrast(args[0],args[1]))
        {
            veejay_msg(VEEJAY_MSG_DEBUG,"Set contrast to %d",args[1]);
        }
    }
}

void vj_event_v4l_set_white(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    STREAM_DEFAULTS(args[0]);

    if(vj_tag_exists(args[0]) && STREAM_PLAYING(v))
    {
        if(vj_tag_set_white(args[0],args[1]))
        {
            veejay_msg(VEEJAY_MSG_DEBUG,"Set whiteness to %d",args[1]);
        }
    }

}
void vj_event_v4l_set_saturation(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    STREAM_DEFAULTS(args[0]);

    if(vj_tag_exists(args[0]) && STREAM_PLAYING(v))
    {
#ifdef HAVE_V4L2 
        uint32_t v4l_ctrl_id = v4l2_get_property_id( "saturation" );
        if(v4l_ctrl_id == 0 ) {
            veejay_msg(0,"Invalid v4l2 property name 'saturation'" );
            return;
        }
        if(!vj_tag_v4l_set_control( args[0], v4l_ctrl_id, args[1] ) ) {
            veejay_msg(VEEJAY_MSG_DEBUG,"Not a valid video4linux device: %d", args[0] );
        }       
#endif
    }
}

void vj_event_v4l_set_color(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    STREAM_DEFAULTS(args[0]);

    if(vj_tag_exists(args[0]) && STREAM_PLAYING(v))
    {
        if(vj_tag_set_color(args[0],args[1]))
        {
            veejay_msg(VEEJAY_MSG_DEBUG,"Set color to %d",args[1]);
        }
    }

}

void vj_event_v4l_set_property( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    char str[255];
#ifdef HAVE_V4L2 
    P_A(args,sizeof(args),str,sizeof(str),format,ap);

    STREAM_DEFAULTS(args[0]);

    if(strcmp(str, "exposure") == 0) {
        if(!vj_tag_v4l_set_exposure(args[0], args[1]))
            veejay_msg(VEEJAY_MSG_DEBUG, "Exposure control is not available on stream %d", args[0]);
        return;
    }

    uint32_t v4l_ctrl_id = v4l2_get_property_id( str );
    if(v4l_ctrl_id == 0 ) {
        veejay_msg(VEEJAY_MSG_DEBUG,"Invalid v4l2 property name '%s'",str );
        return;
    }
    if(!vj_tag_v4l_set_control( args[0], v4l_ctrl_id, args[1] ) ) {
        veejay_msg(VEEJAY_MSG_DEBUG,"Not a valid video4linux device: %d", args[0] );
    }       
    else {
        veejay_msg(VEEJAY_MSG_DEBUG,"Set %s to %d", str, args[1] );
    }
#endif
}

void vj_event_v4l_set_hue(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    STREAM_DEFAULTS(args[0]);

    if(vj_tag_exists(args[0]) && STREAM_PLAYING(v))
    {
        if(vj_tag_set_hue(args[0],args[1]))
        {
            veejay_msg(VEEJAY_MSG_DEBUG,"Set hue to %d",args[1]);
        }
    }
}

void    vj_event_viewport_frontback(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1] = { -1 };
    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!v->composite) {
        veejay_msg(VEEJAY_MSG_ERROR, "No viewport active");
        return;
    }

    const int current =
        (v->settings->composite == 2 && composite_get_ui(v->composite)) ? 1 : 0;

    if(args[0] == 3) {
        if(!composite_reset_port_configuration(v->composite)) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Unable to reset viewport configuration for port %d",
                       v->uc->port);
            return;
        }
        composite_set_ui(v->composite, 0);
        composite_set_status(v->composite, 0);
        v->settings->composite = 0;
        if(v->use_osd == 3)
            v->use_osd = 0;
        veejay_msg(VEEJAY_MSG_INFO,
                   "Viewport reset to identity for port %d",
                   v->uc->port);
        return;
    }

    if(args[0] == 2) {
        if(!composite_save_port_configuration(v->composite, 1)) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Unable to save viewport configuration for port %d",
                       v->uc->port);
            return;
        }

        composite_set_ui(v->composite, 0);
        composite_set_status(v->composite, 1);
        v->settings->composite = 1;
        if(v->use_osd == 3)
            v->use_osd = 0;

        veejay_msg(VEEJAY_MSG_INFO,
                   "Viewport mesh saved for port %d, applied now and enabled for future startups",
                   v->uc->port);
        return;
    }

    const int enable = (args[0] < 0) ? !current : (args[0] ? 1 : 0);

    if(!enable) {
        if(current && !composite_save_port_configuration(v->composite, 1)) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Unable to save viewport configuration for port %d",
                       v->uc->port);
            return;
        }
        composite_set_ui(v->composite, 0);
        v->settings->composite = 0;
        if(v->use_osd == 3)
            v->use_osd = 0;
        return;
    }

    composite_set_ui(v->composite, 2);
    v->settings->composite = 2;
    v->use_osd = 3;
    veejay_msg(VEEJAY_MSG_INFO,
               "Viewport mesh setup enabled; press CTRL-s again to save for port %d and exit",
               v->uc->port);
}

void    vj_event_toggle_transitions( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    video_playback_setup *settings = v->settings;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    int cur_state = atomic_load_int(&settings->transition.global_state);
    if( args[0] < 0 )
        args[0] = 0;
    if( args[0] > 1)
        args[0] = 1;

    if(args[0] != cur_state) {
        atomic_store_int(&settings->transition.global_state, args[0]);
        if(args[0] == 0 &&
           atomic_load_int(&settings->transition.active))
            vj_perform_reset_transition(v);
    }

    veejay_msg(VEEJAY_MSG_INFO, "Shape transitions between sample switches are %s", (args[0] == 0 ? "disabled" : "enabled" ));
}

void    vj_event_toggle_osl( void *ptr, const char format[], va_list ap )
{
    /* not implemented: kept so the event table entry remains valid */
}

void    vj_event_toggle_osd( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    if(v->use_osd == 0 )
    {
        v->use_osd = 1;
        veejay_msg(VEEJAY_MSG_INFO, "[PRODUCER] Displaying OSD status text");
    }
    else
    {
        veejay_msg(VEEJAY_MSG_INFO, "[PRODUCER] Hide OSD status text");
        v->use_osd = 0;
    }
}
void    vj_event_toggle_copyright( void *ptr, const char format[], va_list ap )
{
    static int old_osd = -1;
    veejay_t *v = (veejay_t*) ptr;
    if( old_osd == -1 )
        old_osd = v->use_osd;
    if(v->use_osd == 0 || v->use_osd == 1)
        v->use_osd = 2;
    else
        v->use_osd = (old_osd==-1?0: old_osd);

    if(v->use_osd == 2 ) {
        if( veejay_log_to_ringbuffer()) 
            veejay_toggle_osl();
    } 

}
void    vj_event_toggle_osd_extra( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    if(v->use_osd == 3 )
      v->use_osd = 0;
    else
    {
      v->use_osd = 3;
      veejay_msg(VEEJAY_MSG_INFO, "Not displaying viewport help");
    }
}

typedef struct {
    const char *short_name;  /* CLI / Config identifier (e.g., "gpumjpeg") */
    const char *label;       /* UI / Display label (e.g., "GPU MJPEG") */
    int         id;          /* ENCODER_* enum value */
} recorder_format_t;

static const recorder_format_t recorder_formats[] = {
    { "vj20",        "VJ20 (YUV 4:2:0 Planar)",       ENCODER_YUV420F },
    { "vj22",        "VJ22 (YUV 4:2:2 Planar)",       ENCODER_YUV422F },
    { "mjpeg",       "MJPEG",                          ENCODER_MJPEG },
    { "qtmjpeg",     "QuickTime-MJPEG",                ENCODER_QUICKTIME_MJPEG },

#ifdef HAVE_NVJPEG
    { "gpumjpeg",    "NVJPEG (GPU MJPEG)",                ENCODER_CUDA_MJPEG_422F },
#endif

    { "ljpeg",       "HUFFYUV / LJPEG",                ENCODER_LJPEG },

#ifdef SUPPORT_READ_DV2
    { "dvvideo",     "DVVIDEO",                        ENCODER_DVVIDEO },
#endif
    { "dvsd",        "QuickTime-DV",                   ENCODER_QUICKTIME_DV },

    { "yv16",        "YV16 (YCbCr 4:2:2 Planar)",     ENCODER_YUV422 },
    { "y422",        "YUV 4:2:2",                      ENCODER_YUV422 },
    { "i420",        "I420 (YCbCr 4:2:0 Planar)",     ENCODER_YUV420 },
    { "y420",        "YUV 4:2:0",                      ENCODER_YUV420 },

    { "mlzo",        "MLZO",                           ENCODER_LZO },
    { "qoiy",        "QOIY",                           ENCODER_QOI },
    { "y4m422",      "Y4M 4:2:2",                      ENCODER_YUV4MPEG },
    { "y4m420",      "Y4M 4:2:0",                      ENCODER_YUV4MPEG420 },

    { NULL,          NULL,                             -1 }
};



void vj_event_tag_set_format(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    char str[255]; 
    P_A(args,sizeof(args),str,sizeof(str),format,ap);

    if(v->settings->tag_record || v->settings->offline_record || (v->seq->active && v->seq->rec_id) )
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot change data format while recording to disk");
        return;
    }

    int i;
    if( strncasecmp(str, "list", 4 ) == 0 || strncasecmp( str, "help",4) == 0 ) {
        for(i = 0; recorder_formats[i].label != NULL ; i ++ ) {
            veejay_msg(VEEJAY_MSG_INFO,"%s", recorder_formats[i].label );
        }
        return;
    }

    int old_format = _recorder_format;

    veejay_msg(VEEJAY_MSG_DEBUG,"Current recording format is %s",
        vj_avcodec_get_encoder_name( old_format ));
        
    for( i = 0; recorder_formats[i].label != NULL ; i ++ ) {
        if(strncasecmp( str, recorder_formats[i].label, strlen(recorder_formats[i].label) ) == 0 ) {
            _recorder_format = recorder_formats[i].id;
        }
    }


    if( strncasecmp(str, "yuv", 3 ) == 0 || strncasecmp(str, "intern", 6 ) == 0) {
        switch(v->pixel_format) {
            case FMT_422F: _recorder_format = ENCODER_YUV422F; break;
            case FMT_422 : _recorder_format = ENCODER_YUV422; break;
        }
    }

    if(strncasecmp(str,"dvvideo",7)==0||strncasecmp(str,"dvsd",4)==0)
    {
        if(vj_el_is_dv(v->current_edit_list))
        {
            _recorder_format = ENCODER_DVVIDEO;
        }
        else
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Cannot set DVVideo format (invalid DV resolution)");
            _recorder_format = old_format;
        }

        veejay_msg(VEEJAY_MSG_INFO, "Selected recording format %s" , vj_avcodec_get_encoder_name(old_format));
        return;
    }

#ifdef HAVE_LIBQUICKTIME
    if(strncasecmp(str,"quicktime-dv", 12 ) == 0 )
    {
        if( vj_el_is_dv( v->current_edit_list ))
        {
            _recorder_format = ENCODER_QUICKTIME_DV;
        }
        else 
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Cannot set Quicktime-DV format (invalid DV resolution)");
            _recorder_format = old_format;
        }
    }
#endif
    veejay_msg(VEEJAY_MSG_INFO, "Selected recording format %s" , vj_avcodec_get_encoder_name(old_format));
}

static void _vj_event_tag_record( veejay_t *v , int *args )
{
    if(!STREAM_PLAYING(v))
    {
        p_invalid_mode();
        return;
    }

    if(v->settings->tag_record && v->settings->tag_record_id > 0 &&
       vj_tag_encoder_active(v->settings->tag_record_id))
    {
        veejay_msg(VEEJAY_MSG_WARNING, "Stream recorder is already active for stream %d", v->settings->tag_record_id);
        return;
    }

    if(v->settings->tag_record)
    {
        v->settings->tag_record = 0;
        v->settings->tag_record_id = 0;
        v->settings->tag_record_switch = 0;
    }

    char tmp[255];
    char prefix[1024];
    if(args[0] <= 0) 
    {
        veejay_msg(VEEJAY_MSG_ERROR,"Number of frames to record must be > 0");
        return;
    }

    if(args[1] < 0 || args[1] > 1)
    {
        veejay_msg(VEEJAY_MSG_ERROR,"Auto play is either on or off");
        return;
    }   

    char sourcename[512];   
    vj_tag_get_description( v->uc->sample_id, sourcename );
    snprintf(prefix,sizeof(prefix),"%s-%02d-", sourcename, v->uc->sample_id);
    if(! veejay_create_temp_file(prefix, tmp )) 
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot create temporary file %s", tmp);
        return;
    }

    int format = _recorder_format;
    if(_recorder_format == -1)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Set a destination format first");
        return;
    }

    if(args[0] <= 1 )
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Cowardly refusing to record less than 2 frames");
        return;
    }

    if( vj_tag_init_encoder( v->uc->sample_id, tmp, format, args[0]) <= 0 ) 
    {
        veejay_msg(VEEJAY_MSG_INFO, "Error trying to start recording from stream %d", v->uc->sample_id);
        if(!v->settings->offline_record || v->settings->offline_tag_id != v->uc->sample_id) {
            vj_tag_stop_encoder(v->uc->sample_id);
        }
        v->settings->tag_record = 0;
        v->settings->tag_record_id = 0;
        v->settings->tag_record_switch = 0;
        return;
    } 

    if(v->use_osd)
    {
        veejay_msg(VEEJAY_MSG_INFO,"Turned off OSD, recording now");
        v->use_osd = 0;
    }
    
    if(args[1]==0) 
        v->settings->tag_record_switch = 0;
    else
        v->settings->tag_record_switch = 1;

#ifdef HAVE_JACK
    vj_perform_record_audio_source_reset(v);
#endif
    if(v->recording)
        atomic_store_int(&v->recording->video.valid, 0);
    v->settings->tag_record = 1;
    v->settings->tag_record_id = v->uc->sample_id;
#ifdef HAVE_JACK
    veejay_msg(VEEJAY_MSG_INFO,
               "[REC] stream start id=%d frames=%d format=%s audio=%s policy=%s autoplay=%d",
               v->uc->sample_id,
               args[0],
               vj_avcodec_get_encoder_name(format),
               vj_perform_record_effective_audio_source_name(v),
               vj_event_record_audio_source_name(atomic_load_int(&v->settings->record_audio_source)),
               args[1]);
#else
    veejay_msg(VEEJAY_MSG_INFO,
               "[REC] stream start id=%d frames=%d format=%s autoplay=%d",
               v->uc->sample_id,
               args[0],
               vj_avcodec_get_encoder_name(format),
               args[1]);
#endif
}

void vj_event_tag_rec_start(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args), NULL,0,format,ap);

    _vj_event_tag_record( v, args );
}

void vj_event_tag_rec_stop(void *ptr, const char format[], va_list ap) 
{
    char avi_file[1024] = { 0 };
    veejay_t *v = (veejay_t *)ptr;
    video_playback_setup *s = v->settings;
    int stream_id = s->tag_record_id;
    int play_now = s->tag_record_switch;
    int frames = 0;
    int ns = 0;

    if(!s->tag_record || stream_id <= 0 || !vj_tag_encoder_active(stream_id))
    {
        veejay_msg(VEEJAY_MSG_WARNING, "Stream recorder is not active");
        s->tag_record = 0;
        s->tag_record_id = 0;
        s->tag_record_switch = 0;
        return;
    }

    frames = vj_tag_get_encoded_frames(stream_id);

    if(!vj_tag_stop_encoder(stream_id))
    {
        veejay_msg(VEEJAY_MSG_WARNING, "Stream recorder was not active for stream %d", stream_id);
        s->tag_record = 0;
        s->tag_record_id = 0;
        s->tag_record_switch = 0;
        return;
    }

    if(!vj_tag_get_encoded_file(stream_id, avi_file))
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Stream recorder %d has no completed output file", stream_id);
    }
    else
    {
        ns = veejay_edit_addmovie_sample(v, avi_file, 0);
        if(ns > 0)
            veejay_msg(VEEJAY_MSG_INFO, "Added file %s (%d frames) to EditList as sample %d", avi_file, frames, ns);
        else
            veejay_msg(VEEJAY_MSG_ERROR, "Cannot add videofile %s to EditList", avi_file);

        veejay_msg(VEEJAY_MSG_INFO,
                   "[REC] stream stop id=%d frames=%d file=%s",
                   stream_id,
                   frames,
                   avi_file);
    }

    vj_tag_reset_encoder(stream_id);
    s->tag_record = 0;
    s->tag_record_id = 0;
    s->tag_record_switch = 0;

    if(play_now && ns > 0)
    {
        veejay_msg(VEEJAY_MSG_INFO, "Playing sample %d now", ns);
        veejay_change_playback_mode(v, VJ_PLAYBACK_MODE_SAMPLE, ns);
    }
}

void vj_event_tag_rec_offline_start(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[4];
    P_A(args,sizeof(args), NULL,0,format,ap);

    if( v->settings->offline_record )
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Already recording from stream %d", v->settings->offline_tag_id);
        return;
    }
    
    if( v->settings->tag_record && STREAM_PLAYING(v) && v->uc->sample_id == v->settings->offline_tag_id)
    {
        veejay_msg(VEEJAY_MSG_ERROR ,"Please stop the stream recorder for stream %d first", v->uc->sample_id);
        return;
    }
    
    if( vj_tag_exists(args[0]))
    {
        vj_perform_start_offline_recorder(v,_recorder_format, args[0], args[1], args[2], args[3]);
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR, "(Offline) Unable to record from non-existing stream %d",args[0]);
    }
}

void vj_event_tag_rec_offline_stop(void *ptr, const char format[], va_list ap)
{
    char avi_file[1024];
    veejay_t *v = (veejay_t*)ptr;
    video_playback_setup *s = v->settings;
    if(s->offline_record) 
    {
        if( vj_tag_stop_encoder( s->offline_tag_id ) == 1 )
        {
            int id = 0;

            vj_tag_get_encoded_file(s->offline_tag_id, avi_file);

            if( v->settings->offline_linked_sample_id == -1 ) {
                id = 0;
            }
            else {
                id = v->settings->offline_linked_sample_id;
            }

            int new_id = vj_perform_commit_offline_recording(v, id, avi_file );

            if(s->offline_created_sample && new_id > 0 )
            {
                veejay_msg(VEEJAY_MSG_INFO, "Playing sample %d now ",new_id );
                veejay_change_playback_mode(v, VJ_PLAYBACK_MODE_SAMPLE,new_id );
            }

            veejay_msg(VEEJAY_MSG_INFO,
                       "[OFFLINE-REC] stop stream=%d linked-sample=%d file=%s",
                       s->offline_tag_id,
                       s->offline_linked_sample_id,
                       avi_file);
        }
        vj_perform_record_offline_disarm(v);
    }
    else {
        veejay_msg(0, "(Offline) recorder not active" );
    }
}


void vj_event_output_y4m_start(void *ptr, const char format[], va_list ap)
{
    veejay_msg(0, "Y4M out stream: obsolete - use recorder");
}

void vj_event_output_y4m_stop(void *ptr, const char format[], va_list ap)
{
    veejay_msg(0, "Y4M out stream: obsolete - use recorder");
}

#ifdef HAVE_JACK
static void vj_event_set_audio_mute_state(veejay_t *v, int enabled)
{
    if (!atomic_load_int(&v->audio_running))
    {
        veejay_msg(0,"Veejay was started without audio");
        return;
    }

    enabled = enabled ? 1 : 0;
    int old_enabled = atomic_load_int(&v->settings->audio_mute) ? 1 : 0;

    atomic_exchange_int(&v->settings->audio_mute, enabled);

    if(old_enabled != enabled)
        vj_perform_audio_source_transition_guard_ex(2,
                                                    enabled ? "audio-mute" : "audio-unmute",
                                                    -1,
                                                    -1,
                                                    -1,
                                                    enabled);

    veejay_msg(VEEJAY_MSG_DEBUG, "[AUDIO] Audio is now %s", enabled ? "muted" : "unmuted");
}
#endif

void vj_event_enable_audio(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*)ptr;
    vj_event_set_audio_mute_state(v, 0);
#endif  
}

void vj_event_disable_audio(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    vj_event_set_audio_mute_state(v, 1);
#endif
}

void vj_event_toggle_audio_mute(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[4];

    P_A(args, sizeof(args), NULL, 0, format, ap);

    int enabled = args[0];
    if(enabled < 0 ) enabled = 0; else if (enabled > 1 ) enabled = 1;

    vj_event_set_audio_mute_state(v, enabled);
#endif
}

static int vj_event_audio_beat_ready(veejay_t *v)
{
#ifdef HAVE_JACK
    video_playback_setup *settings;

    if(!v || !v->settings)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-BEAT] No veejay/settings context for beat detector event");
        return 0;
    }

    settings = v->settings;

    if(!atomic_load_int(&settings->audio_beat.initialized))
        vj_audio_beat_init(&settings->audio_beat, 2);

    return 1;
#else
    (void)v;
    return 0;
#endif
}

#ifdef HAVE_JACK
static int vj_audio_beat_event_auto_mode_cache = VJ_AUDIO_BEAT_AUTO_PRIMARY_MOTION;
static int vj_audio_beat_event_auto_amount_cache = 75;

static const char *vj_event_audio_sync_mode_name(int mode)
{
    switch(mode) {
        case VJ_AUDIO_SYNC_MODE_OFF:           return "off";
        case VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL: return "external-analysis";
        case VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE:  return "tempo-bridge";
        case VJ_AUDIO_SYNC_MODE_TRACK_ALIGN:   return "track-align";
        case VJ_AUDIO_SYNC_MODE_MONITOR:       return "monitor";
        case VJ_AUDIO_SYNC_MODE_MONITOR_TRICKPLAY: return "monitor+trickplay";
        case VJ_AUDIO_SYNC_MODE_TEMPO_FOLLOW:  return "tempo-follow";
        default:                               return "unknown";
    }
}

static const char *vj_event_audio_sync_source_name(int source)
{
    switch(source) {
        case VJ_AUDIO_SYNC_SOURCE_NONE:     return "none";
        case VJ_AUDIO_SYNC_SOURCE_JACK:     return "jack";
        case VJ_AUDIO_SYNC_SOURCE_WAV_FILE: return "wav";
        case VJ_AUDIO_SYNC_SOURCE_PUSH:     return "push";
        default:                            return "unknown";
    }
}

static int vj_event_audio_sync_clamp_mode(int mode)
{
    if(mode < VJ_AUDIO_SYNC_MODE_OFF)
        return VJ_AUDIO_SYNC_MODE_OFF;
    if(mode > VJ_AUDIO_SYNC_MODE_MAX)
        return VJ_AUDIO_SYNC_MODE_MAX;
    return mode;
}

static inline int vj_audio_beat_event_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline int vj_audio_beat_event_q1000(float v)
{
    if(v < 0.0f)
        v = 0.0f;
    else if(v > 9999.0f)
        v = 9999.0f;

    return (int)(v * 1000.0f + 0.5f);
}

static inline int vj_audio_beat_event_q100(float v)
{
    if(v < 0.0f)
        v = 0.0f;
    else if(v > 9999.0f)
        v = 9999.0f;

    return (int)(v * 100.0f + 0.5f);
}

static inline int vj_audio_beat_event_action_is_breakbeat(int action)
{
    return action == VJ_AUDIO_BEAT_ACTION_BREAK_BEAT ||
           action == VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX;
}

static const char *vj_audio_beat_event_action_name(int action)
{
    switch(action)
    {
        case VJ_AUDIO_BEAT_ACTION_NONE:
            return "none";
        case VJ_AUDIO_BEAT_ACTION_AUTO_FX:
            return "auto-fx";
        case VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX:
            return "break-beat+auto-fx";
        case VJ_AUDIO_BEAT_ACTION_BREAK_BEAT:
            return "break-beat";
        default:
            return "unknown";
    }
}

static int vj_audio_beat_event_action_needs_external_sync(int action)
{
    return vj_audio_beat_event_action_is_breakbeat(action);
}

static int vj_event_audio_beat_has_external_sync_source(veejay_t *v)
{
    video_playback_setup *settings = v->settings;
    int source;

    if(!vj_audio_sync_is_enabled(&settings->audio_sync))
        return 0;

    source = atomic_load_int(&settings->audio_sync.source);
    return source == VJ_AUDIO_SYNC_SOURCE_JACK ||
           source == VJ_AUDIO_SYNC_SOURCE_WAV_FILE;
}

static int vj_event_audio_beat_sanitize_action(veejay_t *v, int action)
{
    switch(action)
    {
        case VJ_AUDIO_BEAT_ACTION_NONE:
        case VJ_AUDIO_BEAT_ACTION_AUTO_FX:
        case VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX:
        case VJ_AUDIO_BEAT_ACTION_BREAK_BEAT:
            break;
        default:
            action = VJ_AUDIO_BEAT_ACTION_NONE;
            break;
    }

    if(vj_audio_beat_event_action_needs_external_sync(action) &&
       !vj_event_audio_beat_has_external_sync_source(v))
    {
        if(action == VJ_AUDIO_BEAT_ACTION_BREAK_BEAT_AUTO_FX)
        {
            veejay_msg(VEEJAY_MSG_WARNING,
                       "[AUDIO-BEAT] %s(%d) needs active JACK/WAV audio-sync source; using auto-fx(%d)",
                       vj_audio_beat_event_action_name(action),
                       action,
                       VJ_AUDIO_BEAT_ACTION_AUTO_FX);
            return VJ_AUDIO_BEAT_ACTION_AUTO_FX;
        }

        veejay_msg(VEEJAY_MSG_WARNING,
                   "[AUDIO-BEAT] %s(%d) needs active JACK/WAV audio-sync source; using none(0)",
                   vj_audio_beat_event_action_name(action),
                   action);
        return VJ_AUDIO_BEAT_ACTION_NONE;
    }

    return action;
}

static const char *vj_audio_beat_event_auto_mode_name(int mode)
{
    switch(mode)
    {
        case VJ_AUDIO_BEAT_AUTO_OFF:
            return "off";
        case VJ_AUDIO_BEAT_AUTO_PRIMARY:
            return "primary";
        case VJ_AUDIO_BEAT_AUTO_PRIMARY_MOTION:
            return "primary+motion";
        case VJ_AUDIO_BEAT_AUTO_PRIMARY_MOTION_MEMORY:
            return "primary+motion+memory";
        case VJ_AUDIO_BEAT_AUTO_CHAOS:
            return "chaos";
        default:
            return "unknown";
    }
}
#endif
void vj_event_audio_beat_toggle(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int enabled;

    (void)format;
    (void)ap;

    if(!vj_event_audio_beat_ready(v))
        return;

    enabled = veejay_audio_beat_toggle(v);

    if(enabled < 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO] Unable to toggle beat detector");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO] Beat detector is now %s",
               enabled ? "enabled" : "disabled");
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_fx_entry(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *) ptr;
    int args[4];
    int is_sample;
    int is_stream;
    int state;
    sample_eff_chain **src = NULL;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    is_sample = SAMPLE_PLAYING(v);
    is_stream = STREAM_PLAYING(v);

    if(is_sample)
    {
        SAMPLE_DEFAULTS(args[0]);

        if(!sample_exists(args[0]))
        {
            p_no_sample(args[0]);
            return;
        }

        src = sample_get_effect_chain(args[0]);

        if(args[1] == -1)
            args[1] = sample_get_selected_entry(args[0]);
    }
    else if(is_stream)
    {
        STREAM_DEFAULTS(args[0]);

        if(!vj_tag_exists(args[0]))
        {
            p_no_tag(args[0]);
            return;
        }

        src = vj_tag_get_effect_chain(args[0]);

        if(args[1] == -1)
            args[1] = vj_tag_get_selected_entry(args[0]);
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-BEAT] FX entry beat toggle is only available in sample or stream mode");
        return;
    }

    if(src == NULL)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO-BEAT] FX chain is not available");
        return;
    }

    if(v_chi(args[1]) || src[args[1]] == NULL)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-BEAT] Chain index out of boundaries: %d",
                   args[1]);
        return;
    }

    state = args[2] == 0 ? 0 : 1;
    src[args[1]]->beat_flag = state;

    if(state && sample_eff_chain_beat_param_mask(src[args[1]]) == 0)
        src[args[1]]->beat_param_mask = SAMPLE_BEAT_PARAM_MASK_ALL;

    v->uc->chain_changed = 1;
    vj_audio_beat_auto_mark_dirty(&v->settings->audio_beat);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] Beat modulation %s on FX entry %d",
               state ? "enabled" : "disabled",
               args[1]);
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

static int vj_event_beat_hint_drives_param(int effect_id, int param_nr)
{
#ifdef VJ_BEAT_F_REJECT
    const vj_beat_param_hint_t *hint = vje_get_beat_hint(effect_id, param_nr);

    if(!hint)
        return 0;

    return hint->klass != VJ_BEAT_OFF && !(hint->flags & VJ_BEAT_F_REJECT);
#else
    (void)effect_id;
    (void)param_nr;
    return 0;
#endif
}

static uint32_t vj_event_allowed_beat_param_mask(int effect_id)
{
    uint32_t hinted = 0;
    int n_params;

    if(effect_id <= 0 || !vje_is_valid(effect_id))
        return 0;

    n_params = vje_get_num_params(effect_id);

    if(n_params <= 0)
        return 0;

    if(n_params > SAMPLE_MAX_PARAMETERS)
        n_params = SAMPLE_MAX_PARAMETERS;

    for(int i = 0; i < n_params; i++)
    {
        if(vj_event_beat_hint_drives_param(effect_id, i))
            hinted |= SAMPLE_BEAT_PARAM_BIT(i);
    }

    if(hinted == 0)
        return SAMPLE_BEAT_PARAM_MASK_ALL;

    return hinted;
}


static uint32_t vj_event_effective_beat_param_mask(sample_eff_chain *entry, int num_params)
{
    uint32_t allowed;
    uint32_t raw;

    if(!entry || entry->effect_id <= 0 || num_params <= 0)
        return 0;

    raw = sample_eff_chain_beat_param_mask(entry);
    allowed = vj_event_allowed_beat_param_mask(entry->effect_id);

    return raw & allowed;
}

void vj_event_audio_beat_fx_param(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *) ptr;
    int args[4] = { 0, -1, 0, -1 };
    int is_sample;
    int is_stream;
    int state;
    sample_eff_chain **src = NULL;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    is_sample = SAMPLE_PLAYING(v);
    is_stream = STREAM_PLAYING(v);

    if(is_sample)
    {
        SAMPLE_DEFAULTS(args[0]);

        if(!sample_exists(args[0]))
        {
            p_no_sample(args[0]);
            return;
        }

        src = sample_get_effect_chain(args[0]);

        if(args[1] == -1)
            args[1] = sample_get_selected_entry(args[0]);
    }
    else if(is_stream)
    {
        STREAM_DEFAULTS(args[0]);

        if(!vj_tag_exists(args[0]))
        {
            p_no_tag(args[0]);
            return;
        }

        src = vj_tag_get_effect_chain(args[0]);

        if(args[1] == -1)
            args[1] = vj_tag_get_selected_entry(args[0]);
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-BEAT] FX parameter beat ownership is only available in sample or stream mode");
        return;
    }

    if(src == NULL)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO-BEAT] FX chain is not available");
        return;
    }

    if(v_chi(args[1]) || src[args[1]] == NULL)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-BEAT] Chain index out of boundaries: %d",
                   args[1]);
        return;
    }

    if(args[2] < 0 || args[2] >= SAMPLE_MAX_PARAMETERS)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-BEAT] Parameter index out of boundaries: %d",
                   args[2]);
        return;
    }

    if(src[args[1]]->effect_id <= 0 || !vje_is_valid(src[args[1]]->effect_id))
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-BEAT] FX entry %d has no valid effect",
                   args[1]);
        return;
    }

    if(args[2] >= vje_get_num_params(src[args[1]]->effect_id))
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-BEAT] Effect %s has no parameter %d",
                   vje_get_description(src[args[1]]->effect_id),
                   args[2]);
        return;
    }

    if(args[3] < 0)
        state = sample_eff_chain_beat_param_enabled(src[args[1]], args[2]) ? 0 : 1;
    else
        state = args[3] ? 1 : 0;

    {
        uint32_t allowed = vj_event_allowed_beat_param_mask(src[args[1]]->effect_id);

        src[args[1]]->beat_param_mask &= allowed;

        if(state && (allowed & SAMPLE_BEAT_PARAM_BIT(args[2])) == 0)
            state = 0;
    }

    sample_eff_chain_set_beat_param_enabled(src[args[1]], args[2], state);

    v->uc->chain_changed = 1;

#ifdef HAVE_JACK
    if(v->settings)
        vj_audio_beat_auto_mark_dirty(&v->settings->audio_beat);
#endif

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] Beat ownership %s for FX entry %d parameter %d (%s)",
               state ? "enabled" : "disabled",
               args[1],
               args[2],
               vje_get_param_description(src[args[1]]->effect_id, args[2]));
}

void vj_event_audio_beat_enable(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { 1 };
    int enabled;
    int rc;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;

    enabled = args[0] ? 1 : 0;
    if(enabled) {
        int action = atomic_load_int(&v->settings->audio_beat.action_mode);
        int safe_action = vj_event_audio_beat_sanitize_action(v, action);
        if(safe_action != action)
            vj_audio_beat_set_action(&v->settings->audio_beat, safe_action);
    }
    rc = veejay_audio_beat_set_enabled(v, enabled);

    if(rc < 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO] Unable to %s beat detector",
                   enabled ? "enable" : "disable");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO] Beat detector is now %s",
               rc ? "enabled" : "disabled");
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}


void vj_event_audio_sync_status(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    int args[1] = { 1 };
    int rc;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    rc = veejay_audio_sync_global_status(v, args[0] ? 1 : 0);
    if(rc < 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC] Unable to %s audio sync",
                   args[0] ? "enable" : "disable");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC] Audio sync %s",
               args[0] ? "enabled" : "disabled");
#else
    (void)ptr; (void)format; (void)ap;
#endif
}

void vj_event_audio_sync_mode(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    int args[1] = { VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL };
    int mode;

    P_A(args, sizeof(args), NULL, 0, format, ap);
    mode = vj_event_audio_sync_clamp_mode(args[0]);

    if(veejay_audio_sync_global_mode(v, mode) < 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO-SYNC] Unable to set mode");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC] Mode set to %s(%d)",
               vj_event_audio_sync_mode_name(mode),
               mode);
#else
    (void)ptr; (void)format; (void)ap;
#endif
}

void vj_event_audio_sync_jack(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    int args[2] = { VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL, 2 };
    int mode;
    int channels;
    int rc;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    mode = vj_event_audio_sync_clamp_mode(args[0]);
    if(mode == VJ_AUDIO_SYNC_MODE_OFF)
        mode = VJ_AUDIO_SYNC_MODE_LIVE_EXTERNAL;

    channels = args[1];
    if(channels < 1)
        channels = 1;
    else if(channels > 2)
        channels = 2;

    rc = veejay_audio_sync_global_jack(v, mode, channels);
    if(rc < 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC] Unable to enable JACK source");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC] JACK source enabled, mode=%s(%d), channels=%d",
               vj_event_audio_sync_mode_name(mode),
               mode,
               channels);
#else
    (void)ptr; (void)format; (void)ap;
#endif
}
void vj_event_audio_sync_wav(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    int args[2] = { VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE, 0 };
    char path[4096];
    int mode;
    int loop;
    int rc;

    veejay_memset(path, 0, sizeof(path));
    P_A(args, sizeof(args), path, sizeof(path), format, ap);

    mode = vj_event_audio_sync_clamp_mode(args[0]);
    if(mode == VJ_AUDIO_SYNC_MODE_OFF)
        mode = VJ_AUDIO_SYNC_MODE_TEMPO_BRIDGE;

    loop = args[1] ? 1 : 0;

    if(path[0] == '\0') {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC][VIMS-WAV] missing WAV path");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC][VIMS-WAV] request mode=%s(%d) loop=%d path='%s'",
               vj_event_audio_sync_mode_name(mode),
               mode,
               loop,
               path);

    rc = veejay_audio_sync_global_wav(v, path, loop, mode);
    if(rc < 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC][VIMS-WAV] failed mode=%s(%d) loop=%d path='%s'",
                   vj_event_audio_sync_mode_name(mode),
                   mode,
                   loop,
                   path);
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC][VIMS-WAV] enabled mode=%s(%d) loop=%d path='%s'",
               vj_event_audio_sync_mode_name(mode),
               mode,
               loop,
               path);
#else
    (void)ptr; (void)format; (void)ap;
#endif
}


void vj_event_audio_sync_wav_profile_set(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    int args[2] = { 1, 0 };
    char path[4096];

    veejay_memset(path, 0, sizeof(path));
    P_A(args, sizeof(args), path, sizeof(path), format, ap);

    if(veejay_audio_sync_wav_profile_set(v, args[0], path, args[1]) < 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC][PROFILE] failed to set slot %d",
                   args[0]);
        return;
    }
#else
    (void)ptr; (void)format; (void)ap;
#endif
}

void vj_event_audio_sync_wav_profile_clear(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    int args[1] = { 1 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(veejay_audio_sync_wav_profile_clear(v, args[0]) < 0)
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC][PROFILE] failed to clear slot %d",
                   args[0]);
#else
    (void)ptr; (void)format; (void)ap;
#endif
}

void vj_event_sample_audio_sync_set(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    int args[6] = { 0, SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL, 0, SAMPLE_AUDIO_SYNC_OFF, 0, 0 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(veejay_audio_sync_sample_profile_set(v,
                                            args[0],
                                            args[1],
                                            args[2],
                                            args[3],
                                            (long)args[4],
                                            (long)args[5]) < 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC][SAMPLE] failed to bind sample=%d source=%d profile=%d mode=%d",
                   args[0], args[1], args[2], args[3]);
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC][SAMPLE] bound sample=%d source=%d profile=%d mode=%d video=%d wav=%dms",
               args[0], args[1], args[2], args[3], args[4], args[5]);
#else
    (void)ptr; (void)format; (void)ap;
#endif
}

void vj_event_sample_audio_sync_clear(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    int args[1] = { 0 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(veejay_audio_sync_sample_profile_clear(v, args[0]) < 0)
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC][SAMPLE] failed to clear sample=%d",
                   args[0]);
#else
    (void)ptr; (void)format; (void)ap;
#endif
}

void vj_event_sample_audio_sync_rearm(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    int args[1] = { 0 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    switch(veejay_audio_sync_sample_profile_rearm(v, args[0])) {
        case 1:
            break;
        case 0:
            veejay_msg(VEEJAY_MSG_DEBUG,
                       "[AUDIO-SYNC][SAMPLE] sample=%d: nothing to re-arm",
                       args[0]);
            break;
        default:
            veejay_msg(VEEJAY_MSG_ERROR,
                       "[AUDIO-SYNC][SAMPLE] failed to re-arm sample=%d",
                       args[0]);
            break;
    }
#else
    (void)ptr; (void)format; (void)ap;
#endif
}

void vj_event_sample_audio_sync_apply_lock(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    int args[1] = { 0 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(args[0] == -1)
        args[0] = sample_highest_valid_id();

    if(veejay_audio_sync_sample_apply_lock(v, args[0]) < 0)
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC][SAMPLE] unable to apply the Track Align correction of sample=%d",
                   args[0]);
#else
    (void)ptr; (void)format; (void)ap;
#endif
}

void vj_event_audio_mux_wav(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[4] = { 0, 0, -1, 0 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(args[0] == -1)
        args[0] = sample_highest_valid_id();

    vj_audio_mux_start(v, args[0], args[1], args[2], args[3]);
}

void vj_event_audio_mux_auto(void *ptr, const char format[], va_list ap)
{
    int args[1] = { 0 };

    (void)ptr;
    P_A(args, sizeof(args), NULL, 0, format, ap);

    vj_audio_mux_set_auto(args[0] ? 1 : 0);
}

/* framed reply: 8 digit decimal length, then the payload */
static void vj_event_send_framed_text(veejay_t *v, const char *payload)
{
    size_t len = payload ? strlen(payload) : 0;
    char *packet;

    if(len > 99999999) {
        SEND_MSG(v, "00000000");
        return;
    }

    packet = (char*) vj_malloc(len + 9);
    if(!packet) {
        SEND_MSG(v, "00000000");
        return;
    }

    snprintf(packet, len + 9, "%08zu%s", len, payload ? payload : "");
    SEND_MSG(v, packet);
    free(packet);
}

static void vj_event_send_peaks(veejay_t *v, const vj_audio_peaks_result_t *res)
{
    size_t size = vj_audio_peaks_format_size(res);
    char *payload = (char*) vj_malloc(size);

    if(!payload || vj_audio_peaks_format(res, payload, size) < 0) {
        if(payload)
            free(payload);
        SEND_MSG(v, "00000000");
        return;
    }

    vj_event_send_framed_text(v, payload);
    free(payload);
}

void vj_event_audio_sync_wav_slot_info(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    char *payload = NULL;

    (void)format;
    (void)ap;

#ifdef HAVE_JACK
    payload = veejay_audio_sync_wav_slot_info(v);
#endif
    if(!payload)
        payload = vj_strdup("1 0 0 0 0 0 0 0 \n2 0 0 0 0 0 0 0 \n3 0 0 0 0 0 0 0 \n4 0 0 0 0 0 0 0 ");

    vj_event_send_framed_text(v, payload);
    if(payload)
        free(payload);
}

void vj_event_audio_sync_wav_peaks(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[4] = { 1, 0, 0, 1024 };
    vj_audio_peaks_result_t *res;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    res = (vj_audio_peaks_result_t*) vj_calloc(sizeof(vj_audio_peaks_result_t));
    if(!res) {
        SEND_MSG(v, "00000000");
        return;
    }

    res->status = VJ_AUDIO_PEAKS_ERROR;
    res->from = args[1] < 0 ? 0 : args[1];
    res->to = args[2] < 0 ? 0 : args[2];

#ifdef HAVE_JACK
    veejay_audio_sync_wav_slot_peaks(v, args[0], args[1], args[2], args[3], res);
#endif

    vj_event_send_peaks(v, res);
    free(res);
}

void vj_event_sample_audio_peaks(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[4] = { 0, 0, 0, 1024 };
    vj_audio_peaks_result_t *res;
    int sample_id;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    sample_id = args[0];
    if(sample_id == -1)
        sample_id = sample_highest_valid_id();
    else if(sample_id == 0 && v->uc->playback_mode == VJ_PLAYBACK_MODE_SAMPLE)
        sample_id = v->uc->sample_id;

    res = (vj_audio_peaks_result_t*) vj_calloc(sizeof(vj_audio_peaks_result_t));
    if(!res) {
        SEND_MSG(v, "00000000");
        return;
    }

    res->status = VJ_AUDIO_PEAKS_ERROR;
    res->from = args[1];
    res->to = args[2];

    if(sample_id > 0 && sample_exists(sample_id)) {
        vj_audio_peaks_sample_query(sample_id,
                                    sample_get_editlist(sample_id),
                                    (long long)sample_get_startFrame(sample_id),
                                    (long long)sample_get_endFrame(sample_id),
                                    (long long)args[1],
                                    (long long)args[2],
                                    args[3],
                                    res);
    }
    else {
        p_no_sample(sample_id);
    }

    vj_event_send_peaks(v, res);
    free(res);
}

void vj_event_audio_sync_target(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    int args[3] = { 1200, 0, 100 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(args[0] < 0) {
        if(veejay_audio_sync_set_target_clock(v, -1, 0, 100) < 0) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "[AUDIO-SYNC] Unable to set current-clip target clock");
            return;
        }

        veejay_msg(VEEJAY_MSG_INFO,
                   "[AUDIO-SYNC] Target clock follows current clip/original media audio");
        return;
    }

    if(args[0] < 250)
        args[0] = 250;
    else if(args[0] > 3000)
        args[0] = 3000;

    if(args[1] < 0) args[1] = 0;
    else if(args[1] > 100) args[1] = 100;

    if(args[2] < 0) args[2] = 0;
    else if(args[2] > 100) args[2] = 100;

    if(veejay_audio_sync_set_target_clock(v, args[0], args[1], args[2]) < 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC] Unable to set target clock");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC] Target clock bpm=%.1f phase=%d%% confidence=%d%%",
               ((double)args[0]) * 0.1,
               args[1],
               args[2]);
#else
    (void)ptr; (void)format; (void)ap;
#endif
}

void vj_event_audio_sync_correction(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    int args[1] = { 4 };
    int pct;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    pct = veejay_audio_sync_set_bridge_correction(v, args[0]);
    if(pct < 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-SYNC] Unable to set bridge correction");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC] Max bridge/follow tempo correction set to %d%%",
               pct);
#else
    (void)ptr; (void)format; (void)ap;
#endif
}

void vj_event_audio_sync_print(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t*) ptr;
    vj_audio_sync_snapshot_t snap;

    (void)format;
    (void)ap;

    if(!v || !v->settings || !vj_audio_sync_get_snapshot(&v->settings->audio_sync, &snap)) {
        veejay_msg(VEEJAY_MSG_INFO,
                   "[AUDIO-SYNC] unavailable");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-SYNC] enabled=%d open=%d running=%d mode=%s(%d) source=%s(%d) rate=%d ch=%d level=%d%% source_bpm=%.1f source_phase=%d%% source_conf=%d%% target_bpm=%.1f target_phase=%d%% target_conf=%d%% ratio=%.4f correction=%.4f",
               snap.enabled,
               snap.open,
               snap.running,
               vj_event_audio_sync_mode_name(snap.mode),
               snap.mode,
               vj_event_audio_sync_source_name(snap.source),
               snap.source,
               snap.sample_rate,
               snap.channels,
               (int)(snap.level * 100.0f + 0.5f),
               snap.bpm,
               (int)(snap.beat_phase * 100.0f + 0.5f),
               (int)(snap.confidence * 100.0f + 0.5f),
               snap.target_bpm,
               (int)(snap.target_phase * 100.0f + 0.5f),
               (int)(snap.target_confidence * 100.0f + 0.5f),
               snap.bridge_ratio,
               snap.bridge_correction);
#else
    (void)ptr; (void)format; (void)ap;
#endif
}


void vj_event_audio_beat_config(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[6] = { -1, -1, -1, -1, -1, -1 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;


    if(veejay_audio_beat_push_config_ex(v,
                                      args[0],
                                      args[1],
                                      args[2],
                                      args[3],
                                      args[4],
                                      args[5]) < 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO] Unable to apply beat detector config");
        return;
    }
    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO] Beat detector config hold=%d cooldown=%d threshold=%d channels=%d scratch=%d source_loss_pause=%d",
               args[0], args[1], args[2], args[3], args[4], args[5]);
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_ui_config(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[13] = { 1, 2, 90, 240, 145, 2, 180, 90, 2, 75, 50, 1, -1 };
    int enabled;
    int rc;
    int parsed_args = 0;
    const char *fmtp = format;

    while(fmtp && *fmtp) {
        if(*fmtp == 'd')
            parsed_args++;
        fmtp++;
    }

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;

    if(parsed_args < 13)
        args[12] = vj_audio_beat_get_monitor_latency_ms(&v->settings->audio_beat);

    args[1] = vj_event_audio_beat_sanitize_action(v, args[1]);
    args[8] = vj_audio_beat_event_clampi(args[8], VJ_AUDIO_BEAT_AUTO_OFF, VJ_AUDIO_BEAT_AUTO_CHAOS);
    args[9] = vj_audio_beat_event_clampi(args[9], 0, VJ_AUDIO_BEAT_AUTO_AMOUNT_UI_MAX);
    args[10] = vj_audio_beat_event_clampi(args[10], 0, 100);
    args[11] = args[11] ? 1 : 0;
    if(args[12] >= 0)
        args[12] = vj_audio_beat_event_clampi(args[12], 0, 64);
    else
        args[12] = -1;


    if(veejay_audio_beat_push_config_ex(v,
                                      args[2],
                                      args[3],
                                      args[4],
                                      args[5],
                                      args[10],
                                      args[11]) < 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO-BEAT] Unable to apply UI beat detector config");
        return;
    }

    vj_audio_beat_set_action(&v->settings->audio_beat, args[1]);
    vj_audio_beat_set_pulse_ms(&v->settings->audio_beat, args[6]);
    vj_audio_beat_set_gate_ms(&v->settings->audio_beat, args[7]);
    vj_audio_beat_set_auto_mode(&v->settings->audio_beat, args[8]);
    vj_audio_beat_set_auto_amount(&v->settings->audio_beat, args[9]);
    vj_audio_beat_set_monitor_latency_ms(&v->settings->audio_beat, args[12]);

    vj_audio_beat_event_auto_mode_cache = args[8];
    vj_audio_beat_event_auto_amount_cache = args[9];

    enabled = args[0] ? 1 : 0;
    if(enabled) {
        int action = atomic_load_int(&v->settings->audio_beat.action_mode);
        int safe_action = vj_event_audio_beat_sanitize_action(v, action);
        if(safe_action != action)
            vj_audio_beat_set_action(&v->settings->audio_beat, safe_action);
    }
    rc = veejay_audio_beat_set_enabled(v, enabled);

    if(rc < 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "[AUDIO-BEAT] Unable to %s beat detector after UI config",
                   enabled ? "enable" : "disable");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] UI config enabled=%d action=%s(%d) hold=%dms cooldown=%dms threshold=%d channels=%d pulse=%dms gate=%dms auto_mode=%s(%d) auto_amount=%d scratch=%d source_loss_pause=%d monitor_latency=%d",
               rc,
               vj_audio_beat_event_action_name(args[1]),
               args[1],
               args[2], args[3], args[4], args[5],
               args[6], args[7],
               vj_audio_beat_event_auto_mode_name(args[8]),
               args[8],
               args[9],
               args[10],
               args[11],
               vj_audio_beat_get_monitor_latency_ms(&v->settings->audio_beat));
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_freeze(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { -1 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;

    if(veejay_audio_beat_push_config(v, args[0], -1, -1, -1) < 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO] Unable to set beat hold time");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO, "[AUDIO] Beat hold time set to %d ms", args[0]);
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_cooldown(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { -1 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;

    if(veejay_audio_beat_push_config(v, -1, args[0], -1, -1) < 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO] Unable to set beat cooldown");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO, "[AUDIO] Beat cooldown set to %d ms", args[0]);
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_threshold(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { -1 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if (!vj_event_audio_beat_ready(v))
        return;

    if (veejay_audio_beat_push_config(v, -1, -1, args[0], -1) < 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO] Unable to set beat threshold");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO, "[AUDIO] Beat threshold set to %d", args[0]);
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_scratch_sensitivity(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { 50 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;

    args[0] = vj_audio_beat_event_clampi(args[0], 0, 100);
    vj_audio_beat_set_scratch_sensitivity(&v->settings->audio_beat, args[0]);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] Scratch sensitivity set to %d",
               args[0]);
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_source_loss_pause(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { 1 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;

    args[0] = args[0] ? 1 : 0;
    vj_audio_beat_set_source_loss_pause(&v->settings->audio_beat, args[0]);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] Source-loss pause %s",
               args[0] ? "enabled" : "disabled");
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_monitor_latency(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { -1 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;

    if(args[0] >= 0)
        args[0] = vj_audio_beat_event_clampi(args[0], 0, 64);
    else
        args[0] = -1;

    vj_audio_beat_set_monitor_latency_ms(&v->settings->audio_beat, args[0]);

    if(args[0] < 0)
        veejay_msg(VEEJAY_MSG_INFO, "[AUDIO-BEAT] Monitor latency set to auto");
    else
        veejay_msg(VEEJAY_MSG_INFO,
                   "[AUDIO-BEAT] Monitor latency set to %d ms",
                   args[0]);
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_channels(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { -1 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if (!vj_event_audio_beat_ready(v))
        return;

    if (veejay_audio_beat_push_config(v, -1, -1, -1, args[0]) < 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO] Unable to set beat input channels");
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO, "[AUDIO] Beat input channels set to %d", args[0]);
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_action(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { VJ_AUDIO_BEAT_ACTION_AUTO_FX };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;

    args[0] = vj_event_audio_beat_sanitize_action(v, args[0]);

    vj_audio_beat_set_action(&v->settings->audio_beat, args[0]);

    veejay_msg(VEEJAY_MSG_INFO,
            "[AUDIO-BEAT] Action mode set to %s(%d)",
            vj_audio_beat_event_action_name(args[0]),
            args[0]);
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_pulse(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { 180 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;

    vj_audio_beat_set_pulse_ms(&v->settings->audio_beat, args[0]);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] Beat pulse duration set to %d ms",
               vj_audio_beat_event_clampi(args[0], 20, 2000));
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_gate(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { 90 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;

    vj_audio_beat_set_gate_ms(&v->settings->audio_beat, args[0]);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] Beat gate duration set to %d ms",
               vj_audio_beat_event_clampi(args[0], 10, 1000));
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_auto_mode(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { VJ_AUDIO_BEAT_AUTO_PRIMARY_MOTION };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;

    args[0] = vj_audio_beat_event_clampi(args[0], VJ_AUDIO_BEAT_AUTO_OFF, VJ_AUDIO_BEAT_AUTO_CHAOS);
    vj_audio_beat_set_auto_mode(&v->settings->audio_beat, args[0]);
    vj_audio_beat_event_auto_mode_cache = args[0];

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] Auto-fx mode set to %s(%d)",
               vj_audio_beat_event_auto_mode_name(args[0]),
               args[0]);
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_auto_amount(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    int args[1] = { 75 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!vj_event_audio_beat_ready(v))
        return;

    args[0] = vj_audio_beat_event_clampi(args[0], 0, VJ_AUDIO_BEAT_AUTO_AMOUNT_MAX);
    vj_audio_beat_set_auto_amount(&v->settings->audio_beat, args[0]);
    vj_audio_beat_event_auto_amount_cache = args[0];

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] Auto-fx amount set to %d%s",
               args[0],
               args[0] > VJ_AUDIO_BEAT_AUTO_AMOUNT_UI_MAX ? " (performance overdrive)" : "");
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_auto_reset(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;

    (void)format;
    (void)ap;

    if(!vj_event_audio_beat_ready(v))
        return;

    vj_audio_beat_auto_reset(&v->settings->audio_beat);

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] Auto-fx mapping reset");
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_audio_beat_state(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    vj_audio_beat_shared_t *s;
    vj_audio_beat_snapshot_t snap;
    char payload[832];
    char fline[896];
    int n;

    (void)format;
    (void)ap;

    if(!vj_event_audio_beat_ready(v))
    {
        format_msg_safe(fline, sizeof(fline), "");
        SEND_MSG(v, fline);
        return;
    }

    s = &v->settings->audio_beat;

    if(vj_audio_beat_get_snapshot(s, &snap) < 0)
    {
        format_msg_safe(fline, sizeof(fline), "");
        SEND_MSG(v, fline);
        return;
    }

    n = snprintf(payload,
                 sizeof(payload),
                 "%d %d %d %d %d %d %d %ld %ld "
                 "%d %d %d %d %d %d %d %d %d %d %d %d "
                 "%d %d %d %d %d %d %d %d %d %d %d %d %d %d %d",
                 snap.enabled,
                 snap.open,
                 atomic_load_int(&s->running),
                 atomic_load_int(&s->paused_by_beat),
                 snap.channels,
                 snap.sample_rate,
                 snap.hit_seq,
                 snap.hits,
                 snap.beat_age_ms,
                 vj_audio_beat_event_q1000(snap.level),
                 vj_audio_beat_event_q1000(snap.envelope),
                 vj_audio_beat_event_q1000(snap.transient),
                 vj_audio_beat_event_q1000(snap.flux),
                 vj_audio_beat_event_q1000(snap.bass),
                 vj_audio_beat_event_q1000(snap.mid),
                 vj_audio_beat_event_q1000(snap.high),
                 vj_audio_beat_event_q1000(snap.band_balance),
                 vj_audio_beat_event_q1000(snap.beat_pulse),
                 vj_audio_beat_event_q1000(snap.beat_gate),
                 vj_audio_beat_event_q1000(snap.beat_toggle),
                 vj_audio_beat_event_q100(snap.bpm),
                 vj_audio_beat_event_q1000(snap.beat_trail_length),
                 vj_audio_beat_event_q1000(snap.beat_density),
                 atomic_load_int(&s->action_mode),
                 atomic_load_int(&s->freeze_ms),
                 atomic_load_int(&s->cooldown_ms),
                 atomic_load_int(&s->threshold),
                 atomic_load_int(&s->input_channels_request),
                 atomic_load_int(&s->pulse_ms),
                 atomic_load_int(&s->gate_ms),
                 vj_audio_beat_event_auto_mode_cache,
                 vj_audio_beat_event_auto_amount_cache,
                 vj_audio_beat_get_scratch_sensitivity(s),
                 vj_audio_beat_get_source_loss_pause(s),
                 vj_audio_beat_get_monitor_latency_ms(s),
                 vj_audio_beat_get_effective_latency_ms(s));

    if(n < 0 || n >= (int)sizeof(payload))
    {
        format_msg_safe(fline, sizeof(fline), "");
        SEND_MSG(v, fline);
        return;
    }

    format_msg_safe(fline, sizeof(fline), payload);
    SEND_MSG(v, fline);
#else
    veejay_t *v = (veejay_t *)ptr;
    char fline[16];

    (void)format;
    (void)ap;

    format_msg_safe(fline, sizeof(fline), "");
    SEND_MSG(v, fline);
#endif
}

void vj_event_audio_beat_status(void *ptr, const char format[], va_list ap)
{
#ifdef HAVE_JACK
    veejay_t *v = (veejay_t *)ptr;
    vj_audio_beat_shared_t *s;
    vj_audio_beat_snapshot_t snap;
    int action;
    int auto_mode;
    int auto_amount;
    int bpm100;
    int level_pct;
    int envelope_pct;
    int transient_pct;
    int flux_pct;
    int bass_pct;
    int mid_pct;
    int high_pct;

    (void)format;
    (void)ap;

    if(!vj_event_audio_beat_ready(v))
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO-BEAT] Beat detector is not available");
        return;
    }

    s = &v->settings->audio_beat;

    if(vj_audio_beat_get_snapshot(s, &snap) < 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "[AUDIO-BEAT] Unable to read beat detector status");
        return;
    }

    action = atomic_load_int(&s->action_mode);
    auto_mode = vj_audio_beat_event_auto_mode_cache;
    auto_amount = vj_audio_beat_event_auto_amount_cache;
    bpm100 = vj_audio_beat_event_q100(snap.bpm);
    level_pct = (vj_audio_beat_event_q1000(snap.level) + 5) / 10;
    envelope_pct = (vj_audio_beat_event_q1000(snap.envelope) + 5) / 10;
    transient_pct = (vj_audio_beat_event_q1000(snap.transient) + 5) / 10;
    flux_pct = (vj_audio_beat_event_q1000(snap.flux) + 5) / 10;
    bass_pct = (vj_audio_beat_event_q1000(snap.bass) + 5) / 10;
    mid_pct = (vj_audio_beat_event_q1000(snap.mid) + 5) / 10;
    high_pct = (vj_audio_beat_event_q1000(snap.high) + 5) / 10;

    veejay_msg(VEEJAY_MSG_INFO,
               "[AUDIO-BEAT] status enabled=%d open=%d running=%d paused=%d channels=%d rate=%dHz level=%d%% envelope=%d%% transient=%d%% flux=%d%% bands=%d/%d/%d%% bpm=%d.%02d hits=%ld age=%ldms seq=%d action=%s(%d) hold=%dms cooldown=%dms threshold=%d scratch=%d source_loss_pause=%d monitor_latency=%d heard_latency=%dms pulse=%dms gate=%dms auto_mode=%s(%d) auto_amount=%d",
               snap.enabled,
               snap.open,
               atomic_load_int(&s->running),
               atomic_load_int(&s->paused_by_beat),
               snap.channels,
               snap.sample_rate,
               level_pct,
               envelope_pct,
               transient_pct,
               flux_pct,
               bass_pct,
               mid_pct,
               high_pct,
               bpm100 / 100,
               bpm100 % 100,
               snap.hits,
               snap.beat_age_ms,
               snap.hit_seq,
               vj_audio_beat_event_action_name(action),
               action,
               atomic_load_int(&s->freeze_ms),
               atomic_load_int(&s->cooldown_ms),
               atomic_load_int(&s->threshold),
               vj_audio_beat_get_scratch_sensitivity(s),
               vj_audio_beat_get_source_loss_pause(s),
               vj_audio_beat_get_monitor_latency_ms(s),
               vj_audio_beat_get_effective_latency_ms(s),
               atomic_load_int(&s->pulse_ms),
               atomic_load_int(&s->gate_ms),
               vj_audio_beat_event_auto_mode_name(auto_mode),
               auto_mode,
               auto_amount);
#else
    (void)ptr;
    (void)format;
    (void)ap;
#endif
}

void vj_event_color_vibrance(void *ptr, const char format[], va_list ap) {
    veejay_t *v = (veejay_t*) ptr;
    video_playback_setup *settings = v->settings;

    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);

    int cur_val = atomic_load_int(&settings->color_vibrance);

    cur_val += args[0];
    if( cur_val < 0 )
        cur_val = 0;
    else if (cur_val > 255 )
        cur_val = 255;

    atomic_exchange_int(&settings->color_vibrance, cur_val);

    veejay_msg(VEEJAY_MSG_INFO, "Set color vibrance to %d", cur_val);
}

void vj_event_effect_inc(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);  
    if(!SAMPLE_PLAYING(v) && !STREAM_PLAYING(v))
    {
        p_invalid_mode();
        return;
    }
    
    int max_fx_id = vje_get_last_id();

    v->uc->key_effect += args[0];
    while(!vje_is_valid( v->uc->key_effect ) ) {
        v->uc->key_effect += args[0];
        if( v->uc->key_effect > vje_max_space() )
            break;
    }
    
    if(v->uc->key_effect < VJ_IMAGE_EFFECT_MIN) 
        v->uc->key_effect = VJ_IMAGE_EFFECT_MIN;

    if(v->uc->key_effect > max_fx_id )
        v->uc->key_effect = VJ_IMAGE_EFFECT_MIN;
    if(v->uc->key_effect > VJ_VIDEO_EFFECT_MAX && v->uc->key_effect < VJ_PLUGIN)
        v->uc->key_effect = VJ_PLUGIN;

    veejay_msg(VEEJAY_MSG_INFO,"Selected FX [%d] [%s]",
            v->uc->key_effect, vje_get_description(v->uc->key_effect));

}

void vj_event_effect_dec(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);
    if(!SAMPLE_PLAYING(v) && !STREAM_PLAYING(v))
    {
        p_invalid_mode();
        return;
    }

    int max_fx_id = vje_get_last_id();

    v->uc->key_effect -= args[0];
    while(!vje_is_valid( v->uc->key_effect ) ) {
        v->uc->key_effect -= args[0];
        if(v->uc->key_effect < VJ_IMAGE_EFFECT_MIN)
            break;
    }
    
    if(v->uc->key_effect < VJ_IMAGE_EFFECT_MIN) 
        v->uc->key_effect = max_fx_id;

    if(v->uc->key_effect > max_fx_id )
        v->uc->key_effect = max_fx_id;
    if(v->uc->key_effect > VJ_VIDEO_EFFECT_MAX && v->uc->key_effect < VJ_PLUGIN)
        v->uc->key_effect = VJ_PLUGIN;

    veejay_msg(VEEJAY_MSG_INFO,"Selected FX [%d] [%s]",
            v->uc->key_effect, vje_get_description(v->uc->key_effect));
}

void vj_event_effect_add(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(SAMPLE_PLAYING(v)) 
    {   
        int c = sample_get_selected_entry(v->uc->sample_id);

        if ( sample_chain_add( v->uc->sample_id, c, v->uc->key_effect, args[0] ))
        {
            veejay_msg(VEEJAY_MSG_INFO,"Added Effect %s on chain entry %d (state: %s)",
                vje_get_description(v->uc->key_effect),
                c,
                args[0] == 1 ? "enabled" :"disabled"
            );
            v->uc->chain_changed = 1;
        }
    }
    if(STREAM_PLAYING(v))
    {
        int c = vj_tag_get_selected_entry(v->uc->sample_id);
        if ( vj_tag_set_effect( v->uc->sample_id, c, v->uc->key_effect, args[0] ))
        {
            veejay_msg(VEEJAY_MSG_INFO,"Added Effect %s on chain entry %d (state: %s)",
                vje_get_description(v->uc->key_effect),
                c,
                args[0] == 1 ? "enabled" :"disabled"
            );
            v->uc->chain_changed = 1;
        }
    }

}

static void vj_event_misc_record_dispatch_start(veejay_t *v, int autoplay)
{
    int frames = 0;

    if(!v || !v->settings)
        return;

    autoplay = autoplay ? 1 : 0;

    if(v->settings->sample_record || v->settings->tag_record || v->settings->offline_record) {
        veejay_msg(VEEJAY_MSG_WARNING, "[REC] Recorder is already active");
        return;
    }

    if(v->seq->active || SAMPLE_PLAYING(v)) {
        vj_event_trigger_function(v, vj_event_sample_rec_start, 2, "%d %d", &frames, &autoplay);
        return;
    }

    if(STREAM_PLAYING(v)) {
        frames = vj_tag_buffer_active(v->uc->sample_id) ? vj_tag_get_buffer_duration(v->uc->sample_id) : vj_tag_get_n_frames(v->uc->sample_id);
        if(frames < 1)
            frames = 1;
        vj_event_trigger_function(v, vj_event_tag_rec_start, 2, "%d %d", &frames, &autoplay);
        return;
    }

    p_invalid_mode();
}

void vj_event_misc_start_rec_auto(void *ptr, const char format[], va_list ap)
{
    (void)format;
    (void)ap;
    vj_event_misc_record_dispatch_start((veejay_t*)ptr, 1);
}

void vj_event_misc_start_rec(void *ptr, const char format[], va_list ap)
{
    (void)format;
    (void)ap;
    vj_event_misc_record_dispatch_start((veejay_t*)ptr, 0);
}

void vj_event_misc_stop_rec(void *ptr, const char format[], va_list ap)
{
    (void)format;
    (void)ap;

    veejay_t *v = (veejay_t*)ptr;
    if(!v || !v->settings)
        return;

    if(v->settings->sample_record || v->seq->rec_id) {
        vj_event_trigger_function(v, vj_event_sample_rec_stop, 0, "");
        return;
    }

    if(v->settings->tag_record) {
        vj_event_trigger_function(v, vj_event_tag_rec_stop, 0, "");
        return;
    }

    if(v->settings->offline_record) {
        vj_event_trigger_function(v, vj_event_tag_rec_offline_stop, 0, "");
        return;
    }

    veejay_msg(VEEJAY_MSG_WARNING, "[REC] Recorder is not active");
}


void vj_event_resume_id(void *ptr, const char format[], va_list ap)
{
    veejay_t *v=  (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format, ap);

    if(STREAM_PLAYING(v)) {
        vj_event_select_id(ptr,format,ap);
    }
    else if(SAMPLE_PLAYING(v)) {
        int sample_id = (v->uc->sample_key*12)-12 + args[0];
        if(sample_exists(sample_id)) {
            veejay_change_playback_mode_transition(v, VJ_PLAYBACK_MODE_SAMPLE, sample_id);
            
            int transition_armed = v->uc && atomic_load_int(&v->settings->transition.active) &&
                                   v->settings->transition.next_type == VJ_PLAYBACK_MODE_SAMPLE &&
                                   v->settings->transition.next_id == sample_id;
            
            if(!transition_armed) {
                long pos = sample_get_resume(sample_id);
#ifdef HAVE_JACK
                vj_event_sample_audio_sync_seek_rearm_current(v, pos, "sample-restart-pre");
#endif
                veejay_set_frame(v, pos );
#ifdef HAVE_JACK
                vj_event_sample_audio_sync_seek_rearm_current(v, pos, "sample-restart");
#endif
                veejay_msg(VEEJAY_MSG_DEBUG, "Sample %d continues with frame %d", sample_id, pos );
            }
        }
    }   

}


void vj_event_select_id(void *ptr, const char format[], va_list ap)
{
    veejay_t *v=  (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format, ap);
    if(!STREAM_PLAYING(v))
    { 
        int sample_id = (v->uc->sample_key*12)-12 + args[0];
        if(sample_exists(sample_id))
        {
            veejay_change_playback_mode_transition( v, VJ_PLAYBACK_MODE_SAMPLE, sample_id);
            vj_event_print_sample_info(v,sample_id);
        }
        else
        {
            veejay_msg(VEEJAY_MSG_ERROR,"Selected sample %d does not exist",sample_id);
        }
    }   
    else
    {
        int sample_id = (v->uc->sample_key*12)-12 + args[0];
        if(vj_tag_exists(sample_id ))
        {
            veejay_change_playback_mode_transition(v, VJ_PLAYBACK_MODE_TAG ,sample_id);
        }
        else
        {
            veejay_msg(VEEJAY_MSG_INFO,"Selected stream %d does not exist",sample_id);
        }
    }

}

void vj_event_select_bank(void *ptr, const char format[], va_list ap) 
{
    veejay_t *v =(veejay_t*) ptr;
    int args[1];

    P_A(args,sizeof(args),NULL,0,format,ap);
    if(args[0] >= 1 && args[0] <= 9)
    {
        veejay_msg(VEEJAY_MSG_INFO,"Selected bank %d (active sample range is now %d-%d)",args[0],
            (12 * args[0]) - 12 , (12 * args[0]));
        v->uc->sample_key = args[0];
    }
}

static inline void vj_event_print_fx_chain(veejay_t *v, int id, sample_eff_chain **src)
{
    int i, j;

    if (src == NULL)
        return;

    for (i = 0; i < SAMPLE_MAX_EFFECTS; i++)
    {
        sample_eff_chain *e = src[i];

        if (e == NULL)
            continue;

        int effect_id = e->effect_id;

        if (effect_id <= 0 || effect_id == -1)
            continue;

        char tmp[256];
        size_t pos = 0;

        tmp[0] = '\0';

        int n_params = vje_get_num_params(effect_id);
        if (n_params > SAMPLE_MAX_PARAMETERS)
            n_params = SAMPLE_MAX_PARAMETERS;

        for (j = 0; j < n_params; j++)
        {
            int written = snprintf(
                tmp + pos,
                sizeof(tmp) - pos,
                "P%d = %d ",
                j,
                e->arg[j]
            );

            if (written < 0)
                break;

            if ((size_t) written >= sizeof(tmp) - pos)
            {
                pos = sizeof(tmp) - 1;
                break;
            }

            pos += (size_t) written;
        }

        veejay_msg(VEEJAY_MSG_INFO,
            "%02d | %03d | %s | beat %s | anim %s | vol %03d | %s %s {%s}",
            i,
            effect_id,
            e->e_flag ? "on " : "off",
            e->beat_flag ? "on " : "off",
            e->kf_status ? "on " : "off",
            e->volume,
            vje_get_description(effect_id),
            (vje_get_subformat(effect_id) == 1 ? "2x2" : "1x1"),
            tmp
        );

        if (vje_get_extra_frame(effect_id) == 1)
        {
            int source_type = e->source_type;
            int channel = e->channel;
            int sample_speed = 0;

            if (source_type == VJ_TAG_TYPE_NONE)
                sample_speed = sample_get_speed(channel);

            veejay_msg(VEEJAY_MSG_INFO,
                "Mixing with %s %d at speed %d, position %d",
                (source_type == VJ_TAG_TYPE_NONE ? "sample" : "stream"),
                channel,
                sample_speed,
                sample_get_resume(id)
            );
        }
    }
}

void vj_event_print_tag_info(veejay_t *v, int id) 
{
    char description[100];
    char source[255];
    char title[150];
    vj_tag_get_descriptive(id,description);
    vj_tag_get_description(id, title);
    vj_tag_get_source_name(id, source, sizeof(source));

    if(v->settings->tag_record) {
        veejay_msg(VEEJAY_MSG_INFO, "Stream '%s' [%d]/[%d] [%s] [transition%sactive (shape n°%02d>%d frames)] [recorded: %06ld frames]",
            title,id,vj_tag_size(),description,
            (vj_tag_get_transition_active(id) == 1 ? " " : " not " ),
            vj_tag_get_transition_shape(id),
            vj_tag_get_transition_length(id),
            vj_tag_get_encoded_frames(id));
    }
    else {
        veejay_msg(VEEJAY_MSG_INFO, "Stream '%s' [%d]/[%d] [%s] [transition%sactive (shape n°%02d>%d frames)]",
            title,id,vj_tag_size(),description,
            (vj_tag_get_transition_active(id) == 1 ? " " : " not " ),
            vj_tag_get_transition_shape(id),
            vj_tag_get_transition_length(id));
    }

    vj_event_print_fx_chain(v, id, vj_tag_get_effect_chain(id));
}

void vj_event_create_effect_bundle(veejay_t * v, char *buf, int key_id, int key_mod )
{
    char prefix[20];
    int i ,y,j;
    int num_cmd = 0;
    int id = v->uc->sample_id;
    int event_id = 0;
    int bunlen=0;

    if(!SAMPLE_PLAYING(v) && !STREAM_PLAYING(v)) 
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot take snapshot of Effect Chain");
        return;
    }

    char *blob = get_print_buf( 50 * SAMPLE_MAX_EFFECTS );
    if(!blob) {
        return;
    }

    for (i = 0; i < SAMPLE_MAX_EFFECTS; i++)
    {
        y = (SAMPLE_PLAYING(v) ? sample_get_effect_any(id, i) : vj_tag_get_effect_any(id,i) );
        if (y != -1)
        {
            num_cmd++;
        }
    }
    if(num_cmd < 0) 
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Effect Chain is empty" );    
        free(blob);     
        return;
    }

    for (i=0; i < SAMPLE_MAX_EFFECTS; i++)
    {
        y = (SAMPLE_PLAYING(v) ? sample_get_effect_any(id, i) : vj_tag_get_effect_any(id,i) );
        if( y != -1)
        {
            //int entry = i;
            int effect_id = y;
            if(effect_id != -1)
            {
                char bundle[1024];
                int np = vje_get_num_params(y);
                snprintf(bundle, sizeof(bundle), "%03d:0 %d %d 1", VIMS_CHAIN_ENTRY_SET_PRESET, i, effect_id);
                    for (j = 0; j < np; j++)
                {
                    char svalue[32];
                    int value = (SAMPLE_PLAYING(v) ? sample_get_effect_arg(id, i, j) : vj_tag_get_effect_arg(id,i,j));
                    if(value != -1)
                    {
                        if(j == (np-1))
                            snprintf(svalue, sizeof(svalue), " %d;", value);
                        else 
                            snprintf(svalue, sizeof(svalue), " %d", value);
                        veejay_strncat( bundle, svalue, strlen(svalue));
                    }
                }
                int blen = strlen(bundle);
                veejay_strncpy( blob+bunlen, bundle,blen);
                bunlen += blen;
            }
        }
    }
    snprintf(prefix, sizeof(prefix), "BUN:%03d{", num_cmd);
    snprintf(buf, 4096, "%s%s}", prefix, blob);
    event_id = vj_event_suggest_bundle_id();

    if(event_id <= 0 )  
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Cannot add more bundles");
    }
    else {
        vj_msg_bundle *m = vj_event_bundle_new( buf, event_id);
        if(!m)
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to create new Bundle");
        }
        else {
            if(!vj_event_bundle_store(m))
                veejay_msg(VEEJAY_MSG_ERROR, "Error storing Bundle %d", event_id);
        }
    }

    free(blob);
}


void vj_event_print_sample_info(veejay_t *v, int id) 
{
    video_playback_setup *s = v->settings;
    char timecode[48];
    char curtime[48];
    char sampletitle[SAMPLE_MAX_DESCR_LEN];
    MPEG_timecode_t tc;
    y4m_ratio_t ratio = mpeg_conform_framerate( (double)v->current_edit_list->video_fps );
    long start = sample_get_startFrame( id );
    long end = sample_get_endFrame( id );
    long speed = sample_get_speed(id);
    long len = (end - start) + 1;

    veejay_memset( &tc,0,sizeof(MPEG_timecode_t));
    mpeg_timecode(&tc, len, mpeg_framerate_code( ratio ),v->current_edit_list->video_fps);
    snprintf(timecode,sizeof(timecode), "%2d:%2.2d:%2.2d:%2.2d", tc.h, tc.m, tc.s, tc.f);

    mpeg_timecode(&tc, atomic_load_long_long(&s->current_frame_num), mpeg_framerate_code(ratio), v->current_edit_list->video_fps);
    snprintf(curtime, sizeof(curtime), "%2d:%2.2d:%2.2d:%2.2d", tc.h, tc.m, tc.s, tc.f);
    sample_get_description( id, sampletitle );

    veejay_msg(VEEJAY_MSG_INFO, 
        "Sample %s [%4d]/[%4d]\t[duration: %s | %8ld] @%8lld %s",
        sampletitle,id,sample_size(),timecode,len, atomic_load_long_long(&s->current_frame_num),
        curtime);
    
    if(sample_encoder_active(v->uc->sample_id))
    {
        veejay_msg(VEEJAY_MSG_INFO, "REC %09d\t[timecode: %s | %8lld ]",
            sample_get_frames_left(v->uc->sample_id),
            curtime,atomic_load_long_long(&s->current_frame_num));

    }
    
    veejay_msg(VEEJAY_MSG_INFO, 
        "[%09ld]>[%09ld]@%4.2f [speed %d] [%s-loop] [transition%sactive (shape n°%02d>%d frames)]",
        start,end, (float)speed * v->current_edit_list->video_fps,speed,
        (sample_get_looptype(id) == 2 ? "pingpong" : (sample_get_looptype(id)==1 ? "normal" : (sample_get_looptype(id)==3 ? "random" : "no"))),
        (sample_get_transition_active(id) == 1 ? " " : " not " ), sample_get_transition_shape(id), sample_get_transition_length(id));

    if(  sample_get_editlist(id) == v->current_edit_list ) {
        veejay_msg(VEEJAY_MSG_DEBUG, "Sample is using EDL from plain video");
    } else {
        veejay_msg(VEEJAY_MSG_DEBUG, "Sample is using its own EDL");
    }

    vj_event_print_fx_chain(v, id, sample_get_effect_chain(id));
}

void vj_event_print_plain_info(void *ptr, int x)
{
    veejay_t *v = (veejay_t*) ptr;
    if( PLAIN_PLAYING(v)) vj_el_print( v->edit_list );
}

void vj_event_print_info(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1];
    P_A(args,sizeof(args),NULL,0,format,ap);
    if(args[0]==0)
    {
        args[0] = v->uc->sample_id;
    }

    vj_event_print_plain_info(v,args[0]);

    if( SAMPLE_PLAYING(v) && sample_exists(args[0])  )
    {   
        vj_event_print_sample_info( v, args[0] );
    }
    if( STREAM_PLAYING(v) && vj_tag_exists(args[0]) )
    {
        vj_event_print_tag_info(v, args[0]) ;
    }
}

void vj_event_send_track_list(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    vj_reply_buf_t r;

    if(!vj_reply_buf_init(&r, 99999))
        return;

    int n = vj_tag_highest();
    for (int i = 0; i <= n; i++)
    {
        if (vj_tag_exists(i))
        {
            vj_tag *tag = vj_tag_get(i);
            if (tag->source_type == VJ_TAG_TYPE_NET)
            {
                char space[320];
                snprintf(space,
                         sizeof(space),
                         "%s %d %d",
                         tag->source_name,
                         tag->video_channel,
                         tag->id);
                if(!vj_reply_buf_add_msg(&r, space))
                    break;
            }
        }
    }

    char *s_print_buf = vj_reply_buf_finish(&r, 5);
    if(!s_print_buf)
        return;
    SEND_MSG(v, s_print_buf);
    free(s_print_buf);
}

void vj_event_send_tag_list(void *ptr, const char format[], va_list ap)
{
    int args[1];
    veejay_t *v = (veejay_t*)ptr;
    vj_reply_buf_t r;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    int start_from_tag = 1;
    if (args[0] > 0)
        start_from_tag = args[0];

    if(!vj_reply_buf_init(&r, 99999))
        return;

    int n = vj_tag_highest();
    for (int i = start_from_tag; i <= n; i++)
    {
        if (vj_tag_exists(i))
        {
            vj_tag *tag = vj_tag_get(i);
            char source_name[255];
            vj_tag_get_source_name(i, source_name, sizeof(source_name));

            char line[512];
            int line_len = snprintf(line, sizeof(line), "%05d%02d%03d%03d%03d%03d%03zu%s",
                i,
                vj_tag_get_type(i),
                tag->color_r,
                tag->color_g,
                tag->color_b,
                tag->opacity,
                strlen(source_name),
                source_name
            );

            if (line_len < 0 || line_len >= (int)sizeof(line))
                continue;

            /* the 5 digit header limits the reply; clients continue from the last id */
            if(!vj_reply_buf_add_msg(&r, line))
                break;
        }
    }

    char *s_print_buf = vj_reply_buf_finish(&r, 5);
    if(!s_print_buf)
        return;
    SEND_MSG(v, s_print_buf);
    free(s_print_buf);
}

static char *_vj_event_gatter_sample_info(veejay_t *v, int id)
{
    char description[SAMPLE_MAX_DESCR_LEN];
    sample_get_description(id, description);
    
    char timecode[20];
    MPEG_timecode_t tc;
    y4m_ratio_t ratio = mpeg_conform_framerate((double)v->current_edit_list->video_fps);
    
    int start_frame = sample_get_startFrame(id);
    int end_frame   = sample_get_endFrame(id);
    
    mpeg_timecode(&tc, (end_frame - start_frame + 1),
                  mpeg_framerate_code(ratio), v->current_edit_list->video_fps);

    snprintf(timecode, sizeof(timecode), "%02d:%02d:%02d:%02d",
             tc.h, tc.m, tc.s, tc.f);

    size_t dlen = strlen(description);
    if(dlen > 999) dlen = 999;
    size_t tlen = strlen(timecode);
    if(tlen > 999) tlen = 999;
    int body_len = 3 + (int)dlen + 3 + (int)tlen + 1 + 4;

    char *s_print_buf = get_print_buf(8 + body_len + 1);
    if(!s_print_buf) return NULL;

    char *p = s_print_buf;
    size_t rem = 8 + body_len + 1;

    int n = snprintf(p, rem, "%08d", body_len);
    p += n; rem -= n;

    p = format_msg_safe(p, rem, description);
    rem = (s_print_buf + (8 + body_len + 1)) - p;

    p = format_msg_safe(p, rem, timecode);
    rem = (s_print_buf + (8 + body_len + 1)) - p;

    *p++ = '\0'; 
    snprintf(p, 5, "%04d", id);
    
    return s_print_buf;
}

static char * _vj_event_gatter_stream_info(veejay_t *v, int id)
{
    char description[SAMPLE_MAX_DESCR_LEN];
    char source[255];
    int  stream_type = vj_tag_get_type(id);
    
    vj_tag_get_source_name(id, source, sizeof(source));
    vj_tag_get_description(id, description);
    
    size_t dlen = strlen(description);
    if (dlen > 999) dlen = 999;
    
    size_t tlen = strlen(source);
    if (tlen > 999) tlen = 999;

    int body_len = 3 + (int)dlen + 3 + (int)tlen + 2 + 2;

    char *s_print_buf = get_print_buf(8 + body_len + 1);
    if (!s_print_buf) return NULL;

    char *p = s_print_buf;
    size_t rem = 8 + body_len + 1;

    int n = snprintf(p, rem, "%08d", body_len);
    p += n; rem -= n;

    p = format_msg_safe(p, rem, description);
    rem = (s_print_buf + (8 + body_len + 1)) - p;

    p = format_msg_safe(p, rem, source);
    rem = (s_print_buf + (8 + body_len + 1)) - p;

    snprintf(p, rem, "%02d%02d", stream_type, id);

    return s_print_buf;
}

void vj_event_send_sample_info(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    char *s_print_buf = NULL;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if (args[1] == 0) {
        SAMPLE_DEFAULTS(args[0]);
        if (sample_exists(args[0]))
            s_print_buf = _vj_event_gatter_sample_info(v, args[0]);
    } 
    else if (args[1] == 1) {
        STREAM_DEFAULTS(args[0]);
        if (vj_tag_exists(args[0]))
            s_print_buf = _vj_event_gatter_stream_info(v, args[0]);
    }

    if (s_print_buf == NULL) {
        s_print_buf = get_print_buf(9);
        if (s_print_buf) {
            snprintf(s_print_buf, 9, "%08d", 0);
        }
    }

    if (s_print_buf) {
        SEND_MSG(v, s_print_buf);
        free(s_print_buf); 
    }
}


void    vj_event_get_image_part         (   void *ptr,  const char format[],    va_list ap  )
{
    veejay_t *v = (veejay_t*)ptr;
    int args[5];
    P_A(args,sizeof(args),NULL,0,format,ap);

    int w=0,h=0,x=0,y=0;
    int y_only = 0;
    x = args[0]; 
    y = args[1];
    w = args[2];
    h = args[3];
    y_only = args[4];

    if( y_only < 0 || y_only > 1 ) {
        veejay_msg(0,"Please specify 0 for full chroma, 1 for luminance only (greyscale)");
        SEND_MSG(v, "00000000" );
        return;
    }

    if( x < 0 || x > v->video_output_width || y < 0 || y > v->video_output_height ||
            w < 0 || w > (v->video_output_width - x) ||
            h < 0 || h > (v->video_output_height -y) )
    {
        veejay_msg(0, "Invalid image region, use [start x, start y, box width, box height]");
        SEND_MSG(v, "00000000" );
        return;
    }

    VJFrame frame;
    veejay_memcpy(&frame, v->effect_frame1, sizeof(VJFrame));
    vj_perform_get_primary_frame( v, frame.data );

    int ux = x;
    int uy = y;

    int uw = w >> v->effect_frame1->shift_h;
    int uh = h >> v->effect_frame1->shift_v;

    ux = ux >> v->effect_frame1->shift_h; 
    uy = uy >> v->effect_frame1->shift_v;

    int result = composite_get_original_frame( v->composite, frame.data,
                          frame.data,
                          v->settings->composite,
                              y,
                          h );

    if( result == -1 ) {
        composite_get_top( v->composite,frame.data, frame.data, v->settings->composite );
    }

    int len = (w * h);
    if( y_only == 0 ) {
        len += (uw * uh);
        len += (uw * uh);
    }

    uint8_t *tmp = (uint8_t*) vj_malloc (sizeof(uint8_t) * len);
    
    if(!tmp) {
        veejay_msg(0, "Memory allocation error");
        SEND_MSG(v, "00000000" );
        return;
    }

    uint8_t *start_addr = tmp;
    unsigned int i,j;

    int nobackplane = 0;
    if( result == -1 )
        nobackplane = 1;

    int bh = ( h - y ); //@ composite copies from row start to row end in new buffer
    if( nobackplane )
        bh = h + y; //@ but if composite has no mirror plane, fetch the pixels directly from final frame

    int bw = w + x; //@ width is unchanged (composite copies image rows)

    for( i = (nobackplane ? y : 0); i < bh; i ++ ) {
        for( j = x; j < bw; j ++ ) {
            *(tmp++) = frame.data[0][i * frame.width + j];
        }
    }

    if( y_only == 0 ) {
        int ubh = (uh - uy);
        if( nobackplane )
            ubh = uh + uy;

        int ubw = uw + ux;

        for( i = (nobackplane ? uy : 0); i < ubh; i ++ ) {
            for( j = ux; j < ubw; j ++ ) {
                *(tmp++) = frame.data[1][i * frame.uv_width + j];
            }
        }

        for( i = (nobackplane ? uy : 0); i < ubh; i ++ ) {
            for( j = ux; j < ubw; j ++ ) {
                *(tmp++) = frame.data[2][i * frame.uv_height + j];
            }
        }
    }

    char header[16];
    snprintf( header, sizeof(header), "%08d",len );
    SEND_DATA(v, header, 8 );
    SEND_DATA(v, start_addr, len );
    free(start_addr);
}

static void vj_event_send_preview_error(veejay_t *v, int extended_preview)
{
    if(extended_preview) {
        SEND_DATA(v, "000000000", 9);
    }
    else {
        SEND_MSG(v, "00000000");
    }
}

static int vj_event_encode_decimal_field(char *dst, size_t digits, uint64_t value)
{
    uint64_t limit = 1;

    if(!dst || digits == 0 || digits > 19)
        return 0;

    for(size_t i = 0; i < digits; i++)
        limit *= 10;

    if(value >= limit)
        return 0;

    for(size_t i = digits; i > 0; i--) {
        dst[i - 1] = (char)('0' + (value % 10));
        value /= 10;
    }

    return 1;
}

static int vj_event_build_legacy_image_header(char *header,
                                              size_t header_size,
                                              size_t payload_len,
                                              uint64_t field4,
                                              uint64_t field2,
                                              int full_range)
{
    if(header_size < 13 ||
       !vj_event_encode_decimal_field(header, 6, (uint64_t)payload_len) ||
       !vj_event_encode_decimal_field(header + 6, 4, field4) ||
       !vj_event_encode_decimal_field(header + 10, 2, field2))
        return 0;

    header[12] = full_range ? '1' : '0';
    return 13;
}

static int vj_event_build_preview_header(char *header,
                                         size_t header_size,
                                         size_t payload_len,
                                         int width,
                                         int height,
                                         int full_range,
                                         int extended_preview)
{
    if(extended_preview) {
        if(header_size < 9 ||
           !vj_event_encode_decimal_field(header, 8, (uint64_t)payload_len))
            return 0;

        header[8] = full_range ? '1' : '0';
        return 9;
    }

    if(width < 0 || height < 0 || width > 9999)
        return 0;

    /* The legacy client decodes with the requested dimensions and ignores
     * these metadata fields. Keep the exact 6/4/2/1 wire layout without
     * rejecting ordinary preview heights above 99 pixels. */
    return vj_event_build_legacy_image_header(header,
                                               header_size,
                                               payload_len,
                                               (uint64_t)width,
                                               (uint64_t)(height % 100),
                                               full_range);
}

/* Copy a locked producer snapshot into tightly packed request-owned storage.
 * Preview scaling/compression can then run without stalling the render thread
 * on the snapshot mutex. The pre-projection protocol does not carry alpha. */
static int vj_event_clone_preview_frame3(const VJFrame *src,
                                         VJFrame *dst,
                                         uint8_t **storage)
{
    size_t y_len;
    size_t uv_len;
    size_t total;
    uint8_t *buffer;

    if(!src || !dst || !storage || !src->data[0] ||
       src->width <= 0 || src->height <= 0 ||
       src->uv_width <= 0 || src->uv_height <= 0 ||
       src->stride[0] < src->width ||
       (src->data[1] && src->stride[1] < src->uv_width) ||
       (src->data[2] && src->stride[2] < src->uv_width))
        return 0;

    y_len = (size_t)src->width * (size_t)src->height;
    uv_len = (size_t)src->uv_width * (size_t)src->uv_height;
    if(y_len > SIZE_MAX - uv_len || y_len + uv_len > SIZE_MAX - uv_len)
        return 0;
    if(y_len > INT_MAX || uv_len > INT_MAX)
        return 0;
    total = y_len + uv_len * 2u;

    buffer = (uint8_t*)vj_malloc(total);
    if(!buffer)
        return 0;

    veejay_memcpy(dst, src, sizeof(*dst));
    dst->data[0] = buffer;
    dst->data[1] = buffer + y_len;
    dst->data[2] = dst->data[1] + uv_len;
    dst->data[3] = NULL;
    dst->format = alpha_fmt_to_yuv(src->format);
    dst->yuv_fmt = alpha_fmt_to_yuv(src->yuv_fmt);
    dst->stride[0] = src->width;
    dst->stride[1] = src->uv_width;
    dst->stride[2] = src->uv_width;
    dst->stride[3] = 0;
    dst->len = (int)y_len;
    dst->uv_len = (int)uv_len;

    for(int y = 0; y < src->height; y++)
        veejay_memcpy(dst->data[0] + (size_t)y * (size_t)src->width,
                      src->data[0] + (size_t)y * (size_t)src->stride[0],
                      (size_t)src->width);

    for(int y = 0; y < src->uv_height; y++) {
        uint8_t *dst_u = dst->data[1] + (size_t)y * (size_t)src->uv_width;
        uint8_t *dst_v = dst->data[2] + (size_t)y * (size_t)src->uv_width;
        if(src->data[1])
            veejay_memcpy(dst_u,
                          src->data[1] + (size_t)y * (size_t)src->stride[1],
                          (size_t)src->uv_width);
        else
            veejay_memset(dst_u, 128, (size_t)src->uv_width);
        if(src->data[2])
            veejay_memcpy(dst_v,
                          src->data[2] + (size_t)y * (size_t)src->stride[2],
                          (size_t)src->uv_width);
        else
            veejay_memset(dst_v, 128, (size_t)src->uv_width);
    }

    *storage = buffer;
    return 1;
}

void    vj_event_get_scaled_image       (   void *ptr,  const char format[],    va_list ap  )
{
    veejay_t *v = (veejay_t*)ptr;
    int args[3];
    P_A(args,sizeof(args),NULL,0,format,ap);

    int w = args[0];
    int h = args[1];
    int view_mode = args[2];
    int max_w = vj_perform_preview_max_width(v);
    int max_h = vj_perform_preview_max_height(v);
    /* Mode 2 is the current active video immediately before viewport mapping.
     * It is deliberately source-agnostic and uses an extended header. */
    const int extended_preview = (view_mode == 2);

    if(w <= 0 || h <= 0 || w > max_w || h > max_h)
    {
        veejay_msg(0, "Invalid image dimension %dx%d requested (max is %dx%d)",w,h,max_w,max_h );
        vj_event_send_preview_error(v, extended_preview);
        return;
    }
    if(view_mode < 0 || view_mode > 2) {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid preview view mode %d", view_mode);
        vj_event_send_preview_error(v, extended_preview);
        return;
    }
    if(!extended_preview && w > 9999) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Legacy preview protocol cannot represent image width %d",
                   w);
        vj_event_send_preview_error(v, 0);
        return;
    }

    size_t dstlen = 0;
    VJFrame frame;
    VJFrame locked_frame;
    uint8_t *snapshot_storage = NULL;
    int preview_locked = 0;
    void *output_preview_token = NULL;
    if(view_mode == 2) {
        if(v->instance_role == VJ_INSTANCE_ROLE_OUTPUT) {
            veejay_output_request_pre_projection_preview(v);
            output_preview_token = veejay_output_lock_pre_projection_preview_frame(v,
                                                                                    &locked_frame);
            preview_locked = output_preview_token != NULL;
        }
        else {
            vj_perform_request_pre_projection_preview(v);
            preview_locked = vj_perform_lock_pre_projection_preview_frame(v,
                                                                           &locked_frame);
        }
        if(!preview_locked) {
            vj_event_send_preview_error(v, extended_preview);
            return;
        }

        if(!vj_event_clone_preview_frame3(&locked_frame,
                                          &frame,
                                          &snapshot_storage)) {
            if(output_preview_token)
                veejay_output_unlock_pre_projection_preview_frame(output_preview_token);
            else
                vj_perform_unlock_pre_projection_preview_frame(v);
            vj_event_send_preview_error(v, extended_preview);
            return;
        }

        if(output_preview_token)
            veejay_output_unlock_pre_projection_preview_frame(output_preview_token);
        else
            vj_perform_unlock_pre_projection_preview_frame(v);
        preview_locked = 0;
        output_preview_token = NULL;
    }
    else {
        veejay_memcpy(&frame, v->effect_frame1, sizeof(VJFrame));
        vj_perform_get_primary_frame(v, frame.data);
    }

    if(view_mode == 1) {
        dstlen = vj_fast_alpha_picture_save_to_mem(&frame, w, h,
                                                   vj_perform_get_preview_buffer(v));
    }
    else if(use_bw_preview_) {
        dstlen = vj_fastbw_picture_save_to_mem(&frame, w, h,
                                               vj_perform_get_preview_buffer(v));
    }
    else {
        dstlen = vj_fast_picture_save_to_mem(&frame, w, h,
                                             vj_perform_get_preview_buffer(v));
    }

    free(snapshot_storage);

    if(preview_locked) {
        if(output_preview_token)
            veejay_output_unlock_pre_projection_preview_frame(output_preview_token);
        else
            vj_perform_unlock_pre_projection_preview_frame(v);
    }

    if(dstlen == 0 ||
       (extended_preview && dstlen > 99999999u) ||
       (!extended_preview && dstlen > 999999u))
    {
        vj_event_send_preview_error(v, extended_preview);
        return;
    }

    char header[13];
    int header_len = vj_event_build_preview_header(header,
                                                    sizeof(header),
                                                    dstlen,
                                                    w,
                                                    h,
                                                    yuv_get_pixel_range(),
                                                    extended_preview);
    if(header_len == 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Unable to encode preview header for %dx%d image (%zu bytes)",
                   w,
                   h,
                   dstlen);
        vj_event_send_preview_error(v, extended_preview);
        return;
    }

    SEND_DATA(v, header, header_len);
    SEND_DATA(v, vj_perform_get_preview_buffer(v), dstlen);

}

void    vj_event_get_cali_image     (   void *ptr,  const char format[],    va_list ap  )
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    int id   = args[0];
    int type = args[1];
    
    if( !vj_tag_exists(id) )
    {
        SEND_MSG(v, "000000000" );
        return;
    }

    int total_len = 0;
    int uv_len    = 0;
    int len       = 0;

    uint8_t *buf = vj_tag_get_cali_buffer( id , type,  &total_len, &len, &uv_len );

    if( buf == NULL ) {
        SEND_MSG(v, "00000000"  );
    }
    else {
        char header[64];
        snprintf( header,sizeof(header), "%03d%08d%06d%06d%06d%06d",8+6+6+6+6,len, len, 0, v->video_output_width, v->video_output_height );
        SEND_MSG( v, header );
        int res = vj_server_send(v->vjs[VEEJAY_PORT_CMD], v->uc->current_link, buf,len);
        if(!res) {
            veejay_msg(0,"Failed to send calibration image. Header: [%s]",header);
        }
    }
}

void    vj_event_toggle_bw( void *ptr, const char format[], va_list ap )
{
    if( use_bw_preview_ )
        use_bw_preview_ = 0;
    else
        use_bw_preview_ = 1;
    veejay_msg(VEEJAY_MSG_INFO, "Live image viewer is %s", (use_bw_preview_ ? "in color" : "in gray" ));
}void vj_event_send_working_dir(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    char str[2048];

    P_A(args, sizeof(args), str, sizeof(str), format, ap);

    filelist_t *list = (filelist_t*)find_media_files(v);
    char *s_print_buf = NULL;

    if (!list)
    {
        s_print_buf = get_print_buf(9);
        snprintf(s_print_buf, 9, "%08d", 0);
    }
    else
    {
        size_t total_len = 0;
        for (int i = 0; i < list->num_files; i++)
        {
            if (list->files[i])
                total_len += 4 + strlen(list->files[i]);
        }

        s_print_buf = get_print_buf(total_len + 9);
        char *p = s_print_buf;
        snprintf(p, 9, "%08zu", total_len);
        p += 8;

        for (int i = 0; i < list->num_files; i++)
        {
            if (!list->files[i])
                continue;

            char tmp[PATH_MAX + 5];
            snprintf(tmp, sizeof(tmp), "%04zu%s", strlen(list->files[i]), list->files[i]);
            p = APPEND_MSG(p, tmp);
        }

        free_media_files(v, list);
    }

    SEND_MSG(v, s_print_buf);
    free(s_print_buf);
}



void    vj_event_get_feedback       (   void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    char message[16];
    char *s_print_buf = get_print_buf(0);

    snprintf(message, sizeof(message), "%d", v->settings->feedback);
    FORMAT_MSG(s_print_buf, message);
    SEND_MSG(v, s_print_buf);
}

void vj_event_send_sample_list(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    int start_from_sample = 1;
    vj_reply_buf_t r;

    P_A(args, sizeof(args), NULL, 0, format, ap);
    if (args[0] > 0)
        start_from_sample = args[0];

    if(!vj_reply_buf_init(&r, 99999999))
        return;

    int n = sample_highest();
    if (n > 1)
    {
        for (int i = start_from_sample; i <= n; i++)
        {
            if (!sample_exists(i))
                continue;

            int start_frame = 0;
            int end_frame = 0;

            if (sample_get_el_position(i, &start_frame, &end_frame) <= 0)
                continue;

            char description[SAMPLE_MAX_DESCR_LEN];
            sample_get_description(i, description);
            size_t dlen = strlen(description);

            char cmd[5 + 9 + 9 + 3 + SAMPLE_MAX_DESCR_LEN];
            int cmd_len = snprintf(cmd, sizeof(cmd), "%05d%09d%09d%03zu%.*s", i, start_frame, end_frame, dlen,(int) dlen, description);
            if (cmd_len <= 0 || cmd_len >= (int)sizeof(cmd))
                continue;

            if(!vj_reply_buf_add_msg(&r, cmd))
                break;
        }
    }

    char *s_print_buf = vj_reply_buf_finish(&r, 8);
    if(!s_print_buf)
        return;
    SEND_MSG(v, s_print_buf);
    free(s_print_buf);
}

void vj_event_send_sample_stack(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[4];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    char message[2048];
    char buffer[2000];
    buffer[0] = '\0';  // initialize buffer

    int sample_id = args[0];
    if (sample_id == 0)
        sample_id = v->uc->sample_id;

    int channel, source, fx_id, offset, sample_len;

    if (SAMPLE_PLAYING(v))
    {
        for (int i = 0; i < SAMPLE_MAX_EFFECTS; i++)
        {
            fx_id = sample_get_effect_any(sample_id, i);
            if (fx_id <= 0)
                continue;

            channel = sample_get_chain_channel(sample_id, i);
            source  = sample_get_chain_source(sample_id, i);
            offset  = sample_get_resume(sample_id);

            sample_len = (source == 0) ? sample_video_length(channel) : vj_tag_get_n_frames(channel);

            char line[64];
            snprintf(line, sizeof(line), "%02d%04d%02d%08d%08d",
                     i, channel, source, offset, sample_len);

            size_t space_left = sizeof(buffer) - strlen(buffer) - 1;
            if (space_left > 0)
                strncat(buffer, line, space_left);
        }
    }
    else if (STREAM_PLAYING(v))
    {
        for (int i = 0; i < SAMPLE_MAX_EFFECTS; i++)
        {
            fx_id = vj_tag_get_effect_any(sample_id, i);
            if (fx_id <= 0)
                continue;

            channel = vj_tag_get_chain_channel(sample_id, i);
            source  = vj_tag_get_chain_source(sample_id, i);
            offset  = 0;

            if (source == 0)
            {
                sample_len = sample_video_length(channel);
                offset     = sample_get_resume(channel);
            }
            else
            {
                sample_len = vj_tag_get_n_frames(channel);
            }

            char line[64];
            snprintf(line, sizeof(line), "%02d%04d%02d%08d%08d",
                     i, channel, source, offset, sample_len);

            size_t space_left = sizeof(buffer) - strlen(buffer) - 1;
            if (space_left > 0)
                strncat(buffer, line, space_left);
        }
    }

    FORMAT_MSG(message, buffer);
    SEND_MSG(v, message);
}

void vj_event_send_stream_args(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[4];
    P_A(args, sizeof(args), NULL, 0, format, ap);

    const char *dummy = "000";

    if (STREAM_PLAYING(v))
    {
        STREAM_DEFAULTS(args[0]);

        if (vj_tag_get_type(args[0]) == VJ_TAG_TYPE_GENERATOR)
        {
            int tagargs[MAX_ARGUMENTS];
            int n_args = 0;
            int id = 0;
            veejay_memset(tagargs, 0, sizeof(tagargs));

            vj_tag_generator_get_args(args[0], tagargs, &n_args, &id);
            if (n_args < 0)
                n_args = 0;
            if (n_args > MAX_ARGUMENTS - 1)
                n_args = MAX_ARGUMENTS - 1;

            char line[8192];
            char *p = line;

            p = vj_sprintf(p, id);
            *p++ = ' ';

            for (int i = 0; i < n_args; i++)
            {
                p = vj_sprintf(p, tagargs[i]);
                *p++ = ' ';
            }

            p = vj_sprintf(p, tagargs[n_args]);
            *p = '\0';

            char fline[8224];
            FORMAT_MSG(fline, line);
            SEND_MSG(v, fline);
            return;
        }
    }

    SEND_MSG(v, dummy);
}

void vj_event_send_generator_list(void *ptr, const char format[], va_list ap)
{
    (void)format;
    (void)ap;

    veejay_t *v = (veejay_t*)ptr;

    int total = 0;
    int *generators = plug_find_all_generator_plugins(&total);

    if (!generators || total <= 0)
    {
        SEND_MSG(v, "00000");
        free(generators);
        return;
    }

    char *print_buf = get_print_buf(total * 128);
    char *p = print_buf;

    for (int i = 0; i < total; i++)
    {
        char *name = plug_get_so_name_by_idx(generators[i]);
        if (!name)
            continue;

        if (strlen(name) > 124)
            name[124] = '\0';

        char line[128];
        snprintf(line, sizeof(line), "%03zu%s", strlen(name), name);
        p = APPEND_MSG(p, line);

        free(name);
    }

    size_t total_len = p - print_buf;

    char *s_print_buf = get_print_buf(5 + total_len + 1);
    vj_event_write_u05(s_print_buf, total_len);

    memcpy(s_print_buf + 5, print_buf, total_len);
    s_print_buf[5 + total_len] = '\0';

    SEND_MSG(v, s_print_buf);

    free(print_buf);
    free(s_print_buf);
    free(generators);
}
void vj_event_send_chain_list(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1] = { 0 };

    P_A(args, sizeof(args), NULL, 0, format, ap);

    char *s_print_buf = NULL;

    if (SAMPLE_PLAYING(v) || STREAM_PLAYING(v))
    {
        const int is_sample = SAMPLE_PLAYING(v);

        if (is_sample) {
            SAMPLE_DEFAULTS(args[0]);
        } else {
            STREAM_DEFAULTS(args[0]);
        }

        const int max_effects = SAMPLE_MAX_EFFECTS;
        const size_t p_size = ((size_t)VIMS_CHAIN_LIST_ENTRY_LENGTH * max_effects) + 1;

        char *print_buf = (char*)vj_malloc(p_size);
        if (!print_buf)
            return;

        char *curr = print_buf;
        int count = 0;
        sample_eff_chain **chain = is_sample ? sample_get_effect_chain(args[0])
                                             : vj_tag_get_effect_chain(args[0]);

        for (int i = 0; i < max_effects; i++)
        {
            sample_eff_chain *entry = chain ? chain[i] : NULL;
            int effect_id = is_sample ? sample_get_effect_any(args[0], i)
                                      : vj_tag_get_effect_any(args[0], i);

            if (effect_id <= 0)
                continue;

            int is_video = vje_get_extra_frame(effect_id);

            int video_on = is_sample ? sample_get_chain_status(args[0], i)
                                     : vj_tag_get_chain_status(args[0], i);

            int ch_src = is_sample ? sample_get_chain_source(args[0], i)
                                   : vj_tag_get_chain_source(args[0], i);

            int ch_chan = is_sample ? sample_get_chain_channel(args[0], i)
                                    : vj_tag_get_chain_channel(args[0], i);

            int kf_type = 0;
            int kf_status = 0;
            int subrender = 0;

            if (is_sample) {
                kf_status = sample_get_kf_status(args[0], i, &kf_type);
                sample_get_subrender(args[0], i, &subrender);
            } else {
                kf_status = vj_tag_get_kf_status(args[0], i, &kf_type);
                vj_tag_get_subrender(args[0], i, &subrender);
            }

            int beat_enabled = entry ? entry->beat_flag : 0;

            /* fixed-width record: entry, fx, video, on, beat, source, channel, kf, subrender */
            snprintf(curr,
                     VIMS_CHAIN_LIST_ENTRY_LENGTH + 1,
                     VIMS_CHAIN_LIST_ENTRY_FORMAT,
                     (i >= 0 && i <= 99) ? i : 0,
                     (effect_id >= 0 && effect_id <= 999) ? effect_id : 0,
                     (is_video > 0 ? 1 : 0),
                     (video_on > 0 ? 1 : 0),
                     (beat_enabled > 0 ? 1 : 0),
                     (ch_src >= 0 && ch_src <= 9) ? ch_src : 0,
                     (ch_chan >= 0 && ch_chan <= 999) ? ch_chan : 0,
                     (kf_status > 0 ? 1 : 0),
                     (subrender > 0 ? 1 : 0));

            curr += VIMS_CHAIN_LIST_ENTRY_LENGTH;
            count++;
        }

        *curr = '\0';

        const size_t total_payload_len =
            (size_t)count * VIMS_CHAIN_LIST_ENTRY_LENGTH;

        s_print_buf = get_print_buf(total_payload_len + 5);
        if (s_print_buf) {
            snprintf(s_print_buf,
                     total_payload_len + 5,
                     "%04zu%s",
                     total_payload_len,
                     print_buf);
        }

        free(print_buf);
    }
    else
    {
        s_print_buf = get_print_buf(5);
        if (s_print_buf)
            strcpy(s_print_buf, "0000");
    }

    if (s_print_buf) {
        SEND_MSG(v, s_print_buf);
        free(s_print_buf);
    }
}

void vj_event_send_shm_info(void *ptr, const char format[], va_list ap)
{
    int args[1] = { -1 };
    veejay_t *v = (veejay_t *)ptr;
    P_A(args, sizeof(args), NULL, 0, format, ap);

    net_set_screen_id(args[0]);

    char *buf = get_print_buf(128 + 4);
    if (!buf)
        return;

    int n = snprintf(buf + 3, 128, "%d %d %d %d",
                     v->video_output_width,
                     v->video_output_height,
                     v->pixel_format,
                     vj_shm_get_my_id());

    if (n <= 0)
    {
        free(buf);
        return;
    }

    int msg_len = n;
    vj_event_write_u03(buf, msg_len);

    SEND_MSG(v, buf);
    free(buf);

    if (args[0] >= 0)
    {
        veejay_msg(VEEJAY_MSG_INFO, "Binding this instance to screen %d of remote", args[0]);
    }
}

void vj_event_send_video_information(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    editlist *el = v->current_edit_list;
    video_playback_setup *settings = v->settings;

    long n_frames = el->total_frames;
    if (SAMPLE_PLAYING(v))
        n_frames = sample_max_video_length(v->uc->sample_id);

    const int has_upstream_master =
        !v->is_master &&
        v->master_origin &&
        v->master_origin[0] != '\0' &&
        v->master_origin_port > 0;
    const char *upstream_host = has_upstream_master ? v->master_origin : "-";
    const char *samplelist_path =
        v->action_file[1][0] != '\0' ? v->action_file[1] : "-";

    char info_msg[2048];
    snprintf(info_msg, sizeof(info_msg),
             "%d %d %d %d %f %d %d %ld %d %ld %ld %d %d %d %s %d %d %d %d %.255s",
             el->video_width,
             el->video_height,
             el->video_inter,
             el->video_norm == 'p' ? 1 : (el->video_norm == 'n' ? 0 : 2),
             el->video_fps,
             el->has_audio,
             el->audio_bits,
             el->audio_rate,
             el->audio_chans,
             el->num_video_files,
             n_frames,
             v->audio,
             v->settings->use_vims_mcast,
             atomic_load_int(&settings->transition.global_state),
             samplelist_path,
             atomic_load_int(&settings->audio_beat.enabled) ? 1 : 0,
             v->is_master ? 1 : 0,
             has_upstream_master,
             has_upstream_master ? v->master_origin_port : 0,
             upstream_host
            );

    char *s_print_buf = get_print_buf(strlen(info_msg) + 5);
    snprintf(s_print_buf, strlen(info_msg) + 5, "%04zu%s", strlen(info_msg), info_msg);
    SEND_MSG(v, s_print_buf);
    free(s_print_buf);
}

void vj_event_send_chain_entry(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *) ptr;
    int args[4];

    P_A(args, sizeof(args), NULL, 0, format, ap);

    char payload[1024];
    char fline[1096];

    int is_sample = SAMPLE_PLAYING(v);
    int is_stream = STREAM_PLAYING(v);

    sample_eff_chain **src = NULL;

    if(is_sample) {
        SAMPLE_DEFAULTS(args[0]);
        src = sample_get_effect_chain(args[0]);

        if(args[1] == -1)
            args[1] = sample_get_selected_entry(args[0]);
    }
    else if(is_stream) {
        STREAM_DEFAULTS(args[0]);
        src = vj_tag_get_effect_chain(args[0]);

        if(args[1] == -1)
            args[1] = vj_tag_get_selected_entry(args[0]);
    }

    if(src == NULL) {
        veejay_msg(0, "FX chain only available in Sample or Stream mode");
        format_msg_safe(fline, sizeof(fline), "");
        SEND_MSG(v, fline);
        return;
    }

    int entry_id = args[1];

    if(entry_id < 0 || entry_id >= SAMPLE_MAX_EFFECTS || src[entry_id] == NULL) {
        format_msg_safe(fline, sizeof(fline), "");
        SEND_MSG(v, fline);
        return;
    }

    sample_eff_chain *entry = src[entry_id];
    int effect_id = entry->effect_id;

    if(effect_id <= 0 || !vje_is_valid(effect_id)) {
        format_msg_safe(fline, sizeof(fline), "");
        SEND_MSG(v, fline);
        return;
    }

    int is_video = vje_get_extra_frame(effect_id);
    int num_params = vje_get_num_params(effect_id);

    if(num_params < 0)
        num_params = 0;
    else if(num_params > SAMPLE_MAX_PARAMETERS)
        num_params = SAMPLE_MAX_PARAMETERS;

    int transition_enabled = 0;
    int beat_param_mask = (int)vj_event_effective_beat_param_mask(entry, num_params);

    int n = snprintf(
        payload,
        sizeof(payload),
        "%d %d %d %d %d %d %d %d %d %d %d %d",
        effect_id,
        is_video,
        num_params,
        entry->kf_type,
        entry->kf_status,
        transition_enabled,
        beat_param_mask,
        entry->source_type,
        entry->channel,
        entry->e_flag,
        entry->beat_flag,
        entry->is_rendering
    );

    if(n < 0) {
        format_msg_safe(fline, sizeof(fline), "");
        SEND_MSG(v, fline);
        return;
    }

    for(int i = 0; i < num_params; i++) {
        int value = entry->arg[i];

        if(v && v->settings && entry->kf_status && entry->kf) {
            int kf_value = value;
            long long n_frame = atomic_load_long_long(&v->settings->fx_frame_num);

            if(get_keyframe_value(entry->kf, n_frame, i, &kf_value))
                value = kf_value;
        }

        if(n >= (int) sizeof(payload) - 16)
            break;

        int r = snprintf(
            payload + n,
            sizeof(payload) - (size_t) n,
            " %d",
            value
        );

        if(r < 0)
            break;

        n += r;
    }

    payload[sizeof(payload) - 1] = '\0';

    format_msg_safe(fline, sizeof(fline), payload);
    SEND_MSG(v, fline);
}

void vj_event_send_chain_entry_parameters(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[4];

    P_A(args, sizeof(args), NULL, 0, format, ap);

    int is_sample = SAMPLE_PLAYING(v);
    int is_stream = STREAM_PLAYING(v);

    sample_eff_chain **src = NULL;

    if(is_sample) {
        SAMPLE_DEFAULTS(args[0]);
        src = sample_get_effect_chain(args[0]);

        if(args[1] == -1)
            args[1] = sample_get_selected_entry(args[0]);
    }
    else if(is_stream) {
        STREAM_DEFAULTS(args[0]);
        src = vj_tag_get_effect_chain(args[0]);

        if(args[1] == -1)
            args[1] = vj_tag_get_selected_entry(args[0]);
    }

    if(src == NULL) {
        veejay_msg(0, "FX chain only available in Sample or Stream mode");
        SEND_MSG(v, "0000");
        return;
    }

    int entry_id = args[1];

    if(entry_id < 0 || entry_id >= SAMPLE_MAX_EFFECTS || src[entry_id] == NULL) {
        SEND_MSG(v, "0000");
        return;
    }

    sample_eff_chain *entry = src[entry_id];
    int effect_id = entry->effect_id;

    if(effect_id <= 0 || !vje_is_valid(effect_id)) {
        SEND_MSG(v, "0000");
        return;
    }

    int is_video = vje_get_extra_frame(effect_id);
    int num_params = vje_get_num_params(effect_id);

    if(num_params < 0)
        num_params = 0;
    else if(num_params > SAMPLE_MAX_PARAMETERS)
        num_params = SAMPLE_MAX_PARAMETERS;

    int transition_enabled = 0;
    int beat_param_mask = (int)vj_event_effective_beat_param_mask(entry, num_params);

    char payload[4096];
    char *p = payload;
    char *end = payload + sizeof(payload);

    p += snprintf(p, (size_t)(end - p), "000 ");

    int fields[] = {
        effect_id,
        is_video,
        num_params,
        entry->kf_type,
        entry->kf_status,
        transition_enabled,
        beat_param_mask,
        entry->source_type,
        entry->channel,
        entry->e_flag,
        entry->beat_flag,
        entry->is_rendering
    };

    for(int i = 0; i < 12 && p < end; i++) {
        p += snprintf(p, (size_t)(end - p), "%d ", fields[i]);
    }

    for(int i = 0; i < num_params && p < end; i++) {
        int min = vje_get_param_min_limit(effect_id, i);
        int max = vje_get_param_max_limit(effect_id, i);
        int def = vje_get_param_default(effect_id, i);

        p += snprintf(
            p,
            (size_t)(end - p),
            "%d %d %d %d%s",
            entry->arg[i],
            min,
            max,
            def,
            (i < num_params - 1) ? " " : ""
        );
    }

    payload[sizeof(payload) - 1] = '\0';

    char fline[5024];
    snprintf(fline, sizeof(fline), "%04zu%s", strlen(payload), payload);

    SEND_MSG(v, fline);
}

static int edl_send_put_dec_field(char **pp, char *end, uint64_t v, int width)
{
    char tmp[32];

    if (width <= 0 || width >= (int)sizeof(tmp)) return 0;
    if (*pp + width > end) return 0;

    for (int i = width - 1; i >= 0; i--) {
        tmp[i] = (char)('0' + (v % 10));
        v /= 10;
    }

    if (v != 0) return 0;

    memcpy(*pp, tmp, width);
    *pp += width;

    return 1;
}

void vj_event_send_editlist(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t *)ptr;
    editlist *el = v->current_edit_list;

    if (!el || el->num_video_files <= 0) {
        SEND_MSG(v, "000000");
        return;
    }

    int bytes_written = 0;
    char *line_utf8 = vj_el_write_line_utf8(el, &bytes_written);

    if (!line_utf8 || bytes_written <= 0 || bytes_written > 999999) {
        SEND_MSG(v, "000000");
        free(line_utf8);
        return;
    }

    int send_len = bytes_written + 6;
    char *s_print_buf = get_print_buf(send_len + 1);

    if (!s_print_buf) {
        free(line_utf8);
        SEND_MSG(v, "000000");
        return;
    }

    char *p = s_print_buf;
    char *end = s_print_buf + send_len + 1;

    if (!edl_send_put_dec_field(&p, end, (uint64_t)bytes_written, 6)) {
        free(line_utf8);
        free(s_print_buf);
        SEND_MSG(v, "000000");
        return;
    }

    memcpy(p, line_utf8, bytes_written);
    p += bytes_written;
    *p = '\0';

    free(line_utf8);

    SEND_MSG(v, s_print_buf);

    free(s_print_buf);
}

void    vj_event_send_frame             (   void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1] = { -1 };

    if( v->splitter ) {
        
        P_A(args,sizeof(args),NULL,0,format,ap);
    }

    int i = 0;
    
    for( i = 0; i < VJ_MAX_CONNECTIONS; i ++ ) {
        if( v->rlinks[i] == -1 ) {
            v->rlinks[i] = vj_event_current_link_valid(v) ? v->uc->current_link : -1;
            if( v->splitter ) {
                v->splitted_screens[ i ] = args[0];
            }
            break;
        }
    }

    if (!v->settings->is_dat )
    {
        veejay_msg(0, "Wrong control port for retrieving frames");
        SEND_MSG(v, "00000000000000000000"); //@ send empty header only (20 bytes)
        return;
    }

    atomic_store_int(&v->settings->unicast_frame_sender, 1);
}


void    vj_event_mcast_start                (   void *ptr,  const char format[],    va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    char s[255];    
    P_A( args,sizeof(args), s ,sizeof(s), format, ap);

    if(!v->settings->use_vims_mcast) {
        veejay_msg(VEEJAY_MSG_ERROR, "start veejay in multicast mode (see -V commandline option)");
    }
    else
    {
        v->settings->mcast_frame_sender = 1;
        v->settings->mcast_mode = args[0];
        vj_server_set_mcast_mode( v->vjs[2],args[0] );
        veejay_msg(VEEJAY_MSG_INFO, "Veejay started multicast frame sender");
    }
}


void    vj_event_mcast_stop             (   void *ptr,  const char format[],    va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    if(!v->settings->use_vims_mcast)
        veejay_msg(VEEJAY_MSG_ERROR, "start veejay in multicast mode (see -V commandline option)");
    else
    {
        v->settings->mcast_frame_sender = 0;
        veejay_msg(VEEJAY_MSG_INFO, "Veejay stopped multicast frame sender");
    }
}

void vj_event_send_effect_list(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int n_fx = vje_max_space();
    
    long total_alloc_len = 6; 
    for (int i = 0; i < n_fx; i++) {
        int s_len = vje_get_summarylen(i);
        if (s_len > 0) {
            total_alloc_len += (4 + s_len);
        }
    }

    char *priv_msg = (char*)vj_malloc(total_alloc_len + 1);
    if (!priv_msg) return;

    char *ptr_curr = priv_msg;
    size_t rem = total_alloc_len + 1;

    int header_n = snprintf(ptr_curr, rem, "%06ld", total_alloc_len - 6);
    ptr_curr += header_n;
    rem -= header_n;

    for (int i = 0; i < n_fx; i++) {
        int s_len = vje_get_summarylen(i);
        if (s_len > 0) {
            // write the 4-digit individual length prefix
            int pref_n = snprintf(ptr_curr, rem, "%04d", s_len);
            ptr_curr += pref_n;
            rem -= pref_n;

            // write the summary directly into the main buffer
            int written = vje_get_summary(i, ptr_curr, rem);
            if (written > 0) {
                ptr_curr += written;
                rem -= written;
            }
        }
    }

    SEND_MSG(v, priv_msg);
    free(priv_msg);
}

int vj_event_load_bundles(char *bundle_file)
{
    FILE *fd;
    char *event_name, *event_msg;
    char buf[65535];
    int event_id=0;
    if(!bundle_file) return -1;
    fd = fopen(bundle_file, "r");
    veejay_memset(buf,0,65535);
    if(!fd) return -1;
    while(fgets(buf,4096,fd))
    {
        char *ptr;
        buf[strlen(buf)-1] = 0;
        event_name = strtok_r(buf, "|",&ptr);
        event_msg = strtok_r(NULL, "|",&ptr);
        if(event_msg!=NULL && event_name!=NULL) {
            //veejay_msg(VEEJAY_MSG_INFO, "Event: %s , Msg [%s]",event_name,event_msg);
            event_id = atoi( event_name );
            if(event_id && event_msg)
            {
                vj_msg_bundle *m = vj_event_bundle_new( event_msg, event_id );
                if(m != NULL) 
                {
                    if( vj_event_bundle_store(m) ) 
                    {
                        veejay_msg(VEEJAY_MSG_INFO, "(VIMS) Registered a bundle as event %03d",event_id);
                    }
                }
            }
        }
    }
    fclose(fd);
    return 1;
}

void vj_event_do_bundled_msg(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[1];
    char s[1024];   
    vj_msg_bundle *m;
    P_A( args,sizeof(args), s ,sizeof(s), format, ap);
    //veejay_msg(VEEJAY_MSG_INFO, "Parsing message bundle as event");
    m = vj_event_bundle_get(args[0]);
    if(m)
    {
        vj_event_parse_bundle( v, m->bundle );
    }   
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Requested event %d does not exist. ",args[0]);
    }
}

#ifdef HAVE_SDL
void vj_event_attach_detach_key(void *ptr, const char format[], va_list ap)
{
    int args[4];
    char value[100];
    int mode = 0;
    
    P_A( args, sizeof(args), value, sizeof(value), format, ap );

    SDL_Scancode scancode = SDL_GetScancodeFromKey((SDL_Keycode)args[1]);

    if( scancode <= 0 || scancode >= SDL_NUM_SCANCODES )
    {
        veejay_msg(VEEJAY_MSG_ERROR,
            "Key symbol %d could not be mapped to a valid scancode (Result: %d)",
            args[1], scancode);
        return;
    }

    if( args[2] < 0 || args[2] > VIMS_MOD_SHIFT )
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid key modifier %d (4=shift, 2=ctrl, 1=alt, 0=none)", args[2]);
        return;
    }

    char *clone = NULL;
    mode = args[0];

    switch(mode)
    {
        case 1:
            vj_event_unregister_keyb_event( (int)scancode, args[2] );
            break;

        default:
            if( strncmp(value, "dummy", 5) != 0 )
                clone = value;
            vj_event_register_keyb_event( mode, (int)scancode, args[2], clone );
            break;
    }
}
#endif

void vj_event_bundled_msg_del(void *ptr, const char format[], va_list ap)
{
    
    int args[1];    
    P_A(args,sizeof(args),NULL,0,format,ap);
    if ( vj_event_bundle_del( args[0] ) == 0)
    {
        veejay_msg(VEEJAY_MSG_INFO,"Bundle %d deleted from event system",args[0]);
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Bundle is %d is not known",args[0]);
    }
}




void vj_event_bundled_msg_add(void *ptr, const char format[], va_list ap)
{
    
    int args[2];
    char s[1024];
    P_A(args,sizeof(args),s,sizeof(s),format,ap);

    if(args[0] == 0)
    {
        args[0] = vj_event_suggest_bundle_id();
    }

    if(args[0] < VIMS_BUNDLE_START|| args[0] > VIMS_BUNDLE_END )
    {
        // invalid bundle
        veejay_msg(VEEJAY_MSG_ERROR, "VIMS Bundle identifiers range from %d-%d", VIMS_BUNDLE_START, VIMS_BUNDLE_END);
        return;
    }
    // allocate new
    veejay_strrep( s, '_', ' ');
    vj_msg_bundle *m = vj_event_bundle_new(s, args[0]);
    if(!m)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to add new VIMS Bundle");
        return;
    }

    // bye existing bundle
    if( vj_event_bundle_exists(args[0]))
    {
        veejay_msg(VEEJAY_MSG_DEBUG,"(VIMS) Bundle exists - replacing contents");
        vj_msg_bundle *mm = vj_event_bundle_get( args[0] );
        if(mm)
        {
            m->modifier = mm->modifier;
            m->accelerator = mm->accelerator;
        }

        vj_event_bundle_del( args[0] );
    }

    if( vj_event_bundle_store(m)) 
    {
        veejay_msg(VEEJAY_MSG_INFO, "(VIMS) Registered Bundle %d in VIMS",args[0]);
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR, "(VIMS) Error in Bundle %d '%s'",args[0],s );
    }
}

void    vj_event_set_stream_arg( void *ptr, const char format[], va_list ap)
{
    long int tmp = 0;
    int base = 10;
    int index = 1; 
    int args[MAX_ARGUMENTS];
    char str[1024]; 
    char *end = str;
    veejay_t *v = (veejay_t*)ptr;
    veejay_memset(args,0,sizeof(args));
   
    P_A(args,sizeof(args),str,sizeof(str), format,ap);

    /* every value, including 0, up to the size of args[] */
    while( index < MAX_ARGUMENTS ) {
        char *before = end;
        tmp = strtol( before, &end, base );
        if( end == before )
            break;
        if( tmp > INT_MAX ) tmp = INT_MAX;
        if( tmp < INT_MIN ) tmp = INT_MIN;
        args[index] = (int) tmp;
        index ++;
    }

    int *n_args = &args[1];

    STREAM_DEFAULTS(args[0]);

    if(STREAM_PLAYING(v)) 
    {
        if( vj_tag_get_type(args[0]) == VJ_TAG_TYPE_GENERATOR ) {
            vj_tag_generator_set_arg( args[0], n_args );
        }
    }

}

void    vj_event_set_stream_color(void *ptr, const char format[], va_list ap)
{
    int args[4];
    P_A(args,sizeof(args),NULL,0,format,ap);
    veejay_t *v = (veejay_t*) ptr;
    
    STREAM_DEFAULTS(args[0]);
    // allow changing of color while playing plain/sample
    if(vj_tag_exists(args[0]) && vj_tag_get_type(args[0]) == VJ_TAG_TYPE_COLOR )
    {
        CLAMPVAL( args[1] );
        CLAMPVAL( args[2] );
        CLAMPVAL( args[3] );    
        vj_tag_set_stream_color(args[0],args[1],args[2],args[3]);
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Solid stream %d does not exist",
            args[0]);
    }
}

#ifdef USE_GDK_PIXBUF
void vj_event_screenshot(void *ptr, const char format[], va_list ap)
{
    int args[4];
    char filename[1024];
    P_A(args,sizeof(args), filename,sizeof(filename), format, ap );
    veejay_t *v = (veejay_t*) ptr;

    char type[5] = { 0 };

    veejay_get_file_ext( filename, type, sizeof(type));

    if(args[0] == 0 )
        args[0] = v->video_output_width;
    if(args[1] == 0 )
        args[1] = v->video_output_height;
    
    v->settings->export_image = 
        vj_picture_prepare_save( filename , type, args[0], args[1] );
    if(v->settings->export_image)
      atomic_store_int(&v->uc->take_screenshot,1);
}
#else
#ifdef HAVE_JPEG
void vj_event_screenshot(void *ptr, const char format[], va_list ap)
{
    int args[4];
    char filename[1024];
    P_A(args,sizeof(args), filename,sizeof(filename), format, ap );
    veejay_t *v = (veejay_t*) ptr;

    v->uc->filename = vj_strdup( filename );
    atomic_store_int( &v->uc->take_screenshot, 1 );
}
#endif
#endif

void        vj_event_quick_bundle( void *ptr, const char format[], va_list ap)
{
    vj_event_commit_bundle( (veejay_t*) ptr,0,0);
}

void    vj_event_vloopback_start(void *ptr, const char format[], va_list ap)
{
    int args[5];
    char device_name[100];

    memset( &args, -1, sizeof(args));

    P_A(args,sizeof(args),NULL,0,format,ap);
    
    veejay_t *v = (veejay_t*)ptr;

    snprintf(device_name, sizeof(device_name), "/dev/video%d", args[0] );

    veejay_msg(VEEJAY_MSG_INFO, "Open vloopback %s", device_name );

    v->vloopback = vj_vloopback_open( device_name, v->effect_frame1, args[1], args[2],vj_vloopback_get_pixfmt( args[3] ) ); 
    if(v->vloopback == NULL)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
            "Cannot open vloopback %s", device_name );
        return;
    }
}

void    vj_event_vloopback_stop( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    vj_vloopback_close( v->vloopback );
    v->vloopback = NULL;
}
 
void vj_event_send_sample_options   (   void *ptr,  const char format[],    va_list ap  )
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    int id=0;
    int failed = 1;

    P_A(args,sizeof(args),NULL,0,format,ap);

    char options[256];
    char prefix[4];
    options[0] = '\0';
    prefix[0] = '\0';

    size_t s_print_buf_size = 5 + sizeof(prefix) + sizeof(options);
    char *s_print_buf = get_print_buf((int)s_print_buf_size);
    int values[21];

    switch(args[1])
    {
        case VJ_PLAYBACK_MODE_SAMPLE:

        SAMPLE_DEFAULTS(args[0]);

        id = args[0];

            if(sample_exists(id))
            {
            sample_info *si = sample_get(id);
                if (si)
                {
                   int start = si->first_frame;
                    int end   = si->last_frame;
                    int speed = si->speed;
                    int loop = si->looptype;
                    int marker_start = si->marker_start;
                    int marker_end = si->marker_end;
                    int effects_on = si->effect_toggle;

                    snprintf( options,sizeof(options),"%06d%06d%03d%02d%06d%06d%01d",start,end,speed,loop,marker_start,marker_end,effects_on);
                    failed = 0;
                    snprintf(prefix,sizeof(prefix), "%02d", 0 );
                }
            }
            break;
        case VJ_PLAYBACK_MODE_TAG:

        STREAM_DEFAULTS(args[0]);

        id = args[0];

        if(vj_tag_exists(id))
            {
                vj_tag *si = vj_tag_get(id);
                int stream_type = si->source_type;
                snprintf(prefix,sizeof(prefix), "%02d", stream_type );
                if (stream_type == VJ_TAG_TYPE_COLOR)
                {
                    int col[3] = {0,0,0};
                    col[0] = si->color_r;
                    col[1] = si->color_g;
                    col[2] = si->color_b;

                    snprintf( options,sizeof(options),"%03d%03d%03d",col[0],col[1],col[2]);
                    failed = 0;
                }
                else if (stream_type == VJ_TAG_TYPE_V4L)
                {
                    vj_tag_get_v4l_properties(id,values);

                    snprintf( options,sizeof(options),
                        "%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d%05d",
                        values[0],
                        values[1],
                        values[2],
                        values[3],
                        values[4],
                        values[5],
                        values[6],
                        values[7],
                        values[8],
                        values[9],
                        values[10],
                        values[11],
                        values[12],
                        values[13],
                        values[14],
                        values[15],
                        values[16],
                        values[17],
                        values[18],
                        values[19],
                        values[20]
                        );
                    failed = 0;
                }
                else
                {
                    int effects_on = si->effect_toggle;
                    snprintf( options,sizeof(options), "%01d",effects_on);
                    failed = 0;
                }
            }
            break;
        default:
            break;
        }

    if(failed)
    {
        vj_event_write_u05(s_print_buf, 0);
    }
    else
    {
        size_t prefix_len = strlen(prefix);
        size_t options_len = strlen(options);
        size_t payload_len = prefix_len + options_len;

        if(payload_len + 6 > s_print_buf_size)
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Sample options packet too large: %zu bytes", payload_len);
            vj_event_write_u05(s_print_buf, 0);
        }
        else
        {
            vj_event_write_u05(s_print_buf, payload_len);
            memcpy(s_print_buf + 5, prefix, prefix_len);
            memcpy(s_print_buf + 5 + prefix_len, options, options_len);
            s_print_buf[5 + payload_len] = '\0';
        }
    }

    SEND_MSG(v , s_print_buf );
    free(s_print_buf);
}


void vj_event_output_graph_status(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    char response[4096];
    (void)format;
    (void)ap;
    vj_output_graph_format_status((vj_output_graph*)v->output_graph,
                                  response, sizeof(response));
    SEND_MSG(v, response);
}

void vj_event_output_pattern(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[4] = { VJ_OUTPUT_PATTERN_PROGRAM, 0, 0, 0 };
    P_A(args, sizeof(args), NULL, 0, format, ap);
    int ok = args[0] == VJ_OUTPUT_PATTERN_STRUCTURED_LIGHT ?
        vj_output_graph_set_structured_light((vj_output_graph*)v->output_graph,
                                             args[1], args[2], args[3]) :
        vj_output_graph_set_pattern((vj_output_graph*)v->output_graph, args[0]);
    if(!ok)
        veejay_msg(VEEJAY_MSG_ERROR, "[OUTPUT] Invalid test pattern %d (%d %d %d)",
                   args[0], args[1], args[2], args[3]);
}

void vj_event_output_slice(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[14] = { 0, 0, 0, 10000, 10000, 0, 0, 0, 0, 0, 0, 0, 0, 100 };
    vj_output_slice_config c;
    P_A(args, sizeof(args), NULL, 0, format, ap);
    memset(&c, 0, sizeof(c));
    c.enabled = 1;
    c.source_x = args[1];
    c.source_y = args[2];
    c.source_width = args[3];
    c.source_height = args[4];
    c.dest_x = args[5];
    c.dest_y = args[6];
    c.dest_width = args[7];
    c.dest_height = args[8];
    c.blend_left = args[9];
    c.blend_right = args[10];
    c.blend_top = args[11];
    c.blend_bottom = args[12];
    c.blend_gamma = args[13];
    if(!vj_output_graph_set_slice((vj_output_graph*)v->output_graph, args[0], &c))
        veejay_msg(VEEJAY_MSG_ERROR, "[OUTPUT] Invalid slice configuration for slice %d", args[0]);
}

void vj_event_output_slice_enable(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2] = { 0, 1 };
    vj_output_slice_config c;
    P_A(args, sizeof(args), NULL, 0, format, ap);
    if(!vj_output_graph_get_slice((vj_output_graph*)v->output_graph, args[0], &c))
        return;
    c.enabled = args[1] ? 1 : 0;
    if(!vj_output_graph_set_slice((vj_output_graph*)v->output_graph, args[0], &c))
        veejay_msg(VEEJAY_MSG_ERROR, "[OUTPUT] Unable to change slice %d state", args[0]);
}

void vj_event_output_graph_reset(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    (void)format;
    (void)ap;
    vj_output_graph_reset((vj_output_graph*)v->output_graph);
    veejay_msg(VEEJAY_MSG_INFO, "[OUTPUT] Output graph reset to one identity slice");
}

void vj_event_instance_status(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    char response[512];
    (void)format;
    (void)ap;

    if(v->instance_role == VJ_INSTANCE_ROLE_OUTPUT) {
        if(v->output_source_port > 0) {
            snprintf(response, sizeof(response),
                     "VJINSTANCE 1 role=%s id=%s port=%d source=%s:%d source_sequence=%llu shm_key=%d shm_enabled=%d",
                     vj_perf_role_name(v->instance_role), v->instance_id, v->uc->port,
                     v->output_source_host, v->output_source_port,
                     (unsigned long long)v->output_input_sequence,
                     v->shm ? vj_shm_get_my_id() : 0,
                     v->shm ? vj_shm_get_status(v->shm) : 0);
        }
        else if(v->output_source_pid > 0) {
            snprintf(response, sizeof(response),
                     "VJINSTANCE 1 role=%s id=%s port=%d source_pid=%d source_sequence=%llu shm_key=%d shm_enabled=%d",
                     vj_perf_role_name(v->instance_role), v->instance_id, v->uc->port,
                     v->output_source_pid,
                     (unsigned long long)v->output_input_sequence,
                     v->shm ? vj_shm_get_my_id() : 0,
                     v->shm ? vj_shm_get_status(v->shm) : 0);
        }
        else {
            snprintf(response, sizeof(response),
                     "VJINSTANCE 1 role=%s id=%s port=%d source_shm=%d source_sequence=%llu shm_key=%d shm_enabled=%d",
                     vj_perf_role_name(v->instance_role), v->instance_id, v->uc->port,
                     v->output_source_shm_id,
                     (unsigned long long)v->output_input_sequence,
                     v->shm ? vj_shm_get_my_id() : 0,
                     v->shm ? vj_shm_get_status(v->shm) : 0);
        }
    }
    else {
        snprintf(response, sizeof(response),
                 "VJINSTANCE 1 role=%s id=%s port=%d shm_key=%d shm_enabled=%d",
                 vj_perf_role_name(v->instance_role), v->instance_id, v->uc->port,
                 v->shm ? vj_shm_get_my_id() : 0,
                 v->shm ? vj_shm_get_status(v->shm) : 0);
    }
    SEND_MSG(v, response);
}

void vj_event_perf_status(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    char response[8192];
    (void)format;
    (void)ap;

    vj_perf_format_text((vj_perf_context*)v->perf, response, sizeof(response));
    SEND_MSG(v, response);
}

void vj_event_perf_reset(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    (void)format;
    (void)ap;
    vj_perf_reset((vj_perf_context*)v->perf);
    veejay_msg(VEEJAY_MSG_INFO, "[PERF] Per-stage telemetry reset");
}

void vj_event_ndi_status(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    (void)format;
    (void)ap;

    char *response = veejay_ndi_status(v);
    if(response) {
        SEND_MSG(v, response);
        free(response);
        return;
    }

    SEND_MSG(v, "VJNDI 1\nruntime=unavailable\nrx.enabled=0\ntx.enabled=0\n");
}

void vj_event_ndi_sources(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    (void)format;
    (void)ap;

    char *payload = vj_ndi_discovery_payload(350);
    if(!payload)
        payload = vj_strdup("0\n");
    if(!payload)
        return;

    const size_t payload_len = strlen(payload);
    if(payload_len > 99999999u) {
        free(payload);
        return;
    }

    const size_t packet_len = payload_len + 8u;
    char *packet = (char*)vj_malloc(packet_len + 1u);
    if(!packet) {
        free(payload);
        SEND_MSG(v, "00000000");
        return;
    }

    snprintf(packet, 9, "%08zu", payload_len);
    memcpy(packet + 8, payload, payload_len);
    packet[packet_len] = '\0';

    SEND_DATA(v, packet, packet_len);

    free(packet);
    free(payload);
}

void vj_event_ndi_input_set(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    char source[512];
    source[0] = '\0';
    P_A(NULL, 0, source, sizeof(source), format, ap);
    if(!veejay_ndi_set_receiver(v, source)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to switch NDI input to '%s'",
                   source[0] ? source : "off");
        return;
    }
    if(source[0] && strcmp(source, "-") != 0)
        veejay_msg(VEEJAY_MSG_INFO, "Switched NDI input to '%s'", source);
    else
        veejay_msg(VEEJAY_MSG_INFO, "Disabled NDI input");
}

void vj_event_ndi_output_set(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1] = {0};
    char name[512];
    name[0] = '\0';
    P_A(args, sizeof(args), name, sizeof(name), format, ap);
    if(!veejay_ndi_set_sender(v, args[0] != 0, name)) {
        if(args[0] && name[0] && strcmp(name, "-") != 0)
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to enable NDI output as '%s'", name);
        else
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to %s NDI output",
                       args[0] ? "enable" : "disable");
        return;
    }
    if(args[0] && name[0] && strcmp(name, "-") != 0)
        veejay_msg(VEEJAY_MSG_INFO, "NDI output enabled as '%s'", name);
    else if(args[0])
        veejay_msg(VEEJAY_MSG_INFO, "NDI output enabled");
    else
        veejay_msg(VEEJAY_MSG_INFO, "NDI output disabled");
}

void    vj_event_set_shm_status( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);
    
    if(!v->shm) {
        //@ try it anyway
        v->shm = vj_shm_new_master( v->homedir, v->effect_frame1 );
        if(!v->shm) {
            return;
        }
    }

    if(args[0] == 0) {
        vj_shm_set_status(v->shm, 0);
        veejay_msg(VEEJAY_MSG_INFO, "SHM video output disabled");
    } else {
        vj_shm_set_status(v->shm, 1);
        veejay_msg(VEEJAY_MSG_INFO, "SHM video output enabled on key %d",
                   vj_shm_get_my_id());
    }
}

void    vj_event_get_shm( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*)ptr;
    char tmp[32];
    if(!v->shm) {
        snprintf(tmp,sizeof(tmp)-1,"%016d",0);
        SEND_MSG(v, tmp );
        return;
    }

    snprintf(tmp, sizeof(tmp)-1, "%016d", vj_shm_get_my_id() );

    SEND_MSG(v, tmp );
}

static int vj_event_find_director_shm_stream(int32_t key)
{
    if(key <= 0)
        return 0;

    const int highest = vj_tag_highest();
    for(int id = 1; id <= highest; id++) {
        vj_tag *tag = vj_tag_get(id);
        if(tag && tag->source_type == VJ_TAG_TYPE_SHM &&
           tag->video_channel == key)
            return id;
    }
    return 0;
}

static int vj_event_find_ndi_stream(const char *source_name)
{
    if(!source_name || !*source_name || strcmp(source_name, "-") == 0)
        return 0;

    const int highest = vj_tag_highest();
    for(int id = 1; id <= highest; id++) {
        if(!vj_tag_exists(id) || vj_tag_get_type(id) != VJ_TAG_TYPE_NDI)
            continue;
        vj_tag *tag = vj_tag_get(id);
        if(tag && tag->source_name && strcmp(tag->source_name, source_name) == 0)
            return id;
    }
    return 0;
}

static void vj_event_routing_status_value(char *dst, size_t dst_size, const char *src)
{
    size_t out = 0;
    if(!dst || dst_size == 0)
        return;
    if(!src) {
        dst[0] = '\0';
        return;
    }
    for(const unsigned char *p = (const unsigned char*)src; *p && out + 1 < dst_size; p++) {
        unsigned char c = *p;
        if(c == '\n' || c == '\r' || c == '\t')
            c = ' ';
        dst[out++] = (char)c;
    }
    dst[out] = '\0';
}

void vj_event_routing_status(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    (void)format;
    (void)ap;

    const size_t capacity = 262144;
    char *response = (char*)malloc(capacity);
    if(!response)
        return;
    size_t used = 0;
#define ROUTE_APPEND(...) do { \
        if(used < capacity) { \
            int _n = snprintf(response + used, capacity - used, __VA_ARGS__); \
            if(_n < 0) { free(response); return; } \
            if((size_t)_n >= capacity - used) used = capacity - 1; \
            else used += (size_t)_n; \
        } \
    } while(0)

    ROUTE_APPEND("VJROUTES 1\n");
    int count = 0;
    if(v->instance_role == VJ_INSTANCE_ROLE_OUTPUT) {
        if(v->output_source_shm_id > 0 || v->output_source_pid > 0) {
            ROUTE_APPEND("route.%d.transport=shm\n", count);
            ROUTE_APPEND("route.%d.id=0\n", count);
            ROUTE_APPEND("route.%d.active=1\n", count);
            ROUTE_APPEND("route.%d.current=1\n", count);
            ROUTE_APPEND("route.%d.key=%d\n", count, v->output_source_shm_id);
            ROUTE_APPEND("route.%d.pid=%d\n", count, v->output_source_pid);
            ROUTE_APPEND("route.%d.port=%d\n", count, v->output_source_port);
            count++;
        } else if(v->output_source_port > 0) {
            char host[512];
            vj_event_routing_status_value(host, sizeof(host), v->output_source_host);
            ROUTE_APPEND("route.%d.transport=tcp\n", count);
            ROUTE_APPEND("route.%d.id=0\n", count);
            ROUTE_APPEND("route.%d.active=1\n", count);
            ROUTE_APPEND("route.%d.current=1\n", count);
            ROUTE_APPEND("route.%d.host=%s\n", count, host);
            ROUTE_APPEND("route.%d.port=%d\n", count, v->output_source_port);
            count++;
        }
    } else {
        const int highest = vj_tag_highest();
        for(int id = 1; id <= highest; id++) {
            if(!vj_tag_exists(id))
                continue;
            vj_tag *tag = vj_tag_get(id);
            if(!tag)
                continue;
            const int current = v->uc && v->uc->playback_mode == VJ_PLAYBACK_MODE_TAG &&
                                v->uc->sample_id == id;
            if(tag->source_type == VJ_TAG_TYPE_NET) {
                char host[512];
                vj_event_routing_status_value(host, sizeof(host), tag->source_name);
                ROUTE_APPEND("route.%d.transport=tcp\n", count);
                ROUTE_APPEND("route.%d.id=%d\n", count, id);
                ROUTE_APPEND("route.%d.active=%d\n", count, tag->active ? 1 : 0);
                ROUTE_APPEND("route.%d.current=%d\n", count, current ? 1 : 0);
                ROUTE_APPEND("route.%d.host=%s\n", count, host);
                ROUTE_APPEND("route.%d.port=%d\n", count, tag->video_channel);
                count++;
            } else if(tag->source_type == VJ_TAG_TYPE_NDI) {
                char source[512];
                vj_event_routing_status_value(source, sizeof(source), tag->source_name);
                ROUTE_APPEND("route.%d.transport=ndi\n", count);
                ROUTE_APPEND("route.%d.id=%d\n", count, id);
                ROUTE_APPEND("route.%d.active=%d\n", count, tag->active ? 1 : 0);
                ROUTE_APPEND("route.%d.current=%d\n", count, current ? 1 : 0);
                ROUTE_APPEND("route.%d.source=%s\n", count, source);
                count++;
            } else if(tag->source_type == VJ_TAG_TYPE_SHM) {
                ROUTE_APPEND("route.%d.transport=shm\n", count);
                ROUTE_APPEND("route.%d.id=%d\n", count, id);
                ROUTE_APPEND("route.%d.active=%d\n", count, tag->active ? 1 : 0);
                ROUTE_APPEND("route.%d.current=%d\n", count, current ? 1 : 0);
                ROUTE_APPEND("route.%d.key=%d\n", count, tag->video_channel);
                count++;
            }
        }
    }

    ROUTE_APPEND("count=%d\n", count);
    ROUTE_APPEND("out.shm.enabled=%d\n", v->shm && vj_shm_get_status(v->shm) ? 1 : 0);
    ROUTE_APPEND("out.shm.key=%d\n", v->shm ? vj_shm_get_my_id() : 0);
    ROUTE_APPEND("out.tcp.enabled=1\n");
    ROUTE_APPEND("out.tcp.port=%d\n", v->uc ? v->uc->port : 0);
    ROUTE_APPEND("out.ndi.enabled=%d\n", v->ndi_send_enabled ? 1 : 0);
    {
        char name[512];
        vj_event_routing_status_value(name, sizeof(name), v->ndi_send_name);
        ROUTE_APPEND("out.ndi.name=%s\n", name);
    }
    ROUTE_APPEND("out.sdl.enabled=%d\n", atomic_load_int(&v->sdl_output_enabled) ? 1 : 0);
    ROUTE_APPEND("out.sdl.initialized=%d\n", atomic_load_int(&v->sdl_output_initialized) ? 1 : 0);
    ROUTE_APPEND("out.sdl.fullscreen=%d\n", atomic_load_int(&v->sdl_output_fullscreen) ? 1 : 0);
    ROUTE_APPEND("out.sdl.x=%d\n", atomic_load_int(&v->sdl_output_x));
    ROUTE_APPEND("out.sdl.y=%d\n", atomic_load_int(&v->sdl_output_y));
    ROUTE_APPEND("out.sdl.width=%d\n", atomic_load_int(&v->sdl_output_width));
    ROUTE_APPEND("out.sdl.height=%d\n", atomic_load_int(&v->sdl_output_height));
#ifdef HAVE_SDL
    ROUTE_APPEND("out.sdl.display=%d\n", v->sdl ? vj_sdl_get_display_index(v->sdl) : -1);
#else
    ROUTE_APPEND("out.sdl.display=-1\n");
#endif
    SEND_MSG(v, response);
    free(response);
#undef ROUTE_APPEND
}

void vj_event_sdl_identify(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1] = { 0 };
    P_A(args, sizeof(args), NULL, 0, format, ap);
#ifdef HAVE_SDL
    if(v->sdl && vj_sdl_set_identify(v->sdl, args[0])) {
        if(args[0] == 0)
            veejay_msg(VEEJAY_MSG_INFO, "[DISPLAY] Physical display identify disabled");
        else if(args[0] < 0)
            veejay_msg(VEEJAY_MSG_INFO, "[DISPLAY] Physical display identify enabled using SDL display number");
        else
            veejay_msg(VEEJAY_MSG_INFO, "[DISPLAY] Physical display identify enabled as display %d", args[0]);
    }
#else
    (void)v;
#endif
}

void vj_event_sdl_display_set(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2] = { -1, -1 };
    P_A(args, sizeof(args), NULL, 0, format, ap);
#ifdef HAVE_SDL
    if(((args[0] == -1) != (args[1] == -1)) || !v->sdl ||
       !vj_sdl_set_display_target(v->sdl, args[0], args[1])) {
        veejay_msg(VEEJAY_MSG_ERROR, "[DISPLAY] Invalid SDL display target point %d,%d",
                   args[0], args[1]);
        return;
    }
    if(args[0] == -1)
        veejay_msg(VEEJAY_MSG_INFO, "[DISPLAY] SDL display target set to automatic");
    else
        veejay_msg(VEEJAY_MSG_INFO, "[DISPLAY] SDL display target anchored at desktop %d,%d",
                   args[0], args[1]);
#else
    (void)v;
#endif
}

void vj_event_input_route_select(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1] = { 0 };
    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(v->instance_role == VJ_INSTANCE_ROLE_OUTPUT) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Input route selection is not supported by output instances");
        return;
    }

    const int id = args[0];
    if(id <= 0 || !vj_tag_exists(id)) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Input route stream %d does not exist", id);
        return;
    }

    vj_tag *tag = vj_tag_get(id);
    const int selectable = tag &&
        (tag->source_type == VJ_TAG_TYPE_NET ||
         tag->source_type == VJ_TAG_TYPE_NDI ||
         tag->source_type == VJ_TAG_TYPE_SHM);
    if(!selectable) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Stream %d is not a selectable SHM, TCP, or NDI input route",
                   id);
        return;
    }

    veejay_change_playback_mode_transition(v, VJ_PLAYBACK_MODE_TAG, id);
    int transition_armed = v->uc && atomic_load_int(&v->settings->transition.active) &&
                           v->settings->transition.next_type == VJ_PLAYBACK_MODE_TAG &&
                           v->settings->transition.next_id == id;
    
    if(!v->uc || v->uc->playback_mode != VJ_PLAYBACK_MODE_TAG ||
       v->uc->sample_id != id) {
        if(!transition_armed) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Unable to activate input route stream %d", id);
            return;
        }
    }

    veejay_msg(VEEJAY_MSG_INFO, "Selected input route stream %d", id);
}

void vj_event_input_route_remove(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2] = { 0, 0 };
    char endpoint[512];
    endpoint[0] = '\0';
    P_A(args, sizeof(args), endpoint, sizeof(endpoint), format, ap);

    if(v->instance_role == VJ_INSTANCE_ROLE_OUTPUT) {
        if(!veejay_output_disconnect_source(v))
            veejay_msg(VEEJAY_MSG_ERROR, "[OUTPUT] Unable to disconnect input route");
        return;
    }

    int id = 0;
    switch(args[0]) {
        case 0:
            id = args[1];
            if(id > 0 && vj_tag_exists(id)) {
                vj_tag *tag = vj_tag_get(id);
                const int removable = tag &&
                    (tag->source_type == VJ_TAG_TYPE_NET ||
                     tag->source_type == VJ_TAG_TYPE_NDI ||
                     tag->source_type == VJ_TAG_TYPE_SHM);
                if(!removable)
                    id = 0;
            } else {
                id = 0;
            }
            break;
        case 1:
            id = vj_event_find_director_shm_stream((int32_t)args[1]);
            break;
        case 2:
            id = vj_event_find_unicast_stream(endpoint, args[1]);
            break;
        case 3:
            id = vj_event_find_ndi_stream(endpoint);
            break;
        default:
            veejay_msg(VEEJAY_MSG_ERROR, "Unknown input route transport %d", args[0]);
            return;
    }

    if(id <= 0) {
        veejay_msg(VEEJAY_MSG_WARNING, "Input route is already absent");
        return;
    }

    if(v->uc && v->uc->playback_mode == VJ_PLAYBACK_MODE_TAG &&
       v->uc->sample_id == id)
        veejay_stop_sampling(v);

    if(v->ndi_stream_id == id) {
        vj_tag_set_ndi_tally(id, 0, 0);
        v->ndi_stream_id = 0;
        v->ndi_receive_enabled = 0;
        v->ndi_receive_name[0] = '\0';
    }

    for(int i = 0; i < MAX_SEQUENCES; i++) {
        if(v->seq->samples[i].sample_id == id && v->seq->samples[i].type != 0) {
            v->seq->samples[i].sample_id = 0;
            v->seq->samples[i].type = 0;
        }
    }

    vj_event_cancel_transition_target(v, VJ_PLAYBACK_MODE_TAG, id);

    if(vj_tag_del(id, 0)) {
        if(v->nstreams > 0)
            v->nstreams--;
        vj_tag_verify_delete(id, 1);
        veejay_msg(VEEJAY_MSG_INFO, "Removed input route stream %d", id);
    } else {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to remove input route stream %d", id);
    }
}

void    vj_event_connect_shm( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2] = { 0, 0 };
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(v->instance_role == VJ_INSTANCE_ROLE_OUTPUT) {
        if(args[0] <= 0 && args[1] <= 0) {
            if(!veejay_output_disconnect_source(v))
                veejay_msg(VEEJAY_MSG_ERROR, "[OUTPUT] Unable to disconnect video source");
            return;
        }
        if(args[1] <= 0) {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "[OUTPUT] Shared-memory routing requires an explicit SHM key");
            return;
        }
        if(!veejay_output_switch_source_shm(v, args[0], args[1]))
            veejay_msg(VEEJAY_MSG_ERROR,
                       "[OUTPUT] Unable to switch to shared video source on port %d",
                       args[0]);
        return;
    }
    
    if(args[0] == v->uc->port) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Cannot connect an input route to this instance's own SHM output");
        return;
    }

    const int32_t key = args[1];
    if(key <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Shared-memory routing requires an explicit SHM key");
        return;
    }

    int existing_id = vj_event_find_director_shm_stream(key);
    if(existing_id > 0) {
        vj_tag_set_last_tag(existing_id);
        veejay_msg(VEEJAY_MSG_INFO,
                   "Reusing existing shared-memory stream %d for key %d",
                   existing_id, key);
        return;
    }

    const int id = veejay_create_tag(v, VJ_TAG_TYPE_SHM,
                                     NULL, v->nstreams, key, 0);
    if(id <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Unable to connect to shared resource id %d", key);
        return;
    }
}

void    vj_event_connect_split_shm( void *ptr, const char format[], va_list ap )
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];
    P_A(args,sizeof(args), NULL,0,format,ap);

    int32_t key = args[0];

    if( key <= 0 ) {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid split shared memory key %d", key);
        return;
    }

    veejay_msg(VEEJAY_MSG_INFO,"Connect to shared memory resource %x (%d)", key,key);

    int id = vj_event_find_director_shm_stream(key);
    if(id <= 0)
        id = veejay_create_tag(v, VJ_TAG_TYPE_SHM, NULL,
                               v->nstreams, key, 0);
    if(id <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Unable to connect to shared resource id %d", key);
        return;
    }

    vj_tag_set_last_tag(id);
    veejay_change_playback_mode(v, VJ_PLAYBACK_MODE_TAG, id);
}


#ifdef HAVE_FREETYPE
void    vj_event_get_srt_list(  void *ptr,  const char format[],    va_list ap  )
{
    veejay_t *v = (veejay_t*)ptr;
    char *str = NULL;
    size_t len = 0;

    if(!v->font)
    {
        SEND_MSG(v, "000000" );
        return;
    }

    void *font = vj_font_get_dict( v->font );
    if(!font) {
        SEND_MSG(v, "000000" );
        return;
    }

    char **list = vj_font_get_sequences( v->font );
    int i;

    if(!list)
    {
        SEND_MSG(v, "000000" );
        return;
    }

    for(i = 0; list[i] != NULL ; i ++ )
    {
        size_t k = strlen(list[i]);
        if(k > 0)
            len += (k + 1);
    }
    if(len <= 0 || len > 999999)
    {
        if(len > 999999)
            veejay_msg(VEEJAY_MSG_ERROR, "SRT list packet too large: %zu bytes", len);
        vj_event_free_string_list(list);
        SEND_MSG(v, "000000" );
        return;
    }

    for ( i = 0; list[i] != NULL; i ++ ) {
        /* count the entries */
    }

    str = vj_calloc( len + (i*2) + 7 );
    if(!str)
    {
        vj_event_free_string_list(list);
        SEND_MSG(v, "000000" );
        return;
    }

    char *p = str;
    vj_event_write_u06(p, len);
    p += 6;
    for(i = 0; list[i] != NULL ; i ++ )
    {
        size_t k = strlen(list[i]);
        memcpy(p, list[i], k);
        p += k;
        *p++ = ' ';
        free(list[i]);
    }
    *p = '\0';
    free(list);

    SEND_MSG(v , str );
    free(str);
}

void    vj_event_get_font_list( void *ptr,  const char format[],    va_list ap  )
{
    veejay_t *v = (veejay_t*)ptr;
    char *str = NULL;
    size_t len = 0;

    if(!v->font)
    {
        SEND_MSG(v, "000000" );
        return;
    }

    char **list = vj_font_get_all_fonts( v->font );
    int i;

    if(!list)
    {
        SEND_MSG(v, "000000" );
        return;
    }

    for(i = 0; list[i] != NULL ; i ++ )
    {
        size_t k = strlen(list[i]);
        if(k > 999)
        {
            veejay_msg(VEEJAY_MSG_ERROR, "Font name too long for VIMS font list: %zu bytes", k);
            vj_event_free_string_list(list);
            SEND_MSG(v, "000000" );
            return;
        }
        if(k > 0)
            len += (k + 3);
    }
    if(len <= 0 || len > 999999)
    {
        if(len > 999999)
            veejay_msg(VEEJAY_MSG_ERROR, "Font list packet too large: %zu bytes", len);
        vj_event_free_string_list(list);
        SEND_MSG(v, "000000" );
        return;
    }

    str = vj_calloc( len + 7 );
    if(!str)
    {
        vj_event_free_string_list(list);
        SEND_MSG(v, "000000" );
        return;
    }

    char *p = str;
    vj_event_write_u06(p, len);
    p += 6;
    for(i = 0; list[i] != NULL ; i ++ )
    {
        size_t k = strlen(list[i]);
        vj_event_write_u03(p, k);
        memcpy(p + 3, list[i], k);
        p += (k + 3);
        free(list[i]);
    }
    *p = '\0';
    free(list);

    SEND_MSG(v , str );
    free(str);

}
void    vj_event_get_srt_info(  void *ptr,  const char format[],    va_list ap  )
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args), NULL,0,format,ap);

    if(!v->font)
    {
        SEND_MSG(v, "000000");
        return;
    }

    char *sequence = vj_font_get_sequence( v->font,args[0] );

    if(!sequence)
    {
        SEND_MSG(v, "000000");
        return;

    }
    
    int len = strlen( sequence );
    char *str = vj_calloc( len+20 );
    snprintf(str, len + 7, "%06d%s", len, sequence);
    free(sequence); 
    
    SEND_MSG(v , str );
}

void    vj_event_save_srt(  void *ptr,  const char format[],    va_list ap  )
{
    char file_name[512];
    int args[1];
    veejay_t *v = (veejay_t*)ptr;

    P_A(args,sizeof(args),file_name,sizeof(file_name),format,ap);

    if(!v->font)
    {
        veejay_msg(0, "No font renderer active");
        return;
    }

    if( vj_font_save_srt( v->font, file_name ) )
        veejay_msg(VEEJAY_MSG_INFO, "Saved SRT file '%s'", file_name );
    else
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to save SRT file '%s'", file_name );   
}
void    vj_event_load_srt(  void *ptr,  const char format[],    va_list ap  )
{
    char file_name[512];
    int args[1];
    veejay_t *v = (veejay_t*)ptr;

    P_A(args,sizeof(args),file_name,sizeof(file_name), format,ap);

    if(!v->font)
    {
        veejay_msg(0, "No font renderer active");
        return;
    }

    if( vj_font_load_srt( v->font, file_name ) )
        veejay_msg(VEEJAY_MSG_INFO, "Loaded SRT file '%s'", file_name );
    else
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to open SRT file '%s'", file_name );   
}

void    vj_event_select_subtitle(   void *ptr,  const char format[],    va_list ap  )
{
    int args[6];
    veejay_t *v = (veejay_t*)ptr;

    if(!v->font)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "No font renderer active");
        return;
    }
    
    P_A(args,sizeof(args), NULL,0,format,ap);

    vj_font_set_current( v->font, args[0] );
}


void    vj_event_get_keyframes( void *ptr,  const char format[],    va_list ap  )
{
    int args[3];
    veejay_t *v = (veejay_t*)ptr;

    P_A(args,sizeof(args), NULL,0,format,ap);

    if(SAMPLE_PLAYING(v))
    {
        int data_len = 0;
        unsigned char *data = sample_chain_get_kfs( v->uc->sample_id, args[0],args[1], &data_len );
        if( data_len > 0 && data )
        {   
            char header[32];
            snprintf(header, sizeof(header), "%08d", data_len);
            SEND_DATA( v, header,8);
            SEND_DATA( v, data, data_len );
            free(data);
            return;
        }
    }
    else if (STREAM_PLAYING(v))
    {
        int data_len = 0;
        unsigned char *data = vj_tag_chain_get_kfs( v->uc->sample_id, args[0],args[1], &data_len );
        if( data_len > 0 && data )
        {   
            char header[32];
            snprintf(header, sizeof(header), "%08d", data_len);
            SEND_DATA( v, header,8);
            SEND_DATA( v, data, data_len );
            free(data);
            return;
        }

    }   
    SEND_MSG( v, "00000000" );
}

void    vj_event_set_kf_status_param( void *ptr, const char format[], va_list ap)
{
    int args[4];
    veejay_t *v = (veejay_t*)ptr;

    P_A(args,sizeof(args),NULL,0,format,ap);

    if(SAMPLE_PLAYING(v))
    {
        SAMPLE_DEFAULTS(args[0]);

        if(keyframe_is_chain_opacity_parameter(args[2])) {
            sample_chain_fade_set_kf_status(args[0], args[3], 0);
            if(sample_get_chain_fade_kf_port(args[0]))
                keyframe_set_param_status(args[0], VJ_KF_ENTRY_CHAIN_FADE, VJ_KF_PARAM_CHAIN_OPACITY, args[3], 1);
        }
        else
            keyframe_set_param_status( args[0], args[1], args[2], args[3], 1 );
    }
    else if (STREAM_PLAYING(v))
    {
        STREAM_DEFAULTS(args[0]);
        if(keyframe_is_chain_opacity_parameter(args[2])) {
            vj_tag_chain_fade_set_kf_status(args[0], args[3], 0);
            if(vj_tag_get_chain_fade_kf_port(args[0]))
                keyframe_set_param_status(args[0], VJ_KF_ENTRY_CHAIN_FADE, VJ_KF_PARAM_CHAIN_OPACITY, args[3], 0);
        }
        else
            keyframe_set_param_status( args[0], args[1], args[2], args[3], 0 );
    }
}

void    vj_event_set_kf_status( void *ptr,  const char format[],    va_list ap  )
{
    int args[3];
    veejay_t *v = (veejay_t*)ptr;

    P_A(args,sizeof(args), NULL,0,format,ap);

    if(SAMPLE_PLAYING(v))
    {
        sample_chain_set_kf_status( v->uc->sample_id, args[0],args[1] );
        sample_set_kf_type( v->uc->sample_id,args[0],args[2]);
        veejay_msg(VEEJAY_MSG_INFO, "Sample %d is using animated parameter values", v->uc->sample_id);
    } else if (STREAM_PLAYING(v))
    {
        vj_tag_chain_set_kf_status(v->uc->sample_id,args[0],args[1] );
        vj_tag_set_kf_type(v->uc->sample_id,args[0],args[2]);
        veejay_msg(VEEJAY_MSG_INFO, "Stream %d is using animated parameter values", v->uc->sample_id);

    }
}
void    vj_event_reset_kf( void *ptr,   const char format[],    va_list ap  )
{
    int args[3];
    veejay_t *v = (veejay_t*)ptr;

    P_A(args,sizeof(args), NULL,0,format,ap);

    if(SAMPLE_PLAYING(v))
    {
        sample_chain_reset_kf( v->uc->sample_id, args[0] );
    } else if (STREAM_PLAYING(v))
    {
        vj_tag_chain_reset_kf( v->uc->sample_id, args[0] );
    }
}

void    vj_event_del_keyframes( void *ptr, const char format[], va_list ap )
{
    int args[3];
    veejay_t *v = (veejay_t*)ptr;

    P_A(args,sizeof(args),NULL,0,format,ap);

    if(SAMPLE_PLAYING(v))
    {
        if(keyframe_is_chain_opacity_parameter(args[1]))
            sample_chain_fade_clear_kf(v->uc->sample_id);
        else
            keyframe_clear_entry( v->uc->sample_id, args[0], args[1], 1 );
    }
    else if (STREAM_PLAYING(v)) {
        if(keyframe_is_chain_opacity_parameter(args[1]))
            vj_tag_chain_fade_clear_kf(v->uc->sample_id);
        else
            keyframe_clear_entry( v->uc->sample_id, args[0], args[1], 0 );
    }
}

static  void    *select_dict( veejay_t *v , int n )
{
    if( SAMPLE_PLAYING(v) )
        return sample_get_dict( n );
    else if(STREAM_PLAYING(v))
        return vj_tag_get_dict( n );
    return NULL;
}

void    vj_event_add_subtitle(  void *ptr,  const char format[],    va_list ap  )
{
    char text[2048];
    int args[6];
    int k;
    veejay_t *v = (veejay_t*)ptr;

    if(!v->font)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "No font renderer active");
        return;
    }

    P_A(args,sizeof(args),text,sizeof(text), format,ap);

    void *dict = select_dict( v, v->uc->sample_id );
    if(!dict)
    {
        return;
    }

    int len = strlen( text );
    if ( len <= 0 )
    {
        veejay_msg(VEEJAY_MSG_ERROR, "No text given");
        return;
    }
    for( k = 0; k < len ; k ++ ) {
        if( !isprint( text[k] ) )
            text[k] = 0x20;
    }
        
    if( args[3] < 0 || args[4] < 0 ||
            args[3] >= v->video_output_width ||
            args[4] >= v->video_output_height )
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                "Invalid XY position");
        return;
    }

    vj_font_set_dict( v->font, dict );

    int id = vj_font_new_text( v->font, (unsigned char*) text, (long) args[1], (long)args[2], args[0] );
    
    vj_font_set_position( v->font, args[3] ,args[4] );

    char newslot[16];
    snprintf(newslot, sizeof(newslot), "%05d%05d", 5, id);
    SEND_MSG(v,newslot);    
}
void    vj_event_upd_subtitle(  void *ptr,  const char format[],    va_list ap  )
{
    int args[5]; 
    char text[2048];

    veejay_t *v = (veejay_t*)ptr;
    P_A(args,sizeof(args),text,sizeof(text), format,ap);

    if(!v->font )
    {
        veejay_msg(0, "No font renderer active");
        return;
    }

    void *dict = select_dict( v, v->uc->sample_id );
    if(dict)
    {
        vj_font_set_dict( v->font, dict );
        vj_font_update_text( v->font, (long) args[1], (long) args[2], args[0], text );
    }
}

void    vj_event_del_subtitle(  void *ptr,  const char format[],    va_list ap  )
{
    int args[5];
    veejay_t *v = (veejay_t*)ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);
    
    if(!v->font)
    {
        veejay_msg(0, "No font renderer active");
        return;
    }


    void *dict = select_dict( v, v->uc->sample_id );
    if(dict)
    {
        vj_font_set_dict( v->font, dict );
        vj_font_del_text( v->font, args[0] );
    }
}

void    vj_event_font_set_position( void *ptr,  const char format[],    va_list ap  )
{
    int args[5];
    veejay_t *v = (veejay_t*)ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(!v->font)
    {
        veejay_msg(0, "No font renderer active");
        return;
    }

    void *dict = select_dict( v, v->uc->sample_id );
    if(dict)
    {
        vj_font_set_dict( v->font, dict );
        vj_font_set_position( v->font, args[0] ,args[1] );
    }
}

void    vj_event_font_set_color(    void *ptr,  const char format[],    va_list ap  )
{
    int args[6];
    veejay_t *v = (veejay_t*)ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(!v->font)
    {
        veejay_msg(0, "No font renderer active");
        return;
    }

    void *dict = select_dict( v, v->uc->sample_id );
    if(dict)
    {
        vj_font_set_dict( v->font, dict );

        switch( args[4] )
        {
            case 0:
                vj_font_set_outline_and_border(v->font, args[0],args[1]  );
                break;
            case 1:
                vj_font_set_fgcolor( v->font,args[0],args[1],args[2],args[3] );
                break;
            case 2:
                vj_font_set_bgcolor( v->font,args[0],args[1],args[2],args[3] );
                break;
            case 3:
                vj_font_set_lncolor( v->font,args[0],args[1],args[2],args[3] );
            break;
            default:
                veejay_msg(0, "Invalid mode. Use 0=outline/border 1=FG,2=BG,3=LN" );
                break;
        }
    }
}
void    vj_event_font_set_size_and_font(    void *ptr,  const char format[],    va_list ap  )
{
    int args[5];
    veejay_t *v = (veejay_t*)ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);
 
    if(!v->font)
    {
        veejay_msg(0, "No font renderer active");
        return;
    }
 
    void *dict = select_dict( v, v->uc->sample_id );
    if(dict)
    {
        vj_font_set_dict( v->font, dict );
        vj_font_set_size_and_font(v->font, args[0],args[1]);
    }
}
#endif

static void vj_event_sample_next1( veejay_t *v )
{
    if( v->seq->active ){
        int next_type = 0;
        int next_bank = v->seq->active_bank;
        int next_slot = 0;
        int next_id = vj_perform_next_sequence(v, &next_type, &next_bank, &next_slot);

        if(next_id <= 0)
            return;

        int consume_queue = (next_bank == v->seq->queued_bank && next_bank != v->seq->active_bank);
        vj_sequence_store_active_bank(v->seq);
        vj_sequence_load_bank(v->seq, next_bank);
        v->seq->current = next_slot;
        if(consume_queue)
            v->seq->queued_bank = -1;
        if(vj_sequence_bank_valid(v->seq->active_bank))
            v->seq->banks[v->seq->active_bank].current = next_slot;

        int playback_mode = (next_type == 0 || next_type == VJ_PLAYBACK_MODE_SAMPLE) ? VJ_PLAYBACK_MODE_SAMPLE : VJ_PLAYBACK_MODE_TAG;

        veejay_reset_sample_positions(v, -1);
        veejay_change_playback_mode(v, playback_mode, next_id);
        vj_event_release_beat_transport_for_source_switch(v);
        return;
    }
    if( SAMPLE_PLAYING(v)) {
        int s = (atomic_load_int(&v->settings->current_playback_speed) < 0 ? -1 : 1 );
        int n = v->uc->sample_id + s;
        if( sample_exists(n) ) {
            veejay_change_playback_mode_transition(
                v, VJ_PLAYBACK_MODE_SAMPLE, n);
        } else {
            n = v->uc->sample_id;
            int stop = sample_highest_valid_id();
            while(!sample_exists(n) ) {
                n += s;
                if( n > stop || n < 1 ) {
                    return;
                }
            }
            veejay_change_playback_mode_transition(
                v, VJ_PLAYBACK_MODE_SAMPLE, n);
        }
    }
    else if ( STREAM_PLAYING(v)) {
        int n = v->uc->sample_id + 1;
        if( vj_tag_exists(n) ) {
            veejay_change_playback_mode_transition(
                v, VJ_PLAYBACK_MODE_TAG, n );
        }
        else {
            n = 1;
            int stop = vj_tag_highest_valid_id();
            while( !vj_tag_exists(n) ) {
                n ++;
                if( n > stop ) {
                    return;
                }
            }
            veejay_change_playback_mode_transition(
                v, VJ_PLAYBACK_MODE_TAG, n );
        }
    }
}

void    vj_event_sample_next( void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    vj_event_sample_next1( v );
}


static int vj_sequence_bank_valid(int bank)
{
    return bank >= 0 && bank < VJ_SEQUENCE_BANKS;
}

static int vj_sequence_all_bank_mask(void)
{
    return (1 << VJ_SEQUENCE_BANKS) - 1;
}

static int vj_sequence_selected_bank_mask(sequencer_t *s)
{
    int bank;
    int mask;

    if(!s)
        return 0;

    bank = s->active_bank;
    if(!vj_sequence_bank_valid(bank))
        bank = 0;

    mask = s->selected_bank_mask & vj_sequence_all_bank_mask();
    if(mask == 0)
        mask = (1 << bank);

    mask |= (1 << bank);
    s->selected_bank_mask = mask;

    return mask;
}

static int vj_sequence_selected_slot_count(sequencer_t *s)
{
    int mask = vj_sequence_selected_bank_mask(s);
    int count = 0;

    if(!s)
        return 0;

    for(int bank = 0; bank < VJ_SEQUENCE_BANKS; bank++) {
        if(!(mask & (1 << bank)))
            continue;
        count += vj_sequence_count_slots(s->banks[bank].samples);
    }

    return count;
}

static int vj_sequence_selected_duration(veejay_t *v)
{
    sequencer_t *s = v ? v->seq : NULL;
    int mask = vj_sequence_selected_bank_mask(s);
    int frames = 0;

    if(!s)
        return 0;

    for(int bank = 0; bank < VJ_SEQUENCE_BANKS; bank++) {
        if(!(mask & (1 << bank)))
            continue;

        for(int i = 0; i < MAX_SEQUENCES; i++) {
            int id = s->banks[bank].samples[i].sample_id;
            int type = s->banks[bank].samples[i].type;

            if(id <= 0)
                continue;

            if(type == 0) {
                if(sample_exists(id))
                    frames += sample_get_frame_length(id);
            }
            else {
                if(vj_tag_exists(id))
                    frames += vj_tag_get_n_frames(id);
            }
        }
    }

    return frames;
}

static unsigned int vj_sequence_next_revision(unsigned int revision)
{
    revision++;
    return revision == 0 ? 1 : revision;
}

static void vj_sequence_store_active_bank(sequencer_t *s)
{
    int bank = s->active_bank;

    if(!vj_sequence_bank_valid(bank))
        bank = 0;

    veejay_memcpy(s->banks[bank].samples, s->samples, sizeof(seq_sample_t) * MAX_SEQUENCES);
    s->banks[bank].size = vj_sequence_count_slots(s->samples);
    s->banks[bank].current = s->current;
    s->size = s->banks[bank].size;
    vj_sequence_selected_bank_mask(s);
}

static void vj_sequence_touch_active_bank(sequencer_t *s)
{
    int bank = s->active_bank;

    if(!vj_sequence_bank_valid(bank))
        bank = 0;

    s->revision = vj_sequence_next_revision(s->revision);
    s->banks[bank].revision = vj_sequence_next_revision(s->banks[bank].revision);
    vj_sequence_store_active_bank(s);
}

static void vj_sequence_load_bank(sequencer_t *s, int bank)
{
    if(!vj_sequence_bank_valid(bank))
        bank = 0;

    s->active_bank = bank;
    veejay_memcpy(s->samples, s->banks[bank].samples, sizeof(seq_sample_t) * MAX_SEQUENCES);
    s->size = vj_sequence_count_slots(s->samples);
    s->current = s->banks[bank].current;

    if(s->current < 0 || s->current >= MAX_SEQUENCES)
        s->current = 0;

    vj_sequence_selected_bank_mask(s);
}

static void vj_event_release_beat_transport_for_source_switch(veejay_t *v)
{
#ifdef HAVE_JACK
    if(!v || !v->settings)
        return;

    vj_audio_beat_release_transport(v, &v->settings->audio_beat);
#else
    (void)v;
#endif
}

static void vj_event_clear_sequence_boundary_state(veejay_t *v)
{
    if(!v || !v->settings)
        return;

    atomic_store_int(&v->settings->sequence_boundary, 0);
    v->settings->sequence_random_id = 0;
    v->settings->sequence_random_ticks_left = 0;
}

void    vj_event_sequencer_add_sample(      void *ptr,  const char format[],    va_list ap )
{
    int args[5];
    veejay_t *info = (veejay_t*)ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    int seq = args[0];
    int id = args[1];
    int type = args[2];
    int bank = args[3];

    if(bank < 0)
        bank = info->seq->active_bank;

    if(!vj_sequence_bank_valid(bank)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Sequence bank %d is invalid", bank);
        return;
    }

    if(seq < 0 || seq >= MAX_SEQUENCES)
    {
        veejay_msg(VEEJAY_MSG_ERROR,"Slot not within bounds");
        return;
    }

    seq_sample_t *samples = vj_sequence_edit_bank_samples(info->seq, bank);

    if(type == 0) {
        if(sample_exists(id))
        {
            samples[seq].sample_id = id;
            samples[seq].type = type;
            vj_sequence_touch_bank(info->seq, bank);
            veejay_msg(VEEJAY_MSG_INFO,
                       "Added sample %d to sequence bank %d slot %d/%d",
                       id, bank, seq, MAX_SEQUENCES);
        }
        else
        {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Sample %d does not exist. It cannot be added to the sequencer",
                       id);
        }
    }
    else {
        if(vj_tag_exists(id))
        {
            samples[seq].sample_id = id;
            samples[seq].type = vj_tag_get_type(id);
            vj_sequence_touch_bank(info->seq, bank);
            veejay_msg(VEEJAY_MSG_INFO,
                       "Added stream %d to sequence bank %d slot %d/%d",
                       id, bank, seq, MAX_SEQUENCES);
        }
        else
        {
            veejay_msg(VEEJAY_MSG_ERROR,
                       "Stream %d does not exist. It cannot be added to the sequencer",
                       id);
        }
    }
}

void    vj_event_sequencer_del_sample(      void *ptr,  const char format[],    va_list ap )
{
    int args[5];
    veejay_t *info = (veejay_t*)ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    int seq_it = args[0];
    int bank = args[1];

    if(bank < 0)
        bank = info->seq->active_bank;

    if(!vj_sequence_bank_valid(bank)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Sequence bank %d is invalid", bank);
        return;
    }

    seq_sample_t *samples = vj_sequence_edit_bank_samples(info->seq, bank);

    if(seq_it == -1) {
        for(int i = 0; i < MAX_SEQUENCES; i++)
        {
            samples[i].sample_id = 0;
            samples[i].type = 0;
        }

        if(info->seq->queued_bank == bank) {
            info->seq->queued_bank = -1;
            vj_event_rearm_sequence_transition(info);
        }

        if(bank == info->seq->active_bank) {
            info->seq->active = 0;
            info->seq->current = 0;
        }
        else {
            info->seq->banks[bank].current = 0;
        }

        vj_sequence_touch_bank(info->seq, bank);
        veejay_msg(VEEJAY_MSG_INFO, "Deleted all sequences in bank %d", bank);
        return;
    }

    if(seq_it < 0 || seq_it >= MAX_SEQUENCES)
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Sequence slot %d is not used, nothing deleted",
                   seq_it);
        return;
    }

    if(samples[seq_it].sample_id)
    {
        veejay_msg(VEEJAY_MSG_INFO,
                   "Deleted sequence bank %d slot %d (Sample %d)",
                   bank, seq_it, samples[seq_it].sample_id);
        samples[seq_it].sample_id = 0;
        samples[seq_it].type = 0;
        vj_sequence_touch_bank(info->seq, bank);

        if(info->seq->queued_bank == bank && vj_sequence_count_slots(samples) == 0) {
            info->seq->queued_bank = -1;
            vj_event_rearm_sequence_transition(info);
        }
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Sequence bank %d slot %d already empty",
                   bank, seq_it);
    }
}

void    vj_event_get_sample_sequences(      void *ptr,  const char format[],    va_list ap )
{
    veejay_t *v = (veejay_t*)ptr;
    int i;

    vj_sequence_store_active_bank(v->seq);

    if( v->seq->size <= 0 )
    {
        SEND_MSG(v,"000000");
        return;
    }

    char *s_print_buf = get_print_buf( 32  + (MAX_SEQUENCES*6));
    snprintf(s_print_buf, 32 + (MAX_SEQUENCES * 6), "%06d%04d%04d%04d",
            ( 12 + (6*MAX_SEQUENCES)),
            v->seq->current,MAX_SEQUENCES, v->seq->active );

    for( i =0; i < MAX_SEQUENCES ;i ++ )
    {
        char tmp[32];
        snprintf(tmp, sizeof(tmp), "%04d%02d", v->seq->samples[i].sample_id, v->seq->samples[i].type);
        veejay_strncat(s_print_buf, tmp, 6 );
    }

    SEND_MSG(v, s_print_buf );
    free(s_print_buf);
}

void vj_event_get_sample_sequences_all(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    const int bank_payload = 22 + (MAX_SEQUENCES * 6);
    const int payload_len = 18 + (VJ_SEQUENCE_BANKS * bank_payload);
    char *s_print_buf = get_print_buf(32 + payload_len);
    char tmp[64];

    vj_sequence_store_active_bank(v->seq);

    snprintf(s_print_buf, 32 + payload_len, "%06d%04d%04d%010u",
             payload_len, v->seq->active_bank, v->seq->active, v->seq->revision);

    for(int bank = 0; bank < VJ_SEQUENCE_BANKS; bank++) {
        sequence_bank_t *b = &(v->seq->banks[bank]);

        snprintf(tmp, sizeof(tmp), "%04d%04d%04d%010u",
                 bank, b->current, b->size, b->revision);
        veejay_strncat(s_print_buf, tmp, 22);

        for(int i = 0; i < MAX_SEQUENCES; i++) {
            snprintf(tmp, sizeof(tmp), "%04d%02d", b->samples[i].sample_id, b->samples[i].type);
            veejay_strncat(s_print_buf, tmp, 6);
        }
    }

    SEND_MSG(v, s_print_buf);
    free(s_print_buf);
}


void vj_event_sequence_timeline(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1];
    int bank;
    int entries = 0;
    int finite = 1;
    long long total = 0;
    long long cursor = 0;
    const int header_len = VJ_SEQUENCE_TIMELINE_HEADER_LENGTH;
    const int entry_len = VJ_SEQUENCE_TIMELINE_ENTRY_LENGTH;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(!v)
        return;

    if(!v->seq) {
        SEND_MSG(v, "00000000");
        return;
    }

    vj_sequence_store_active_bank(v->seq);

    bank = args[0];
    if(bank < 0)
        bank = v->seq->active_bank;

    if(!vj_sequence_bank_valid(bank)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid sequence timeline bank %d", bank);
        SEND_MSG(v, "00000000");
        return;
    }

    sequence_bank_t *b = &v->seq->banks[bank];

    for(int slot = 0; slot < MAX_SEQUENCES; slot++) {
        if(b->samples[slot].sample_id > 0)
            entries++;
    }

    const size_t body_cap = (size_t)header_len + ((size_t)entries * (size_t)entry_len) + 1;
    char *body = (char*)vj_calloc(body_cap);
    if(!body) {
        SEND_MSG(v, "00000000");
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to allocate %lu bytes memory for sequence timeline", body_cap);
        return;
    }

    char *out = body + header_len;
    size_t remaining = body_cap - (size_t)header_len;

    for(int slot = 0; slot < MAX_SEQUENCES; slot++) {
        seq_sample_t *entry = &b->samples[slot];
        int known = 0;
        long long length;
        long long start;

        if(entry->sample_id <= 0)
            continue;

        length = vj_sequence_slot_duration(v,
                                           entry->sample_id,
                                           entry->type,
                                           &known);
        start = finite ? cursor : -1;

        if(!known || length < 1) {
            finite = 0;
            total = -1;
            start = -1;
            length = -1;
        }
        else if(finite) {
            if(cursor > LLONG_MAX - length) {
                finite = 0;
                total = -1;
                start = -1;
                length = -1;
            }
            else {
                cursor += length;
                total = cursor;
            }
        }

        int n = snprintf(out,
                         remaining,
                         "%03d%05d%02d%012lld%012lld",
                         slot,
                         entry->sample_id,
                         entry->type,
                         start,
                         length);
        if(n != entry_len) {
            free(body);
            SEND_MSG(v, "00000000");
            veejay_msg(VEEJAY_MSG_ERROR, "Unable to write sequence timeline entry (wrote %d, expected %d)", n, entry_len);
            return;
        }

        out += n;
        remaining -= (size_t)n;
    }

    char header[29];
    int header_written = snprintf(header,
                                  sizeof(header),
                                  "%02d%010u%01d%012lld%03d",
                                  bank,
                                  b->revision,
                                  finite,
                                  finite ? total : -1,
                                  entries);
    if(header_written != header_len) {
        free(body);
        SEND_MSG(v, "00000000");
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to write sequence timeline header (wrote %d, expected %d)", header_written, header_len);
        return;
    }
    memcpy(body, header, (size_t)header_len);

    const int body_len = header_len + (entries * entry_len);
    char *packet = (char*) vj_malloc(body_len + 9);
    if(!packet) {
        free(body);
        SEND_MSG(v, "00000000");
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to allocate memory for sequence timeline packet");
        return;
    }
    snprintf(packet, body_len + 9, "%08d%s", body_len, body);
    SEND_MSG(v, packet);

    free(packet);
    free(body);
}

void vj_event_sequence_pattern_get(void *ptr, const char format[], va_list ap)
{
    (void)format;
    (void)ap;

    veejay_t *v = (veejay_t*)ptr;
    sequencer_t *seq = v ? v->seq : NULL;

    if(!v)
        return;
    if(!seq) {
        SEND_MSG(v, "00000000");
        return;
    }

    const char *pattern_format = seq->vims_pattern_format[0] ?
        seq->vims_pattern_format : "gvr-vims-pattern-b64-v1";
    const char *data = seq->vims_pattern_data ? seq->vims_pattern_data : "";
    size_t format_len = strnlen(pattern_format, VJ_SEQUENCE_PATTERN_FORMAT_MAX - 1);
    size_t data_len = seq->vims_pattern_data ? seq->vims_pattern_length : 0;

    if(data_len > VJ_SEQUENCE_PATTERN_DATA_MAX)
        data_len = VJ_SEQUENCE_PATTERN_DATA_MAX;

    const size_t body_len = VJ_SEQUENCE_PATTERN_HEADER_LENGTH + format_len + data_len;
    char *packet = get_print_buf((int)body_len + 9);
    if(!packet)
        return;
    char *out = packet;

    out += snprintf(out, body_len + 9, "%08zu%010u%03zu%08zu",
                    body_len,
                    seq->vims_pattern_revision,
                    format_len,
                    data_len);

    if(format_len > 0) {
        veejay_memcpy(out, pattern_format, format_len);
        out += format_len;
    }
    if(data_len > 0) {
        veejay_memcpy(out, data, data_len);
        out += data_len;
    }
    *out = '\0';

    SEND_MSG(v, packet);
    free(packet);
}

void vj_event_sequence_pattern_set(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;
    int args[1];
    char *data = (char*)vj_malloc(VJ_SEQUENCE_PATTERN_DATA_MAX + 1);

    if(!data)
        return;

    data[0] = '\0';
    P_A(args, sizeof(args), data, VJ_SEQUENCE_PATTERN_DATA_MAX + 1, format, ap);

    size_t data_len = strnlen(data, VJ_SEQUENCE_PATTERN_DATA_MAX + 1);
    if(data_len > VJ_SEQUENCE_PATTERN_DATA_MAX) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "VIMS pattern document exceeds %d bytes",
                   VJ_SEQUENCE_PATTERN_DATA_MAX);
        free(data);
        return;
    }

    if(v && v->seq && vj_sequence_pattern_store(v->seq, args[0], data, data_len)) {
        veejay_msg(VEEJAY_MSG_INFO,
                   "Stored VIMS pattern document (%zu bytes, revision %u)",
                   data_len,
                   v->seq->vims_pattern_revision);
    }
    else {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to store VIMS pattern document");
    }

    free(data);
}

void vj_event_sequence_pattern_clear(void *ptr, const char format[], va_list ap)
{
    (void)format;
    (void)ap;

    veejay_t *v = (veejay_t*)ptr;
    if(!v || !v->seq)
        return;

    vj_sequence_pattern_clear(v->seq);
    veejay_msg(VEEJAY_MSG_INFO,
               "Cleared VIMS pattern document (revision %u)",
               v->seq->vims_pattern_revision);
}

static int vj_sequence_first_valid_slot(sequencer_t *s, int bank, int *type, int *slot)
{
    if(!s || !vj_sequence_bank_valid(bank))
        return 0;

    for(int i = 0; i < MAX_SEQUENCES; i++) {
        seq_sample_t *entry = &s->banks[bank].samples[i];

        if(entry->sample_id <= 0)
            continue;

        if(type)
            *type = entry->type;
        if(slot)
            *slot = i;
        return entry->sample_id;
    }

    return 0;
}

static void vj_event_rearm_sequence_transition(veejay_t *v)
{
    if(!v || !v->seq || !v->seq->active)
        return;

    int next_type = 0;
    int next_bank = v->seq->active_bank;
    int next_slot = v->seq->current;
    int next_id = vj_perform_next_sequence(v, &next_type, &next_bank, &next_slot);

    vj_perform_reset_transition(v);

    if(next_id <= 0)
        return;

    vj_perform_setup_transition(v,
                                next_id,
                                next_type,
                                v->uc->sample_id,
                                v->uc->playback_mode,
                                next_bank,
                                next_slot);
}

void vj_event_sequence_select(void *ptr, const char format[], va_list ap)
{
    int args[2] = { 0, 0 };
    veejay_t *v = (veejay_t*)ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    int bank = args[0];
    int requested_mask = args[1];

    if(!vj_sequence_bank_valid(bank)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Sequence bank %d is invalid", bank);
        return;
    }

    int old_bank = v->seq->active_bank;
    int old_mask;
    int mask_changed = 0;
    int queue_changed = 0;

    vj_sequence_store_active_bank(v->seq);
    old_mask = vj_sequence_selected_bank_mask(v->seq);

    if(requested_mask > 0) {
        int mask = requested_mask & vj_sequence_all_bank_mask();
        if(mask == 0)
            mask = (1 << bank);
        mask |= (1 << bank);
        if(mask != old_mask) {
            v->seq->selected_bank_mask = mask;
            mask_changed = 1;
        }
    }
    else {
        int mask = (1 << bank);
        if(mask != old_mask) {
            v->seq->selected_bank_mask = mask;
            mask_changed = 1;
        }
    }

    if(v->seq->queued_bank != -1 &&
       !(bank == old_bank && requested_mask > 0 && mask_changed))
    {
        v->seq->queued_bank = -1;
        queue_changed = 1;
    }

    if(bank == v->seq->active_bank) {
        if(mask_changed || queue_changed) {
            if(v->seq->active) {
                vj_event_clear_sequence_boundary_state(v);
                vj_event_rearm_sequence_transition(v);
            }
            v->seq->revision = vj_sequence_next_revision(v->seq->revision);
            if(queue_changed)
                veejay_msg(VEEJAY_MSG_INFO,
                           "Selected sequence bank mask 0x%x (active bank %d; queued bank cleared)",
                           v->seq->selected_bank_mask,
                           bank);
            else
                veejay_msg(VEEJAY_MSG_INFO,
                           "Selected sequence bank mask 0x%x (active bank %d)",
                           v->seq->selected_bank_mask,
                           bank);
        }
        else {
            veejay_msg(VEEJAY_MSG_INFO, "Sequence bank %d already selected", bank);
        }
        return;
    }

    vj_event_release_beat_transport_for_source_switch(v);
    vj_event_clear_sequence_boundary_state(v);
    vj_perform_reset_transition(v);

    vj_sequence_store_active_bank(v->seq);
    vj_sequence_load_bank(v->seq, bank);
    v->seq->revision = vj_sequence_next_revision(v->seq->revision);

    veejay_msg(VEEJAY_MSG_INFO,
               "Selected sequence bank %d (%d slots, mask 0x%x, previous %d)",
               bank,
               v->seq->size,
               v->seq->selected_bank_mask,
               old_bank);

    if(v->seq->active) {
        int next_type = 0;
        int slot = v->seq->current;
        int next_id = vj_perform_get_next_sequence_id(v, &next_type, v->seq->current, &slot);

        if(next_id <= 0) {
            v->seq->active = 0;
            v->seq->current = 0;
            v->seq->banks[v->seq->active_bank].current = 0;
            vj_sequence_touch_active_bank(v->seq);
            veejay_msg(VEEJAY_MSG_ERROR, "Selected sequence banks are empty; sequencer disabled");
            return;
        }

        v->seq->current = slot;
        v->seq->banks[v->seq->active_bank].current = slot;

        int playback_mode = (next_type == 0 || next_type == VJ_PLAYBACK_MODE_SAMPLE) ? VJ_PLAYBACK_MODE_SAMPLE : VJ_PLAYBACK_MODE_TAG;

        veejay_reset_sample_positions(v, -1);
        veejay_change_playback_mode(v, playback_mode, next_id);
        vj_event_release_beat_transport_for_source_switch(v);
    }
}


void vj_event_sequence_queue(void *ptr, const char format[], va_list ap)
{
    int args[1] = { -1 };
    veejay_t *v = (veejay_t*)ptr;
    P_A(args, sizeof(args), NULL, 0, format, ap);

    int bank = args[0];

    vj_sequence_store_active_bank(v->seq);

    if(bank == -1 || bank == v->seq->active_bank) {
        if(v->seq->queued_bank == -1) {
            veejay_msg(VEEJAY_MSG_INFO, "No sequence bank is queued");
            return;
        }

        v->seq->queued_bank = -1;
        v->seq->revision = vj_sequence_next_revision(v->seq->revision);
        vj_event_rearm_sequence_transition(v);
        veejay_msg(VEEJAY_MSG_INFO, "Cancelled queued sequence bank");
        return;
    }

    if(!vj_sequence_bank_valid(bank)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Sequence bank %d is invalid", bank);
        return;
    }

    if(vj_sequence_first_valid_slot(v->seq, bank, NULL, NULL) <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "Sequence bank %d is empty and cannot be queued", bank);
        return;
    }

    if(!v->seq->active) {
        v->seq->selected_bank_mask |= (1 << bank);
        vj_sequence_load_bank(v->seq, bank);
        v->seq->queued_bank = -1;
        v->seq->revision = vj_sequence_next_revision(v->seq->revision);
        veejay_msg(VEEJAY_MSG_INFO,
                   "Sequence bank %d selected immediately because the sequencer is not active",
                   bank);
        return;
    }

    if(v->seq->queued_bank == bank) {
        veejay_msg(VEEJAY_MSG_INFO, "Sequence bank %d is already queued", bank);
        return;
    }

    v->seq->queued_bank = bank;
    v->seq->revision = vj_sequence_next_revision(v->seq->revision);
    vj_event_rearm_sequence_transition(v);

    veejay_msg(VEEJAY_MSG_INFO,
               "Queued sequence bank %d after bank %d finishes",
               bank,
               v->seq->active_bank);
}

void vj_event_sequence_copy(void *ptr, const char format[], va_list ap)
{
    int args[2];
    veejay_t *v = (veejay_t*)ptr;
    P_A(args,sizeof(args),NULL,0,format,ap);

    int src = args[0];
    int dst = args[1];

    if(!vj_sequence_bank_valid(src) || !vj_sequence_bank_valid(dst)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Invalid sequence bank copy %d -> %d", src, dst);
        return;
    }

    if(src == dst) {
        veejay_msg(VEEJAY_MSG_INFO, "Sequence bank copy %d -> %d ignored", src, dst);
        return;
    }

    vj_sequence_store_active_bank(v->seq);

    veejay_memcpy(v->seq->banks[dst].samples, v->seq->banks[src].samples, sizeof(seq_sample_t) * MAX_SEQUENCES);
    v->seq->banks[dst].current = v->seq->banks[src].current;
    v->seq->banks[dst].size = vj_sequence_count_slots(v->seq->banks[dst].samples);
    v->seq->banks[dst].revision = vj_sequence_next_revision(v->seq->banks[dst].revision);
    v->seq->revision = vj_sequence_next_revision(v->seq->revision);

    if(dst == v->seq->active_bank)
        vj_sequence_load_bank(v->seq, dst);

    if(dst == v->seq->queued_bank && v->seq->banks[dst].size <= 0) {
        v->seq->queued_bank = -1;
        vj_event_rearm_sequence_transition(v);
    }

    veejay_msg(VEEJAY_MSG_INFO, "Copied sequence bank %d to bank %d", src, dst);
}

void vj_event_sequence_clear_all(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*)ptr;

    for(int bank = 0; bank < VJ_SEQUENCE_BANKS; bank++) {
        veejay_memset(v->seq->banks[bank].samples, 0, sizeof(seq_sample_t) * MAX_SEQUENCES);
        v->seq->banks[bank].size = 0;
        v->seq->banks[bank].current = 0;
        v->seq->banks[bank].revision = vj_sequence_next_revision(v->seq->banks[bank].revision);
    }

    veejay_memset(v->seq->samples, 0, sizeof(seq_sample_t) * MAX_SEQUENCES);
    v->seq->active = 0;
    v->seq->current = 0;
    v->seq->size = 0;
    v->seq->selected_bank_mask = (1 << v->seq->active_bank);
    v->seq->queued_bank = -1;
    v->seq->revision = vj_sequence_next_revision(v->seq->revision);

    veejay_msg(VEEJAY_MSG_INFO, "Cleared all sequence banks");
}

void vj_event_sample_sequencer_active(void *ptr, const char format[], va_list ap)
{
    int args[5] = { 0, 0, 0, 0, 0 };
    veejay_t *v = (veejay_t*) ptr;

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if (args[0] == 0)
    {
        const int cur_mode = v->uc->playback_mode;
        const int cur_id   = v->uc->sample_id;

        vj_event_release_beat_transport_for_source_switch(v);
        vj_event_clear_sequence_boundary_state(v);

        v->seq->active = 0;
        v->seq->current = 0;
        v->seq->queued_bank = -1;
        if(vj_sequence_bank_valid(v->seq->active_bank))
            v->seq->banks[v->seq->active_bank].current = 0;
        v->seq->revision = vj_sequence_next_revision(v->seq->revision);

        vj_perform_reset_transition(v);

        if (cur_mode == VJ_PLAYBACK_MODE_SAMPLE && sample_exists(cur_id)) {
            sample_set_loop_stats(cur_id, 0);
            sample_set_loops(cur_id, -1);
        }
        else if (cur_mode == VJ_PLAYBACK_MODE_TAG && vj_tag_exists(cur_id)) {
            vj_tag_set_loop_stats(cur_id, 0);
            vj_tag_set_loops(cur_id, -1);
        }

        if(v->settings && atomic_load_int(&v->settings->current_playback_speed) == 0) {
            int resume_speed = v->settings->previous_playback_speed;
            if(resume_speed == 0)
                resume_speed = 1;
            veejay_set_speed(v, resume_speed, 0);
            const int effective_speed =
                atomic_load_int(&v->settings->current_playback_speed);
            vj_event_audio_beat_user_transport_override(v, effective_speed);
        }

        veejay_msg(VEEJAY_MSG_INFO,"Sample sequencer disabled; current source keeps looping");
        return;
    }

    vj_sequence_store_active_bank(v->seq);
    v->seq->queued_bank = -1;

    if (vj_sequence_selected_slot_count(v->seq) == 0)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Selected sequence banks are empty. Please add samples first");
        return;
    }

    vj_event_release_beat_transport_for_source_switch(v);
    vj_event_clear_sequence_boundary_state(v);
    vj_perform_reset_transition(v);

    v->seq->current = 0;
    if(vj_sequence_bank_valid(v->seq->active_bank))
        v->seq->banks[v->seq->active_bank].current = 0;

    int next_type = 0;
    int next_sample_id = vj_perform_get_next_sequence_id(v, &next_type, 0, &(v->seq->current));

    if (next_sample_id <= 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "Sample sequencer is empty");
        return;
    }

    if(vj_sequence_bank_valid(v->seq->active_bank))
        v->seq->banks[v->seq->active_bank].current = v->seq->current;

    const int playback_mode = (next_type == 0 || next_type == VJ_PLAYBACK_MODE_SAMPLE) ? VJ_PLAYBACK_MODE_SAMPLE : VJ_PLAYBACK_MODE_TAG;

    if (playback_mode == VJ_PLAYBACK_MODE_SAMPLE) {
        if (!sample_exists(next_sample_id)) {
            veejay_msg(VEEJAY_MSG_ERROR,"Sequencer sample %d does not exist",next_sample_id);
            return;
        }
    }
    else {
        if (!vj_tag_exists(next_sample_id)) {
            veejay_msg(VEEJAY_MSG_ERROR,"Sequencer stream %d does not exist",next_sample_id);
            return;
        }
    }

    v->seq->active = 1;
    v->seq->revision = vj_sequence_next_revision(v->seq->revision);

    if(v->settings && atomic_load_int(&v->settings->current_playback_speed) == 0) {
        int resume_speed = v->settings->previous_playback_speed;
        if(resume_speed == 0)
            resume_speed = 1;
        veejay_set_speed(v, resume_speed, 0);
        const int effective_speed =
            atomic_load_int(&v->settings->current_playback_speed);
        vj_event_audio_beat_user_transport_override(v, effective_speed);
    }

    veejay_reset_sample_positions(v, -1);
    veejay_change_playback_mode(v, playback_mode, next_sample_id);
    vj_event_release_beat_transport_for_source_switch(v);

    veejay_msg(VEEJAY_MSG_INFO, "Sample sequencer enabled");
}

void    vj_event_sample_set_loops       (   void *ptr,  const char format[],     va_list ap )
{
    veejay_t *v = (veejay_t*)ptr;
    int args[2];
    P_A(args,sizeof(args),NULL,0,format,ap);

    if(SAMPLE_PLAYING(v)) {
        SAMPLE_DEFAULTS(args[0]);
        sample_set_loop_stat_stop( args[0], args[1] );
        veejay_msg(VEEJAY_MSG_INFO,"Set loop stop to %d on sample %d",args[1], args[0]);
    }
    else if (STREAM_PLAYING(v)) {
        STREAM_DEFAULTS(args[0]);
        vj_tag_set_loop_stat_stop( args[0], args[1]);
        veejay_msg(VEEJAY_MSG_INFO,"Set loop stop to %d on stream %d",args[1], args[0]);
    }
}

#define SAMPLE_IMAGE_ERROR "00000000000000000"
void    vj_event_get_sample_image       (   void *ptr,  const char format[],    va_list ap  )
{
    veejay_t *v = (veejay_t*)ptr;
    int args[4];
    
    P_A(args,sizeof(args),NULL,0,format,ap);

    int max_w = vj_perform_preview_max_width(v);
    int max_h = vj_perform_preview_max_height(v);
        
    int w = args[2]; 
    int h = args[3];

    int type = args[1];

    if( type == 0 ) {
        SAMPLE_DEFAULTS(args[0]);
    }
    else {
        STREAM_DEFAULTS(args[0]);
    }

    int id = args[0];

    int startFrame = (type == 0 ? 0 : -1);

    if( w <= 0 || h <= 0 || w >= max_w || h >= max_h )
    {
        veejay_msg(0, "Invalid image dimension %dx%d requested (max is %dx%d)",w,h,max_w,max_h );
        SEND_MSG(v, SAMPLE_IMAGE_ERROR );
        return;
    }

    size_t dstlen = 0;
    
    editlist *el = ( type == VJ_PLAYBACK_MODE_SAMPLE ? sample_get_editlist(id) : v->edit_list );
    if( el == NULL && type == VJ_PLAYBACK_MODE_SAMPLE ) {
        veejay_msg(0, "No such sample %d", id );
        SEND_MSG(v, SAMPLE_IMAGE_ERROR );
        return;
    }

    uint8_t *img[4] = { 0 };
    if( sample_image_buffer == NULL ) {
        sample_image_buffer = (uint8_t*) vj_malloc( sizeof(uint8_t) * v->video_output_width * v->video_output_height * 4);
    }
    if( sample_image_buffer == NULL ) {
        veejay_msg(0, "Not enough memory", id );
        SEND_MSG(v, SAMPLE_IMAGE_ERROR );
        return;
    }

    img[0] = sample_image_buffer;
    img[1] = img[0] + v->video_output_width * v->video_output_height;
    img[2] = img[1] + v->video_output_width * v->video_output_height;

    if( startFrame >= 0 ) {
        int ret = vj_el_get_video_frame( el, startFrame, img );
        if( ret == 0 ) {
            veejay_msg(VEEJAY_MSG_WARNING,"Unable to decode frame %ld", startFrame);
            SEND_MSG(v, SAMPLE_IMAGE_ERROR );
            return;
        }
    }
    else {
        SEND_MSG(v, SAMPLE_IMAGE_ERROR );
        return;
    }   

    VJFrame *frame = yuv_yuv_template( img[0],img[1],img[2], v->video_output_width, v->video_output_height,
            get_ffmpeg_pixfmt( v->pixel_format ));

    if( use_bw_preview_ ) {
        dstlen = vj_fastbw_picture_save_to_mem(
                frame,
                w,
                h,
                vj_perform_get_preview_buffer(v));
    }
    else {
        dstlen = vj_fast_picture_save_to_mem(
                frame,
                w,
                h,
                vj_perform_get_preview_buffer(v) );
    }

    char header[13];
    int header_len = vj_event_build_legacy_image_header(header,
                                                        sizeof(header),
                                                        dstlen,
                                                        (uint64_t)id,
                                                        (uint64_t)type,
                                                        yuv_get_pixel_range());
    if(dstlen == 0 || header_len == 0) {
        veejay_msg(VEEJAY_MSG_ERROR,
                   "Unable to encode sample preview header for sample %d type %d (%zu bytes)",
                   id,
                   type,
                   dstlen);
        SEND_MSG(v, SAMPLE_IMAGE_ERROR);
        free(frame);
        return;
    }

    SEND_DATA(v, header, header_len);
    SEND_DATA(v, vj_perform_get_preview_buffer(v), dstlen);

    free(frame);

}


void vj_event_alpha_composite(void *ptr, const char format[], va_list ap)
{
    veejay_t *v = (veejay_t*) ptr;
    int args[2];

    P_A(args, sizeof(args), NULL, 0, format, ap);

    if(args[0] != 0 && args[0] != 1) {
        veejay_msg(VEEJAY_MSG_ERROR, "Alpha clear must be 0 or 1");
        return;
    }

    int alpha_value = args[1];
    if(alpha_value < 0)
        alpha_value = 0;
    else if(alpha_value > 255)
        alpha_value = 255;

    v->settings->clear_alpha = args[0];
    v->settings->alpha_value = alpha_value;

    if(v->settings->clear_alpha)
        veejay_msg(VEEJAY_MSG_INFO, "Alpha channel initialized to %d every frame", alpha_value);
    else
        veejay_msg(VEEJAY_MSG_INFO, "Alpha channel clear disabled; previous alpha values are preserved");
}
