/* 
 * Linux VeeJay
 *
 * Copyright(C)2002-2016 Niels Elburg <nwelburg@gmail.com>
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
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307 , USA.
 *
 *
 * 05/03/2003: Added XML code from Jeff Carpenter ( jrc@dshome.net )
 * 05/03/2003: Included more sample properties in Jeff's code 
 *         Create is used to write the Sample to XML, Parse is used to load from XML
 
*/


#include <config.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <string.h>
#include <limits.h>

#include <veejaycore/defs.h>
#include <veejaycore/vims.h>
#include <libsample/sampleadm.h>
#include <veejaycore/vj-msg.h>
#include <libvje/vje.h>
#include <libvje/libvje.h>
#include <libsubsample/subsample.h>
#include <libsamplerec/samplerecord.h>
#include <libveejay/vj-lib.h>
#include <veejaycore/vjmem.h>
#include <veejaycore/vevo.h>
#include <veejaycore/libvevo.h>
#include <libveejay/vjkf.h>
#include <libveejay/vj-font.h>
#include <assert.h>
#include <libel/elcache.h>
#include <libveejay/vj-misc.h>
#include <libstream/vj-tag.h>
#include <libvjxml/vj-xml.h>
#include <veejaycore/atomic.h>
#include <libxml/xmlsave.h>
#include <libxml/parser.h>

#include <libveejay/vj-macro.h>
#include <libveejay/vj-audio-peaks.h>
#include <libvje/internal.h>

#include <sys/inotify.h>
#include <pthread.h>
#include <time.h>

#define FOURCC(a,b,c,d) ( (d<<24) | ((c&0xff)<<16) | ((b&0xff)<<8) | (a&0xff) )

#define FOURCC_RIFF     FOURCC ('R', 'I', 'F', 'F')
#define FOURCC_WAVE     FOURCC ('W', 'A', 'V', 'E')
#define FOURCC_FMT      FOURCC ('f', 'm', 't', ' ')
#define FOURCC_DATA     FOURCC ('d', 'a', 't', 'a')

static int recount_hash = 1;
static unsigned int sample_count = 0;
static int this_sample_id = 0;  /* next available sample id */
static int next_avail_num = 0;  /* available sample id */
static int initialized = 0; /* whether we are initialized or not */
static hash_t *SampleHash;  /* hash of sample information structs */
static int avail_num[SAMPLE_MAX_SAMPLES];   /* an array of freed sample id's */
static int avail_head = 0;
static int avail_tail = 0;

static void *sample_font_ = NULL;
static int sampleadm_state = SAMPLE_PEEK;   /* default state */
static void *sample_cache[SAMPLE_MAX_SAMPLES];
static editlist *plain_editlist=NULL; 
static veejay_t *veejay_info = NULL;

extern void tagParseStreamFX(char *file, xmlDocPtr doc, xmlNodePtr cur, void *font, void *vp, SampleLoadMode load_mode);
extern void   tag_writeStream( char *file, int n, xmlNodePtr node, void *font, void *vp );
#ifdef HAVE_JACK
extern int veejay_audio_sync_wav_profile_set(veejay_t *info, int profile, const char *path, int loop);
extern int veejay_audio_sync_wav_profile_clear(veejay_t *info, int profile);
extern int veejay_audio_sync_wav_profile_get(veejay_t *info, int profile, int *loop, char *path, size_t path_len);
#endif
extern int vj_tag_highest_valid_id();
extern int sample_stop_encoder(int s1);
static void sample_del_internal_ex(sample_info *si, int skip_edl_close, int recycle_id);
static void sample_del_internal(sample_info *si, int skip_edl_close);
static void sample_normalize_marker_info(sample_info *sample);
#ifdef HAVE_XML2
void sample_watch_stop(void);
#endif

static inline int sample_clamp_audio_volume(int volume)
{
    if(volume < 0)
        return 0;
    if(volume > 100)
        return 100;
    return volume;
}

unsigned int sample_size(void)
{
    if(recount_hash) {
        sample_count = (unsigned int) hash_count( SampleHash );
        recount_hash = 0;
    }
    return sample_count;
}

int sample_highest(void)
{
    return this_sample_id;
}

int sample_highest_valid_id(void)
{
    int id = this_sample_id;
    while( !sample_exists( id ) ) { // returns first found
        id --;
        if( id < 1 )
            break;
    }

    return id;
}


int sample_verify(void) {
   return hash_verify( SampleHash );
}

static inline void *sample_key(int id)
{
    return (void *)(uintptr_t) id;
}

static hash_val_t int_hash(const void *key)
{
    return (hash_val_t)(uintptr_t) key;
}

static int int_compare(const void *key1, const void *key2)
{
    uintptr_t a = (uintptr_t) key1;
    uintptr_t b = (uintptr_t) key2;

    if (a < b) return -1;
    if (a > b) return 1;
    return 0;
}

/****************************************************************************************************
 *
 * sample_default_edl_name (int )
 * \param s1 numeric Index of the sample to create the name with
 * \return a chararacter pointer do sample name (caller must free)
 *
 * create a sample edl filename based on sample index.
 *
 ****************************************************************************************************/
static char *sample_default_edl_name(int s1)
{
    char tmp_file[1024];
    snprintf(tmp_file,sizeof(tmp_file), "sample_%05d.edl", s1 );
    return strdup( tmp_file );
}

static void sample_close_edl(int s1, editlist *el)
{
    /* check if another sample has same EDL */
    if( el != NULL ) {
            int end = sample_highest_valid_id();
            int same = 0;
            int i;

            if( el == plain_editlist ) {
                same = 1;
            }

            if( same == 0 ) {
                for (i = 1; i < end; i++) {
                    if (!sample_exists(i) || s1 == i)
                        continue;

                    sample_info *b = sample_get(i);
                    if( b->edit_list == el ) {
                        same = 1;
                        break;
                    }
                }
            }

            if( same == 0 ) {
                vj_el_free(el);
            }
    }
}

/* Evil code for edl saving/restoring */
typedef struct
{
    int fmt;
    int deinterlace;
    int flags;
    int force;
    char norm;
    int width;
    int height;
} sample_setting;

static sample_setting __sample_project_settings;
void    sample_set_project(int fmt, int deinterlace, int flags, int force, char norm, int w, int h )
{
    __sample_project_settings.fmt = fmt;
    __sample_project_settings.deinterlace = deinterlace;
    __sample_project_settings.flags = flags;
    __sample_project_settings.force = force;
    __sample_project_settings.norm = norm;
    __sample_project_settings.width = w;
    __sample_project_settings.height = h;
}

static int sample_effective_range_from_info(sample_info *sample, int *start, int *end)
{
    if (!sample || !start || !end)
        return 0;

    int s = sample->first_frame;
    int e = sample->last_frame;

    if (sample->marker_end > 0 && sample->marker_start >= 0) {
        s = sample->marker_start;
        e = sample->marker_end;
    }

    if (s < sample->first_frame)
        s = sample->first_frame;

    if (e > sample->last_frame)
        e = sample->last_frame;

    if (s < 0 || e < s)
        return 0;

    *start = s;
    *end = e;
    return 1;
}

static void sample_clamp_resume_info(sample_info *sample)
{
    int start;
    int end;

    if (!sample_effective_range_from_info(sample, &start, &end))
        return;

    if (sample->resume_pos < start)
        sample->resume_pos = start;
    else if (sample->resume_pos > end)
        sample->resume_pos = end;
}

static void sample_normalize_marker_info(sample_info *sample)
{
    if (!sample)
        return;

    if (sample->marker_end <= 0)
        return;

    int first = sample->first_frame;
    int last  = sample->last_frame;

    if (first < 0)
        first = 0;

    if (last < first) {
        sample->marker_start = 0;
        sample->marker_end = 0;
        return;
    }

    int s = sample->marker_start;
    int e = sample->marker_end;

    if (s < first)
        s = first;
    else if (s > last)
        s = last;

    if (e < first)
        e = first;
    else if (e > last)
        e = last;

    if (e <= s) {
        if (s < last) {
            e = s + 1;
        }
        else if (last > first) {
            s = last - 1;
            e = last;
        }
        else {
            s = first;
            e = last;
        }
    }

    sample->marker_start = s;
    sample->marker_end = e;
}

void    *sample_get_dict( int sample_id )
{
#ifdef HAVE_FREETYPE
    sample_info *si = sample_get(sample_id);
    if(si)
        return si->dict;
#endif
    return NULL;
}

int sample_init(int len, void *font, editlist *pedl, void *info)
{
    if (!initialized) {
        veejay_memset(avail_num, 0, sizeof(avail_num));    
        this_sample_id = 1; /* do not start with zero */
        SampleHash = hash_create(HASHCOUNT_T_MAX, int_compare, int_hash);
        if(!SampleHash) {
            return 0;
        }
        initialized = 1;
        veejay_memset( &__sample_project_settings,0,sizeof(sample_setting));
    }

    sample_font_ = font;
    plain_editlist = pedl;
	veejay_info = (veejay_t*)info;
    return 1;
}

void    sample_free(void *edl)
{
    if(!SampleHash)
        return;

#ifdef HAVE_XML2
    sample_watch_stop();
#endif

    sample_del_all(edl);

    hash_destroy( SampleHash );

    SampleHash = NULL;
}

int sample_set_state(int new_state)
{
    if (new_state == SAMPLE_LOAD || new_state == SAMPLE_RUN || new_state == SAMPLE_PEEK) {
        sampleadm_state = new_state;
    }
    return sampleadm_state;
}

int sample_get_state(void)
{
    return sampleadm_state;
}


/*
 * Next free sample id, 1..SAMPLE_MAX_SAMPLES-1, or -1 when every id is taken.
 * Ids freed by deleted samples are reused first.  Samples loaded from a
 * sample list keep their saved ids, so an id is skipped when it is in use.
 */
static int _new_id(void)
{
    while (avail_head != avail_tail)
    {
        int id = avail_num[avail_head++];

        if (avail_head >= SAMPLE_MAX_SAMPLES)
            avail_head = 0;

        if (id > 0 && id < SAMPLE_MAX_SAMPLES && !sample_exists(id))
            return id;
    }

    if (this_sample_id < 1)
        this_sample_id = 1;

    while (this_sample_id < SAMPLE_MAX_SAMPLES && sample_exists(this_sample_id))
        this_sample_id++;

    if (this_sample_id >= SAMPLE_MAX_SAMPLES) {
        veejay_msg(VEEJAY_MSG_ERROR, "Maximum number of samples (%d) reached", SAMPLE_MAX_SAMPLES - 1);
        return -1;
    }

    return this_sample_id++;
}

/****************************************************************************************************
 *
 * sample_skeleton_new(long , long)
 * \param startFrame TODO
 * \param endFrame
 *
 * create a new sample, give start and end of new sample. returns sample info block.
 *
 ****************************************************************************************************/
sample_info *sample_skeleton_new(long startFrame, long endFrame)
{
   sample_info *si;
   int i;

   if (!initialized) {
        return NULL;
   }

   if(startFrame < 0) startFrame = 0;

   if(endFrame <= startFrame )
   {
    veejay_msg(VEEJAY_MSG_ERROR,"End frame %ld must be greater than start frame %ld", endFrame, startFrame);
    return NULL;
    }

   si = (sample_info *) vj_calloc(sizeof(sample_info));
    if (!si) {
        return NULL;
    }

    sample_eff_chain *sec = (sample_eff_chain*) vj_calloc(sizeof(sample_eff_chain) * SAMPLE_MAX_EFFECTS );
    if(!sec) {
        free(si);
        return NULL;
    }

    si->sample_id = _new_id();
    if (si->sample_id < 0) {
        free(sec);
        free(si);
        return NULL;
    }
    snprintf(si->descr,SAMPLE_MAX_DESCR_LEN, "Sample %4d", si->sample_id);
    si->first_frame = startFrame;
    si->last_frame = endFrame;
    si->edit_list = NULL;   // clone later
    si->soft_edl = 1;
    si->speed = 1;
    si->resume_pos = (si->speed < 0) ? endFrame : startFrame;
    
    si->looptype = 1; // normal looping
    si->audio_volume = 100;
    si->audio_sync_source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    si->audio_sync_profile = SAMPLE_AUDIO_SYNC_OFF;
    si->audio_sync_mode = SAMPLE_AUDIO_SYNC_OFF;
    si->audio_sync_video_anchor = startFrame;
    si->audio_sync_wav_anchor_ms = 0;
    si->audio_sync_lock_delta_frames = 0;
    si->audio_sync_lock_confidence = 0;
    si->marker_start = 0;
    si->effect_toggle = 1;
    si->fade_method = 0;
    si->fade_alpha = 0;
    si->fade_entry = -1;
    si->fade_kf = NULL;
    si->fade_kf_status = 0;
    si->fade_kf_type = 0;
    si->fade_kf_audio_mode = VJ_CHAIN_FADE_AUDIO_OFF;
    si->fade_kf_audio_source = VJ_CHAIN_FADE_AUDIO_LEVEL;
    si->fade_kf_audio_amount = 0;
    si->subrender = 1;
    si->transition_length = 25;
    si->loop_stat_stop = 1;
    vj_fx_transport_init(&si->fx_transport);
    si->edit_list_file = sample_default_edl_name(si->sample_id);
    si->main_fx = sec;

    /* the effect chain is initially empty ! */
    for (i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
        si->effect_chain[i] = &sec[i];
        if (si->effect_chain[i] == NULL) {
            veejay_msg(VEEJAY_MSG_ERROR, "Error allocating entry %d in Effect Chain for new sample",i);
            return NULL;
        }
        si->effect_chain[i]->effect_id = -1;
        si->effect_chain[i]->beat_flag = 0;
        si->effect_chain[i]->beat_param_mask = SAMPLE_BEAT_PARAM_MASK_ALL;
        si->effect_chain[i]->volume = 50;
        si->effect_chain[i]->audio_opacity = 0.5f;
	    si->effect_chain[i]->speed = INT_MAX;
        si->effect_chain[i]->is_rendering = 1;
        si->effect_chain[i]->channel = ( sample_highest_valid_id() <= 0 ? si->sample_id : sample_highest_valid_id());
    }
#ifdef HAVE_FREETYPE
    si->dict = vpn( VEVO_ANONYMOUS_PORT );
#endif

    sample_cache[ si->sample_id ] = (void*) si;

	si->macro = vj_macro_new();

    recount_hash = 1;

    return si;
}

int sample_store(sample_info *skel, int skip_edl_close)
{
    if (!skel)
        return -1;

    if (skel->sample_id < 1 || skel->sample_id >= SAMPLE_MAX_SAMPLES) {
        veejay_msg(VEEJAY_MSG_ERROR, "Sample id %d is out of range 1..%d", skel->sample_id, SAMPLE_MAX_SAMPLES - 1);
        return -1;
    }

    sample_clamp_resume_info(skel);

    hnode_t *node = hash_lookup(SampleHash, sample_key(skel->sample_id));
    if (node) {
        sample_info *target = hnode_get(node);
        if (target) {
            sample_del_internal_ex(target, skip_edl_close, 0);
        }
        hnode_put(node, skel);
    } else {
        node = hnode_create(skel);
        if (!node)
            return -1;
        hash_insert(SampleHash, node, sample_key(skel->sample_id));
    }

    sample_cache[skel->sample_id] = skel;

    /* new ids continue after the highest stored id */
    if (skel->sample_id >= this_sample_id)
        this_sample_id = skel->sample_id + 1;

    return 0;
}

void    sample_new_simple( void *el, long start, long end )
{
    sample_info *sample = sample_skeleton_new(start,end);
    if(sample) {
        sample->edit_list = el;
        sample->soft_edl = 1;
        sample_store(sample,0);
    }
}

sample_info *sample_get(int sample_id)
{
    if (sample_id < 0 || sample_id >= SAMPLE_MAX_SAMPLES)
        return NULL;

    sample_info *si = sample_cache[sample_id];

    if (si) {
        if (si->sample_id != sample_id) {
            sample_cache[sample_id] = NULL;
            si = NULL;
        }
    }

    if (!si) {
        hnode_t *node = hash_lookup(SampleHash, sample_key(sample_id));
        if (node) {
            si = hnode_get(node);
            sample_cache[sample_id] = si;
        }
    }

    return si;
}

int sample_exists(int sample_id) {
    
    hnode_t *sample_node;
    if (!sample_id) return 0;

    sample_node = hash_lookup(SampleHash,sample_key(sample_id));
    if (!sample_node) {
        return 0;
    }
    
    if(!sample_get(sample_id)) return 0;
    return 1;
}


int sample_set_audio_sync_profile(int sample_id, int source, int profile, int mode, long video_anchor, long wav_anchor_ms)
{
    sample_info *sample = sample_get(sample_id);
    if(!sample)
        return 0;

    if(source < SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL || source > SAMPLE_AUDIO_SYNC_SOURCE_SILENCE)
        source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;

    if(profile < 0)
        profile = 0;
    if(profile > SAMPLE_AUDIO_SYNC_PROFILE_MAX)
        profile = SAMPLE_AUDIO_SYNC_PROFILE_MAX;

    if(mode < SAMPLE_AUDIO_SYNC_OFF || mode > SAMPLE_AUDIO_SYNC_MODE_MAX)
        mode = SAMPLE_AUDIO_SYNC_OFF;

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL) {
        profile = 0;
        wav_anchor_ms = 0;
        if(mode != SAMPLE_AUDIO_SYNC_OFF)
            mode = SAMPLE_AUDIO_SYNC_QUEUE;
    } else if(source == SAMPLE_AUDIO_SYNC_SOURCE_WAV) {
        if(profile == 0)
            mode = SAMPLE_AUDIO_SYNC_OFF;
        else if(mode == SAMPLE_AUDIO_SYNC_OFF)
            mode = SAMPLE_AUDIO_SYNC_QUEUE;
    } else if(source == SAMPLE_AUDIO_SYNC_SOURCE_JACK) {
        profile = 0;
        if(mode == SAMPLE_AUDIO_SYNC_OFF)
            mode = SAMPLE_AUDIO_SYNC_QUEUE;
    } else if(source == SAMPLE_AUDIO_SYNC_SOURCE_SILENCE) {
        profile = 0;
        wav_anchor_ms = 0;
        if(mode == SAMPLE_AUDIO_SYNC_OFF)
            mode = SAMPLE_AUDIO_SYNC_QUEUE;
    }

    if(wav_anchor_ms < 0)
        wav_anchor_ms = 0;

    sample->audio_sync_source = source;
    sample->audio_sync_profile = profile;
    sample->audio_sync_mode = mode;
    sample->audio_sync_video_anchor = video_anchor;
    sample->audio_sync_wav_anchor_ms = wav_anchor_ms;

    if(source == SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL ||
       source == SAMPLE_AUDIO_SYNC_SOURCE_SILENCE ||
       mode == SAMPLE_AUDIO_SYNC_OFF) {
        sample->audio_sync_lock_delta_frames = 0;
        sample->audio_sync_lock_confidence = 0;
    }

    return 1;
}

int sample_get_audio_sync_profile(int sample_id,
                                  int *source,
                                  int *profile,
                                  int *mode,
                                  long *video_anchor,
                                  long *wav_anchor_ms,
                                  int *lock_delta_frames,
                                  int *lock_confidence)
{
    sample_info *sample = sample_get(sample_id);
    if(!sample)
        return 0;

    if(source)
        *source = sample->audio_sync_source;
    if(profile)
        *profile = sample->audio_sync_profile;
    if(mode)
        *mode = sample->audio_sync_mode;
    if(video_anchor)
        *video_anchor = sample->audio_sync_video_anchor;
    if(wav_anchor_ms)
        *wav_anchor_ms = sample->audio_sync_wav_anchor_ms;
    if(lock_delta_frames)
        *lock_delta_frames = sample->audio_sync_lock_delta_frames;
    if(lock_confidence)
        *lock_confidence = sample->audio_sync_lock_confidence;

    return 1;
}

int sample_clear_audio_sync_profile(int sample_id)
{
    sample_info *sample = sample_get(sample_id);
    if(!sample)
        return 0;

    sample->audio_sync_source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
    sample->audio_sync_profile = SAMPLE_AUDIO_SYNC_OFF;
    sample->audio_sync_mode = SAMPLE_AUDIO_SYNC_OFF;
    sample->audio_sync_video_anchor = 0;
    sample->audio_sync_wav_anchor_ms = 0;
    sample->audio_sync_lock_delta_frames = 0;
    sample->audio_sync_lock_confidence = 0;

    return 1;
}

int sample_set_audio_sync_lock(int sample_id, int delta_frames, int confidence)
{
    sample_info *sample = sample_get(sample_id);
    if(!sample)
        return 0;

    if(confidence < 0)
        confidence = 0;
    else if(confidence > 100)
        confidence = 100;

    sample->audio_sync_lock_delta_frames = delta_frames;
    sample->audio_sync_lock_confidence = confidence;
    return 1;
}

static int sample_copy_keyframes(sample_info *source, int destination_id)
{
    if(!source)
        return 0;

    for(int entry = 0; entry < SAMPLE_MAX_EFFECTS; entry++) {
        sample_eff_chain *effect = source->effect_chain[entry];
        if(!effect || !effect->kf)
            continue;

        int num_parameters = SAMPLE_MAX_PARAMETERS;
        if(vje_is_valid(effect->effect_id)) {
            num_parameters = vje_get_num_params(effect->effect_id);
            if(num_parameters > SAMPLE_MAX_PARAMETERS)
                num_parameters = SAMPLE_MAX_PARAMETERS;
        }

        for(int parameter = 0; parameter < num_parameters; parameter++) {
            int len = 0;
            unsigned char *data = keyframe_pack(effect->kf, parameter, entry, &len);
            if(!data || len <= 0) {
                if(data) free(data);
                continue;
            }

            int unpacked_entry = entry;
            int result = keyframe_unpack(data, len, &unpacked_entry, destination_id, 1);
            free(data);

            if(result < 0)
                return 0;
        }
    }

    if(source->fade_kf) {
        int len = 0;
        unsigned char *data = keyframe_pack(source->fade_kf,
                                            VJ_KF_PARAM_CHAIN_OPACITY,
                                            VJ_KF_ENTRY_CHAIN_FADE,
                                            &len);
        if(data && len > 0) {
            int unpacked_entry = VJ_KF_ENTRY_CHAIN_FADE;
            int result = keyframe_unpack(data, len, &unpacked_entry, destination_id, 1);
            free(data);
            if(result < 0)
                return 0;
        }
        else if(data) {
            free(data);
        }
    }

    return 1;
}

#if defined(HAVE_XML2) && defined(HAVE_FREETYPE)
static void sample_copy_subtitles(void *destination, void *source)
{
    if(!sample_font_ || !destination || !source)
        return;

    xmlDocPtr doc = xmlNewDoc((const xmlChar*) "1.0");
    if(!doc)
        return;

    xmlNodePtr root = xmlNewNode(NULL, (const xmlChar*) "sample");
    if(!root) {
        xmlFreeDoc(doc);
        return;
    }

    xmlDocSetRootElement(doc, root);

    void *current = vj_font_get_dict(sample_font_);
    vj_font_set_dict(sample_font_, source);
    vj_font_xml_pack(root, sample_font_);
    vj_font_set_dict(sample_font_, destination);

    xmlNodePtr node = root->xmlChildrenNode;
    while(node) {
        if(!xmlStrcmp(node->name, (const xmlChar*) "SUBTITLES")) {
            vj_font_xml_unpack(doc, node->xmlChildrenNode, sample_font_);
            break;
        }
        node = node->next;
    }

    vj_font_set_dict(sample_font_, current);
    xmlFreeDoc(doc);
}
#endif

#ifdef HAVE_XML2
static void sample_copy_macro(void *destination, void *source)
{
    if(!destination || !source)
        return;

    xmlDocPtr doc = xmlNewDoc((const xmlChar*) "1.0");
    if(!doc)
        return;

    xmlNodePtr root = xmlNewNode(NULL, (const xmlChar*) "macro");
    if(!root) {
        xmlFreeDoc(doc);
        return;
    }

    xmlDocSetRootElement(doc, root);
    vj_macro_store(source, root);
    vj_macro_load(destination, doc, root->xmlChildrenNode);
    xmlFreeDoc(doc);
}
#endif

int sample_copy(int sample_id)
{
    if(!sample_exists(sample_id))
        return 0;

    sample_info *org = sample_get(sample_id);
    if(!org)
        return 0;

    sample_info *copy = sample_skeleton_new(org->first_frame, org->last_frame);
    if(!copy)
        return 0;

    int new_id = copy->sample_id;
    sample_eff_chain *new_main_fx = copy->main_fx;
    char *new_edit_list_file = copy->edit_list_file;
    void *new_dict = copy->dict;
    void *new_macro = copy->macro;

    veejay_memcpy(copy, org, sizeof(sample_info));

    copy->sample_id = new_id;
    copy->main_fx = new_main_fx;
    copy->edit_list_file = new_edit_list_file;
    copy->dict = new_dict;
    copy->macro = new_macro;
    copy->edit_list = NULL;
    copy->fade_kf = NULL;
    copy->kf = NULL;

    copy->encoder_active = 0;
    copy->encoder_destination = NULL;
    copy->encoder = NULL;
    copy->encoder_file = NULL;
    copy->encoder_frames_to_record = 0;
    copy->encoder_frames_recorded = 0;
    copy->encoder_total_frames_recorded = 0;

    snprintf(copy->descr, SAMPLE_MAX_DESCR_LEN, "Sample %4d", copy->sample_id);

    for(int i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
        copy->effect_chain[i] = &new_main_fx[i];
        veejay_memcpy(copy->effect_chain[i], org->effect_chain[i], sizeof(sample_eff_chain));
        copy->effect_chain[i]->vje_instance = NULL;
        copy->effect_chain[i]->fx_instance = NULL;
        copy->effect_chain[i]->kf = NULL;
    }

    if(org->edit_list) {
        copy->edit_list = vj_el_clone(org->edit_list);
        if(!copy->edit_list) {
            sample_del_internal(copy, 0);
            return 0;
        }
        copy->soft_edl = 0;
    }

#ifdef HAVE_XML2
    sample_copy_macro(copy->macro, org->macro);
#endif
#if defined(HAVE_XML2) && defined(HAVE_FREETYPE)
    sample_copy_subtitles(copy->dict, org->dict);
#endif

    if(sample_store(copy, 0) != 0) {
        sample_del_internal(copy, 0);
        return 0;
    }

    if(!sample_copy_keyframes(org, copy->sample_id)) {
        sample_del(copy->sample_id);
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to copy keyframes for sample %d", sample_id);
        return 0;
    }

    recount_hash = 1;
    return copy->sample_id;
}

/****************************************************************************************************
 *
 * sample_get_startFrame(int sample_id)
 *
 * returns first frame of sample.
 *
 ****************************************************************************************************/
int sample_get_longest(int sample_id)
{
    sample_info *si = sample_get(sample_id);
    if(si)
    {
        int len;
        if( si->marker_start == 0 && si->marker_end == 0 ) {
           len =  (si->last_frame - si->first_frame );
        }
        else {
            len = (si->marker_end - si->marker_start );
        }
        int c = 0;
        int tmp = 0;
        int t=0;
        int _id=0;
        int speed = abs(si->speed);

        if( speed == 0 ) {
            veejay_msg(VEEJAY_MSG_WARNING,
                 "Starting paused sample %d at normal speed from position %d",
                    sample_id, si->resume_pos);
            speed = 1;
        }
        int duration = len / speed; //how many frames are played of this sample

        if( si->looptype == 2) duration *= 2; // pingpong loop duration     

        if( sample_get_framedup(sample_id) > 0 )
            duration *= sample_get_framedup(sample_id);

        for(c=0; c < SAMPLE_MAX_EFFECTS; c++)
        {
            _id = sample_get_chain_channel(sample_id,c);
            t   = sample_get_chain_source(sample_id,c);
    
            if(t==0 && sample_exists(_id))
            {
                tmp = sample_get_endFrame( _id) - sample_get_startFrame(_id);
                if(tmp>0)
                {
					int mix_speed = sample_get_speed(_id);
					if(mix_speed != 0) {
						tmp = tmp / mix_speed;
					}
					if(tmp < 0) tmp *= -1;
					if(sample_get_looptype(_id)==2) tmp *= 2; //pingpong loop underlying sample
                }
                if(tmp > duration) duration = tmp; //which one is longer ...    
                }
        }
        veejay_msg(VEEJAY_MSG_DEBUG, "Length of sample in video frames: %ld (slow=%d, loop=%d, speed=%d)",duration,
            sample_get_framedup(sample_id), si->looptype, si->speed );
        

        return duration;
    }
    return 0;
}

int sample_get_startFrame(int sample_id)
{
    sample_info *si = sample_get(sample_id);
    if (!si)
        return -1;

    int start;
    int end;

    if (!sample_effective_range_from_info(si, &start, &end))
        return -1;

    return start;
}

int sample_has_cali_fx(int sample_id)
{
    sample_info *si = sample_get(sample_id);
    if(si == NULL)
        return -1;
    int i;
    for( i =0;i < SAMPLE_MAX_EFFECTS; i ++ ) {
        if(si->effect_chain[i]->effect_id == VJ_IMAGE_EFFECT_CALI)
            return i;
    }
    return -1;
}

void    sample_cali_prepare( int sample_id, int slot, int chan )
{
    vj_tag  *tag    = vj_tag_get( chan );
    if( tag == NULL || tag->source_type != VJ_TAG_TYPE_CALI )
        return;

    vj_tag_cali_prepare_now( tag );
    veejay_msg(VEEJAY_MSG_DEBUG, "Prepared calibration data");
}


int sample_get_el_position( int sample_id, int *start, int *end )
{
    sample_info *si = sample_get(sample_id);
    if(si)
    {
        *start = si->first_frame;
        *end   = si->last_frame;
        return 1;
    }
    return -1;
}




int sample_get_long_info(int sample_id, int *start, int *end, int *loop, int *speed, int *cur_sfd, int *max_sfd) {
    sample_info *si = sample_get(sample_id);
    if(si) {
        if(si->marker_start >= 0 && si->marker_end > 0) {
        *start = si->marker_start;
        *end = si->marker_end;
        } 
        else {
        *start = si->first_frame;
        *end = si->last_frame;
        }
        *speed = si->speed;
        *loop = si->looptype;
        *cur_sfd = si->dups;
        *max_sfd = si->dup;
        return 0;
    }
    
    return -1;
}



int sample_get_short_info(int sample_id, int *start, int *end, int *loop, int *speed) {
    sample_info *si = sample_get(sample_id);
    if(si) {
    if(si->marker_start >= 0 && si->marker_end > 0) {
       *start = si->marker_start;
       *end = si->marker_end;
    } 
    else {
       *start = si->first_frame;
       *end = si->last_frame;
    }
    *speed = si->speed;
    *loop = si->looptype;
    return 0;
    }
    
    return -1;
}

int sample_entry_is_rendering(int s1, int position) {
    sample_info *sample;
    sample = sample_get(s1);
    if (!sample)
        return -1;
    if (position >= SAMPLE_MAX_EFFECTS || position < 0)
        return -1;
    return sample->effect_chain[position]->is_rendering;
}

int sample_entry_set_is_rendering(int s1, int position, int value) {
    sample_info *si = sample_get(s1);
    if (!si)
        return -1;
    if( position >= SAMPLE_MAX_EFFECTS || position < 0) return -1;

    si->effect_chain[position]->is_rendering = value;
    return 1;
}

int sample_set_manual_fader( int s1, int value)
{
  sample_info *si = sample_get(s1);
  if(!si) return -1;
  si->fader_active = SAMPLE_FADER_MANUAL;
  si->fader_val = (float) value;
  si->fader_inc = 0.0;
  if(si->effect_toggle == 0) 
      si->effect_toggle = 1;

  return 1;
}

int sample_set_fader_active( int s1, int nframes, int direction ) {
  sample_info *si = sample_get(s1);
  if(!si) return -1;
  if(nframes <= 0) return -1;
  si->fader_active = SAMPLE_FADER_LINEAR;

  if(direction<0)
    si->fader_val = 255.0f;
  else
    si->fader_val = 0.0f;

  si->fader_inc = (float) (255.0f / (float) nframes);
  si->fader_direction = direction;
  si->fader_inc *= si->fader_direction;
  /* inconsistency check */
  if(si->effect_toggle == 0)
  {
    si->effect_toggle = 1;
  }
  return 1;
}
int sample_get_fade_alpha(int s1)
{
    sample_info *si = sample_get(s1);
    if(!si) return -1;
    return si->fade_alpha;
}

int sample_get_fade_entry(int s1)
{
    sample_info *si = sample_get(s1);
    if(!si) return -1;
    return si->fade_entry;
}

void sample_set_fade_entry(int s1, int entry)
{
    sample_info *si = sample_get(s1);
    if(!si) return;
    si->fade_entry = entry;
}

void sample_set_fade_method(int s1, int method)
{
    sample_info *si = sample_get(s1);
    if(!si) return;
    si->fade_method = method;
}
void sample_set_fade_alpha(int s1, int alpha)
{
    sample_info *si = sample_get(s1);
    if(!si) return;
    si->fade_alpha = alpha;
}

int sample_reset_fader(int s1) {
  sample_info *si = sample_get(s1);
  if(!si) return -1;
  si->fader_active = SAMPLE_FADER_OFF;
  si->fader_inc = 0;
  return 1;
}

int sample_get_fader_active(int s1) {
    sample_info *si = sample_get(s1);
    if(!si) return -1;
    return (si->fader_active);
}

int sample_get_fade_method(int s1) {
    sample_info *si = sample_get(s1);
    if(!si) return -1;
    return si->fade_method;
}

float sample_get_fader_val(int s1) {
  sample_info *si = sample_get(s1);
  if(!si) return -1;
  return si->fader_val;
}

float sample_get_fader_inc(int s1) {
  sample_info *si = sample_get(s1);
  if(!si) return -1;
  return (si->fader_inc);
}

int sample_get_fader_direction(int s1) {
  sample_info *si = sample_get(s1);
  if(!si) return -1;
  if(si->fader_active == SAMPLE_FADER_OFF)
      return 0; // no direction
  return si->fader_direction;
}

int sample_set_fader_val(int s1, float val) {
  sample_info *si = sample_get(s1);
  if(!si) return -1;
  si->fader_val = val;
  return 1;
}

int sample_apply_fader_inc(int s1) {
    sample_info *si = sample_get(s1);
    if(!si) return -1;
    si->fader_val += si->fader_inc;
    if(si->fader_val > 255.0f ) si->fader_val = 255.0f;
    if(si->fader_val < 0.0f ) si->fader_val = 0.0f;
    return (int) si->fader_val;
}

int sample_set_fader_inc(int s1, float inc) {
  sample_info *si = sample_get(s1);
  if(!si) return -1;
  si->fader_inc = inc;
  return 1;
}

static int sample_chain_fade_clamp255(int v)
{
    if(v < 0) return 0;
    if(v > 255) return 255;
    return v;
}

void *sample_chain_fade_alloc_kf(int s1)
{
    sample_info *si = sample_get(s1);
    if(!si) return NULL;
    if(!si->fade_kf)
        si->fade_kf = vpn(VEVO_ANONYMOUS_PORT);
    return si->fade_kf;
}

void *sample_get_chain_fade_kf_port(int s1)
{
    sample_info *si = sample_get(s1);
    if(!si) return NULL;
    return si->fade_kf;
}

int sample_chain_fade_set_kf_status(int s1, int status, int type)
{
    sample_info *si = sample_get(s1);
    if(!si) return -1;

    if(status) {
        if(!si->fade_kf)
            si->fade_kf = vpn(VEVO_ANONYMOUS_PORT);
        si->fade_kf_status = 1;
        si->fade_kf_type = type;
        si->fader_active = SAMPLE_FADER_CURVE;
        si->fader_inc = 0.0f;
        if(si->effect_toggle == 0)
            si->effect_toggle = 1;
    } else {
        si->fade_kf_status = 0;
        if(si->fader_active == SAMPLE_FADER_CURVE)
            si->fader_active = SAMPLE_FADER_OFF;
    }

    return 1;
}

int sample_chain_fade_get_kf_status(int s1, int *type)
{
    sample_info *si = sample_get(s1);
    if(!si) return 0;
    if(type) *type = si->fade_kf_type;
    return si->fade_kf_status;
}

int sample_chain_fade_clear_kf(int s1)
{
    sample_info *si = sample_get(s1);
    if(!si) return -1;
    if(si->fade_kf) {
        vpf(si->fade_kf);
        si->fade_kf = NULL;
    }
    si->fade_kf_status = 0;
    si->fade_kf_type = 0;
    if(si->fader_active == SAMPLE_FADER_CURVE)
        si->fader_active = SAMPLE_FADER_OFF;
    return 1;
}

int sample_chain_fade_get_value(int s1, long long n_frame, int *value)
{
    int tmp = 0;
    sample_info *si = sample_get(s1);
    if(!si || !value || !si->fade_kf || !si->fade_kf_status)
        return 0;
    if(!get_keyframe_value(si->fade_kf, n_frame, VJ_KF_PARAM_CHAIN_OPACITY, &tmp))
        return 0;
    *value = sample_chain_fade_clamp255(tmp);
    return 1;
}

unsigned char *sample_chain_fade_get_kfs(int s1, int *len)
{
    sample_info *si = sample_get(s1);
    if(!si || !si->fade_kf)
        return NULL;
    return keyframe_pack(si->fade_kf, VJ_KF_PARAM_CHAIN_OPACITY, VJ_KF_ENTRY_CHAIN_FADE, len);
}

int sample_chain_fade_audio(int s1, int mode, int source, int amount)
{
    sample_info *si = sample_get(s1);
    if(!si) return -1;

    if(mode < VJ_CHAIN_FADE_AUDIO_OFF || mode > VJ_CHAIN_FADE_AUDIO_GATE)
        mode = VJ_CHAIN_FADE_AUDIO_OFF;
    if(source < VJ_CHAIN_FADE_AUDIO_LEVEL || source > VJ_CHAIN_FADE_AUDIO_GATE_SRC)
        source = VJ_CHAIN_FADE_AUDIO_LEVEL;
    amount = sample_chain_fade_clamp255(amount);

    si->fade_kf_audio_mode = mode;
    si->fade_kf_audio_source = source;
    si->fade_kf_audio_amount = amount;
    return 1;
}

int sample_chain_fade_audio_get(int s1, int *mode, int *source, int *amount)
{
    sample_info *si = sample_get(s1);
    if(!si) return 0;
    if(mode) *mode = si->fade_kf_audio_mode;
    if(source) *source = si->fade_kf_audio_source;
    if(amount) *amount = si->fade_kf_audio_amount;
    return 1;
}


int sample_get_marker_range(int sample_id, int *start, int *end)
{
    sample_info *si = sample_get(sample_id);
    if (!si)
        return 0;

    sample_normalize_marker_info(si);

    if (si->marker_end <= 0 || si->marker_end <= si->marker_start)
        return 0;

    if (si->marker_start <= si->first_frame && si->marker_end >= si->last_frame)
        return 0;

    if (start)
        *start = si->marker_start;
    if (end)
        *end = si->marker_end;

    return 1;
}

int sample_marker_clear(int sample_id)
{
    sample_info *si = sample_get(sample_id);
    if (!si)
        return -1;

    si->marker_start = 0;
    si->marker_end = 0;

    veejay_msg(VEEJAY_MSG_INFO, "Marker cleared (%d - %d) - (speed=%d)",
        si->marker_start, si->marker_end, si->speed);

    sample_clamp_resume_info(si);

    return 1;
}
int sample_set_marker_start(int sample_id, int marker)
{
    sample_info *si = sample_get(sample_id);
    if (!si)
        return -1;

    if (marker < si->first_frame)
        marker = si->first_frame;
    else if (marker > si->last_frame)
        marker = si->last_frame;

    si->marker_start = marker;

    sample_normalize_marker_info(si);
    sample_clamp_resume_info(si);

    return 1;
}
int sample_set_marker(int sample_id, int start, int end)
{
    sample_info *si = sample_get(sample_id);
    if (!si)
        return 0;

    if (start < si->first_frame)
        start = si->first_frame;
    else if (start > si->last_frame)
        start = si->last_frame;

    if (end <= si->first_frame)
        end = si->first_frame + 1;
    else if (end > si->last_frame)
        end = si->last_frame;

    si->marker_start = start;
    si->marker_end = end;

    sample_normalize_marker_info(si);
    sample_clamp_resume_info(si);

    return 1;
}

int sample_set_marker_end(int sample_id, int marker)
{
    sample_info *si = sample_get(sample_id);
    if (!si)
        return -1;

    if (marker <= si->first_frame)
        marker = si->first_frame + 1;
    else if (marker > si->last_frame)
        marker = si->last_frame;

    si->marker_end = marker;

    sample_normalize_marker_info(si);
    sample_clamp_resume_info(si);

    return 1;
}

int sample_set_description(int sample_id, char *description)
{
    sample_info *si = sample_get(sample_id);
    if (!si)
        return -1;
    if (!description || strlen(description) <= 0) {
        snprintf(si->descr, SAMPLE_MAX_DESCR_LEN, "Sample%04d", si->sample_id );
        
    } else {
        snprintf(si->descr, SAMPLE_MAX_DESCR_LEN, "%s", description);
    }
    return 1;
}

int sample_get_description(int sample_id, char *description)
{
    if (!description)
        return -1;

    description[0] = '\0'; // description is now always valid, regardless of callers ignoring return value

    sample_info *si = sample_get(sample_id);
    if (!si)
        return -1;

    snprintf(description, SAMPLE_MAX_DESCR_LEN, "%s", si->descr);

    return 0;
}

int sample_get_endFrame(int sample_id)
{
    sample_info *si = sample_get(sample_id);
    if (!si)
        return -1;

    int start;
    int end;

    if (!sample_effective_range_from_info(si, &start, &end))
        return -1;

    return end;
}

/****************************************************************************************************
 *
 * sample_del( sample_nr )
 *
 * deletes a sample from the hash. returns -1 on error, 1 on success.
 *
 ****************************************************************************************************/
int sample_verify_delete( int sample_id, int sample_type )
{
    int i,j;
    int n = sample_highest();

    for( i = 1; i <= n; i ++ )
    {
        sample_info *s = sample_get(i);
        
        if(s)
        {
            for( j = 0 ; j < SAMPLE_MAX_EFFECTS; j ++ )
            {
                if(s->effect_chain[j]->channel == sample_id &&
                   s->effect_chain[j]->source_type == sample_type )
                {
                    s->effect_chain[j]->channel = i;
                    s->effect_chain[j]->source_type = 0;
                }
            }
        }
    }

    n = vj_tag_highest();
    for( i = 1; i <= n; i ++ )
    {
        vj_tag *s = vj_tag_get(i);
        if(s)
        {
            for( j = 0 ; j < SAMPLE_MAX_EFFECTS; j ++ )
            {
                if(s->effect_chain[j]->channel == sample_id &&
                   s->effect_chain[j]->source_type == sample_type )
                {
                    s->effect_chain[j]->channel = i;
                    s->effect_chain[j]->source_type = 1;
                }
            }
        }
    }


    return 1;
}


void sample_sanity_scan(void) {
    
    hscan_t hs;
    hnode_t *node;

    hash_scan_begin(&hs, SampleHash);

    while ((node = hash_scan_next(&hs))) {
        sample_info *sample = (sample_info*) hnode_get(node);
        if(!sample)
            continue;

        for(int i = 0; i < SAMPLE_MAX_EFFECTS; i ++ ) {
            if (!sample->effect_chain[i])
                continue;
            int pm = sample->effect_chain[i]->source_type;
            int using_id = sample->effect_chain[i]->channel;
            
            if( pm == 0 ) {
                if(!sample_exists(using_id)) {
                    sample->effect_chain[i]->channel = sample->sample_id;
                }
            }
            else {
                if(!vj_tag_exists(using_id)) {
                    int any_tag = vj_tag_get_last_tag();
                    if(any_tag == 0) {
                        sample->effect_chain[i]->source_type = 0;
                        sample->effect_chain[i]->channel = sample->sample_id;
                    }
                    else {
                        sample->effect_chain[i]->channel = any_tag;
                    }
                }
            }

        }    
    }
}


int sample_find_refs_and_delete(int source_type, int id) {
    
    hscan_t hs;
    hnode_t *node;

    hash_scan_begin(&hs, SampleHash);

    while ((node = hash_scan_next(&hs))) {
        sample_info *sample = (sample_info*) hnode_get(node);
        if(!sample)
            continue;

        for(int i = 0; i < SAMPLE_MAX_EFFECTS; i ++ ) {
            if (!sample->effect_chain[i])
                continue;
            int pm = sample->effect_chain[i]->source_type;
            int using_id = sample->effect_chain[i]->channel; // FIXME
            if( source_type == pm && using_id == id ) {
                sample->effect_chain[i]->channel = sample->sample_id; // point to self!
            }
        }
    }

    return 1;
}

void sample_move_fx_pointers(sample_eff_chain **target, sample_eff_chain **source)
{
    if (!target || !source)
        return;

    for (int i = 0; i < SAMPLE_MAX_EFFECTS; i++)
    {
        sample_eff_chain *new_e = target[i];
        sample_eff_chain *old_e = source[i];

        if (!new_e)
            continue;

        if (!old_e)
            continue;

        if( new_e->effect_id > 0 ) { //safety guard
            if(!vje_is_valid(new_e->effect_id))
                continue;
        }
        if( old_e->effect_id > 0) {
            if(!vje_is_valid(old_e->effect_id))
                continue;
        }

        if( old_e->effect_id >= 0 && new_e->effect_id <= 0) {
            if(vje_get_extra_frame(old_e->effect_id)) {
                if (old_e->source_type == 1 &&
                    vj_tag_get_active(old_e->channel) &&
                    vj_tag_get_type(old_e->channel) == VJ_TAG_TYPE_NET)
                {
                    vj_tag_disable(old_e->channel);
                }
            }
            vjert_del_fx(old_e,0,i,1);
            continue;
        }

        if (new_e->effect_id == old_e->effect_id && old_e->fx_instance != NULL)
        {
            new_e->fx_instance = old_e->fx_instance;
            old_e->fx_instance = NULL;
            continue;
        }
        else if(old_e->effect_id >= 0 && new_e->effect_id >= 0) {
            if (vje_get_extra_frame(old_e->effect_id) &&
            !vje_get_extra_frame(new_e->effect_id))
            {
                if (old_e->source_type == 1 &&
                    vj_tag_get_active(old_e->channel) &&
                    vj_tag_get_type(old_e->channel) == VJ_TAG_TYPE_NET)
                {
                    vj_tag_disable(old_e->channel);
                }
            }
        }

        if (old_e->fx_instance)
        {
            vjert_del_fx(old_e, 0, i, 1);
            old_e->fx_instance = NULL;
        }

    }
}

static void sample_copy_rec_info(sample_info *si, sample_info *existing) {
    si->encoder_active = existing->encoder_active;
    si->encoder_destination = (existing->encoder_destination == NULL ? NULL : strdup(existing->encoder_destination));
    si->encoder_file = existing->encoder_file;
    si->encoder_format = existing->encoder_format;
    si->encoder_frames_recorded = existing->encoder_frames_recorded;
    si->encoder_frames_to_record = existing->encoder_frames_to_record;
    si->encoder_height = existing->encoder_height;
    si->encoder_width = existing->encoder_width;
    si->encoder_total_frames_recorded = existing->encoder_total_frames_recorded;

    si->sequence_num = existing->sequence_num;

    si->resume_pos = existing->resume_pos;
}

static void sample_del_internal_ex(sample_info *si, int skip_edl_close, int recycle_id)
{
    if (!si)
        return;

    int old_id = si->sample_id;

    vj_audio_peaks_sample_forget(old_id);

    if (!skip_edl_close) {
        sample_chain_free(old_id, 1);

        for (int i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
            if (si->effect_chain[i] && si->effect_chain[i]->kf) {
                vpf(si->effect_chain[i]->kf);
                si->effect_chain[i]->kf = NULL;
            }
        }
    }

    if (si->edit_list_file) {
        free(si->edit_list_file);
        si->edit_list_file = NULL;
    }

#ifdef HAVE_FREETYPE
    if (si->dict) {
        vj_font_dictionary_destroy(sample_font_, si->dict);
        si->dict = NULL;
    }
#endif

    if (!skip_edl_close && si->edit_list) {
        sample_close_edl(old_id, si->edit_list);
        si->edit_list = NULL;
    }

    if (!skip_edl_close && (si->encoder || si->encoder_file)) {
        sample_stop_encoder(old_id);
    }

    if (si->encoder_destination) {
        free(si->encoder_destination);
        si->encoder_destination = NULL;
    }

    if (si->fade_kf) {
        vpf(si->fade_kf);
        si->fade_kf = NULL;
    }

    if (si->main_fx) {
        free(si->main_fx);
        si->main_fx = NULL;
    }

    if (si->macro) {
        vj_macro_free(si->macro);
        si->macro = NULL;
    }

    si->sample_id = 0;

    if (old_id >= 0 && old_id < SAMPLE_MAX_SAMPLES)
        sample_cache[old_id] = NULL;

    if (recycle_id && old_id > 0 && old_id < SAMPLE_MAX_SAMPLES) {
        int next_tail = avail_tail + 1;

        if (next_tail >= SAMPLE_MAX_SAMPLES)
            next_tail = 0;

        if (next_tail != avail_head) {
            avail_num[avail_tail] = old_id;
            avail_tail = next_tail;
        }
    }

    free(si);
}

static void sample_del_internal(sample_info *si, int skip_edl_close)
{
    sample_del_internal_ex(si, skip_edl_close, 1);
}

int sample_del(int sample_id)
{
    sample_info *si = sample_get(sample_id);
    if (!si) return 0;

    vj_tag_find_refs_and_delete(0, sample_id);
    sample_find_refs_and_delete(0, sample_id);

    hnode_t *node = hash_lookup(SampleHash, sample_key(sample_id));
    if (node) {
        hash_delete(SampleHash, node);
        hnode_destroy(node);
    }

    sample_del_internal(si,0);

    recount_hash = 1;

    return 1;
}
void sample_del_all(void *edl)
{
    hscan_t hs;
    hnode_t *node;

    hash_scan_begin(&hs, SampleHash);

    while ((node = hash_scan_next(&hs))) {
        sample_info *si = (sample_info *) hnode_get(node);
        hash_scan_delete(SampleHash, node);

        sample_del_internal_ex(si, 0, 0);

        hnode_destroy(node);
    }

    veejay_memset(avail_num, 0, sizeof(avail_num));
    avail_head = 0;
    avail_tail = 0;
    next_avail_num = 0;
    this_sample_id = 0;

    hash_free_nodes(SampleHash);
    recount_hash = 1;
}
sample_eff_chain **sample_get_effect_chain(int s1)
{
    sample_info *sample = sample_get(s1);
    if(sample == NULL)
        return NULL;
    return sample->effect_chain;
}

/****************************************************************************************************
 *
 * sample_get_effect( sample_nr , position)
 *
 * returns effect in effect_chain on position X , -1 on error.
 *
 ****************************************************************************************************/
int sample_get_effect(int s1, int position)
{
    sample_info *sample = sample_get(s1);
    if(position >= SAMPLE_MAX_EFFECTS || position < 0 ) return -1;
    if(sample) {
        if(sample->effect_chain[position]->e_flag==0) return -1;
        return sample->effect_chain[position]->effect_id;
    }
    return -1;
}

void    *sample_get_plugin( int s1, int position, void *ptr)
{
    sample_info *sample = sample_get(s1);
    if(position >= SAMPLE_MAX_EFFECTS || position < 0 ) return NULL;
    
    if(sample) {

        if( ptr != NULL )
            sample->effect_chain[position]->fx_instance = ptr;
        return sample->effect_chain[position]->fx_instance;
    }

    return NULL;
}

int sample_get_effect_any(int s1, int position) {
    sample_info *sample = sample_get(s1);
    //  if(position >= SAMPLE_MAX_EFFECTS || position < 0 ) return -1;
    if(sample) {
        return sample->effect_chain[position]->effect_id;
    }
    return -1;
}

int sample_get_chain_status(int s1, int position)
{
    sample_info *sample;
    sample = sample_get(s1);
    if (!sample)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    return sample->effect_chain[position]->e_flag;
}
int sample_set_resume_override(int s1, long position)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return -1;

    int start;
    int end;

    if (!sample_effective_range_from_info(sample, &start, &end))
        return -1;

    if (position == -1) {
        if (sample->resume_pos < start || sample->resume_pos > end)
            sample->resume_pos = (sample->speed < 0) ? end : start;

        sample->loop_pp = 0;
    }
    else {
        if (position < start)
            position = start;
        else if (position > end)
            position = end;

        sample->resume_pos = position;
    }

    return 1;
}

int sample_get_remaining_frames(int sample_id)
{
    sample_info *si = sample_get(sample_id);
    if (!si)
        return 1;

    int start;
    int end;

    if (!sample_effective_range_from_info(si, &start, &end))
        return 1;

    int pos = si->resume_pos;

    if (pos < start)
        pos = start;
    else if (pos > end)
        pos = end;

    if (si->speed < 0)
        return (pos - start) + 1;

    return (end - pos) + 1;
}

int sample_set_resume(int s1, long position)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return -1;

    int start;
    int end;

    if (!sample_effective_range_from_info(sample, &start, &end))
        return -1;

    if (position == -1) {
        if (sample->speed < 0) {
            if (sample->resume_pos <= start) {
                sample->speed = sample->speed * -1;
                sample->resume_pos = start;
            }
            else {
                sample->resume_pos = end;
            }
        }
        else {
            if (sample->resume_pos >= end) {
                sample->speed = sample->speed * -1;
                sample->resume_pos = end;
            }
            else {
                sample->resume_pos = start;
            }
        }

        sample->loop_pp = 0;
    }
    else {
        if (position < start)
            position = start;
        else if (position > end)
            position = end;

        sample->resume_pos = position;
    }

    return 1;
}

long    sample_get_resume(int s1)
{
    sample_info *sample = sample_get(s1);
    if(!sample)
        return -1;
 
    return sample->resume_pos;
}

int sample_get_chain_volume(int s1, int position)
{
    sample_info *sample;
    sample = sample_get(s1);
    if (!sample)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    return sample->effect_chain[position]->volume; //FIXME drop or refactor
}

int sample_get_chain_audio(int s1, int position)
{
    sample_info *sample = sample_get(s1);
    if (sample && position >= 0 && position < SAMPLE_MAX_EFFECTS) {
     return sample->effect_chain[position]->a_flag; //FIXME ignored currently
    }
    return -1;
}

/****************************************************************************************************
 *
 * sample_get_looptype
 *
 * returns the type of loop set on the sample. 0 on no loop, 1 on ping pong
 * returns -1  on error.
 *
 ****************************************************************************************************/

int sample_get_looptype(int s1)
{
    sample_info *sample = sample_get(s1);
    if (sample) {
        return sample->looptype;
    }
    return 0;
}

int sample_get_playmode(int s1)
{
   sample_info *sample = sample_get(s1);
   if (sample) {
     return sample->playmode;
   }
   return -1;
}

/********************
 * get depth: 1 means do what is in underlying sample.
 *******************/
int sample_get_depth(int s1)
{
    sample_info *sample = sample_get(s1);
    if (sample)
      return sample->depth;
    return 0;
}

int sample_set_depth(int s1, int n)
{
    sample_info *sample;
    hnode_t *sample_node;

    if (n == 0 || n == 1) {
    sample = sample_get(s1);
    if (!sample)
        return -1;
    if (sample->depth == n)
        return 1;
    sample->depth = n;
    sample_node = hnode_create(sample);
    if (!sample_node) {
        return -1;
    }
    return 1;
    }
    return -1;
}
int sample_set_chain_status(int s1, int position, int status)
{
    sample_info *sample;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    sample = sample_get(s1);
    if (!sample)
        return -1;
    sample->effect_chain[position]->e_flag = status;
    return 1;
}

int sample_get_frame_length(int s1)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return 0;

    int start = 0;
    int end = 0;

    if (!sample_effective_range_from_info(sample, &start, &end))
        return 0;

    int len = 1 + abs(end - start);

    int speed = abs(sample->speed);
    if (speed == 0)
        speed = 1;

    len = len / speed;

    if (sample->dup > 0)
        len *= sample->dup;

    if (sample->looptype == 2)
        len *= 2;

    return len;
}
/****************************************************************************************************
 *
 * sample_get_speed
 *
 * returns the playback speed set on the sample.
 * returns -1  on error.
 *
 ****************************************************************************************************/

int sample_get_speed(int s1)
{
    sample_info *sample = sample_get(s1);
    if (sample)
     return sample->speed;
    return 0;
}

int sample_get_framedup(int s1) {
    sample_info *sample = sample_get(s1);
    if(sample) return sample->dup;
    return 0;
}
int sample_get_framedups(int s1) {
    sample_info *sample = sample_get(s1);
    if(sample) return sample->dups;
    return 0;

}

int sample_get_effect_status(int s1)
{
    sample_info *sample = sample_get(s1);
    if(sample) return sample->effect_toggle;
    return 0;
}

int sample_var( int s1, int *type, int *fader, int *fx, int *rec, int *active, int *method, int *entry, int *alpha )
{
    sample_info *si = sample_get(s1);
    if(!si) return 0;
    *type  = 0;
    *fader = si->fader_active;
    *fx    = si->effect_toggle;
    *rec   = si->encoder_active;
    *active= 1;
    *method = si->fade_method;
    *entry = si->fade_entry;
    *alpha = si->fade_alpha;
    return 1;
}

/****************************************************************************************************
 *
 * sample_get_effect_arg( sample_nr, position, argnr )
 *
 * returns the required argument set on position X in the effect_chain of sample Y.
 * returns -1 on error.
 ****************************************************************************************************/
int sample_get_effect_arg(int s1, int position, int argnr)
{
    sample_info *sample;
    sample = sample_get(s1);
    if (!sample)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    if (argnr < 0 || argnr >= SAMPLE_MAX_PARAMETERS)
        return -1;
    return sample->effect_chain[position]->arg[argnr];
}

int sample_get_selected_entry(int s1) 
{
    sample_info *sample;
    sample = sample_get(s1);
    if(!sample) return -1;
    return sample->selected_entry;
}   

int sample_chain_set_beat_param(int s1, int position, int param_nr, int enabled)
{
    sample_info *sample = sample_get(s1);

    if(!sample)
        return -1;
    if(position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    if(param_nr < 0 || param_nr >= SAMPLE_MAX_PARAMETERS)
        return -1;

    sample_eff_chain_set_beat_param_enabled(sample->effect_chain[position], param_nr, enabled);
    return sample_eff_chain_beat_param_enabled(sample->effect_chain[position], param_nr);
}

int sample_chain_get_beat_param(int s1, int position, int param_nr)
{
    sample_info *sample = sample_get(s1);

    if(!sample)
        return 0;
    if(position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return 0;
    if(param_nr < 0 || param_nr >= SAMPLE_MAX_PARAMETERS)
        return 0;

    return sample_eff_chain_beat_param_enabled(sample->effect_chain[position], param_nr);
}

int sample_get_all_effect_arg(sample_eff_chain *entry, int *args, int arg_len, int n_frame)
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

/********************************************
 * sample_has_extra_frame.
 * return 1 if an effect on the given chain entry 
 * requires another frame, -1 otherwise.
 */
int sample_has_extra_frame(int s1, int position)
{
    sample_info *sample;
    sample = sample_get(s1);
    if (!sample)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    if (sample->effect_chain[position]->effect_id == -1)
        return -1;
    if (vje_get_extra_frame
        (sample->effect_chain[position]->effect_id) == 1)
        return 1;
    return -1;
}

/****************************************************************************************************
 *
 * sample_set_effect_arg
 *
 * sets an argument ARGNR in the chain on position X of sample Y
 * returns -1  on error.
 *
 ****************************************************************************************************/

int sample_set_effect_arg(int s1, int position, int argnr, int value)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    if (argnr < 0 || argnr >= SAMPLE_MAX_PARAMETERS)
        return -1;
    sample->effect_chain[position]->arg[argnr] = value;
    return 1;
}

int sample_set_selected_entry(int s1, int position) 
{
    sample_info *sample = sample_get(s1);
    if(!sample) return -1;
    if(position< 0 || position >= SAMPLE_MAX_EFFECTS) return -1;
    sample->selected_entry = position;
    return 1;
}

int sample_set_effect_status(int s1, int status)
{
    sample_info *sample = sample_get(s1);
    if(!sample) return -1;
    if(status == 1 || status == 0 )
    {
        sample->effect_toggle = status;
        return 1;
    }
    return -1;
}

int sample_set_chain_channel(int s1, int position, int input)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
 
    //sample->effect_chain[position]->channel = input;
    int src_type =  sample->effect_chain[position]->source_type;

    if( src_type == 1 && 
        vj_tag_get_active( sample->effect_chain[position]->channel ) &&
        vj_tag_get_type( sample->effect_chain[position]->channel ) == VJ_TAG_TYPE_NET ) {
        vj_tag_disable( sample->effect_chain[position]->channel );
    }

    sample->effect_chain[position]->channel = input;
    sample->effect_chain[position]->clear = 1;

    //FIXME audio chain
    sample->effect_chain[position]->audio_opacity = 0.5f;

    return 1;
}

int sample_stop_playing(int s1, int new_s1)
{


    return 1;
}

// called with zero
int sample_cache_used( int s1 )
{
    return 0;
}

int sample_set_chain_source(int s1, int position, int input)
{
    sample_info *sample;
    sample = sample_get(s1);
    if (!sample)
        return -1;
    
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;

    if( sample->effect_chain[position]->source_type == 1 && 
            vj_tag_get_active( sample->effect_chain[position]->channel ) &&
            vj_tag_get_type( sample->effect_chain[position]->channel ) == VJ_TAG_TYPE_NET  &&
            input != 1) {
            vj_tag_disable( sample->effect_chain[position]->channel );
        }

    sample->effect_chain[position]->source_type = input;
    sample->effect_chain[position]->clear = 1;
    
    return 1;
}

void	*sample_get_macro(int s1) {
	sample_info *sample = sample_get(s1);
	if(!sample) return NULL;
	return sample->macro;
}

int	sample_get_loop_stat_stop(int s1) {
	sample_info *sample = sample_get(s1);
		if (!sample) return 0;
	return sample->loop_stat_stop;
}
void sample_set_loop_stat_stop(int s1, int loop_stop) {
	sample_info *sample = sample_get(s1);
	if(!sample) return;
	sample->loop_stat_stop = loop_stop;
}

int	sample_get_loop_stats(int s1) {
	sample_info *sample = sample_get(s1);
		if (!sample) return 0;
	return sample->loop_stat;
}
void sample_set_loop_stats(int s1, int loops) {
	sample_info *sample = sample_get(s1);
	if(!sample) return;
	if( loops == -1) {
		sample->loop_stat = (sample->loop_stat_stop > 0 ? (sample->loop_stat + 1 ) % sample->loop_stat_stop : sample->loop_stat + 1);
	}
	else
		sample->loop_stat = loops;
}

int	sample_get_loops(int s1) {
	sample_info *sample = sample_get(s1);
	if (!sample) return 0;

	return sample->loops;
}

void sample_set_loops(int s1, int loops) {
	sample_info *sample = sample_get(s1);
	if(!sample) return;
	if(loops==-1) {
        int lss = sample->loop_stat_stop;
		sample->loops = (lss > 0 ? lss: 0);
		return;
	}
	sample->loops = loops;
}

int	sample_loop_dec(int s1)
{
	sample_info *sample = sample_get(s1);
	if(!sample) return 0;
    
    if(sample->looptype == 2)
    {
        sample->loop_pp = (sample->loop_pp + 1 ) % 2;
        if( sample->loop_pp == 1 ) {
            return 0;
        }
    }

    if(sample->loops > 0 ) {
	    sample->loops --;
    }

    return (sample->loops == 0 ? 1: 0);
}

int sample_at_next_loop(int s1)
{
    sample_info *sample = sample_get(s1);
    if(!sample)
        return 0;

    int pp = sample->loop_pp;
    int lo = sample->loops;

    if(sample->looptype == 2) {
        pp = ( pp + 1 ) % 2;
        if( pp == 1 )
            return 0;
    }

    if( lo > 0 ) {
        lo --;
    }

    return (lo == 0 ? 1: 0);
}


#define DEFAULT_TRANSITION_LENGTH 25
int sample_get_transition_shape(int s1) {
    sample_info *sample = sample_get(s1);
    if(!sample) return 0;
    return sample->transition_shape;
}

int sample_get_transition_length(int s1) {
    sample_info *sample = sample_get(s1);
    if(!sample) return 0;
    int transition_length = sample->transition_length;
    if (sample->marker_end > 0 && sample->marker_start >= 0) {
        if( transition_length > ( sample->marker_end - sample->marker_start ) )
            transition_length = sample->marker_end - sample->marker_start;
    }
    else {
        if( transition_length > ( sample->last_frame - sample->first_frame ) ) 
            transition_length = sample->last_frame - sample->first_frame;
    }

    return transition_length;
}

void sample_set_transition_shape(int s1, int shape) {
    sample_info *sample = sample_get(s1);
    if(!sample) return;
    sample->transition_shape = shape;
}

vj_fx_transport_t *sample_get_fx_transport(int s1)
{
    sample_info *sample = sample_get(s1);
    if(!sample)
        return NULL;
    return &sample->fx_transport;
}

long long sample_fx_frame(int s1, long long n_frame)
{
    sample_info *sample = sample_get(s1);
    if(!sample)
        return n_frame;
    return vj_fx_transport_frame(&sample->fx_transport, n_frame);
}

int sample_fx_transport_range(int s1, long long *start, long long *end)
{
    sample_info *sample = sample_get(s1);
    if(!sample)
        return 0;
    *start = sample->first_frame;
    *end = sample->last_frame;
    return 1;
}

void sample_set_transition_length(int s1, int length) {
    sample_info *sample = sample_get(s1);
    if(!sample) return;
    int transition_length = length;
    
    if(transition_length <= 0) {
        transition_length = 0;
    }

    if (sample->marker_end > 0 && sample->marker_start >= 0) {
        if( transition_length > ( sample->marker_end - sample->marker_start ) )
            transition_length = sample->marker_end - sample->marker_start;
    }
    else {
        if( transition_length > ( sample->last_frame - sample->first_frame ) ) 
            transition_length = sample->last_frame - sample->first_frame;
    }
    sample->transition_length = transition_length;
}

int sample_get_transition_active( int s1 ) {
    sample_info *sample = sample_get(s1);
    if(!sample) return 0;
    return sample->transition_active;
}

void sample_set_transition_active(int s1, int status) {
    sample_info *sample = sample_get(s1);
    if(!sample) return;
    sample->transition_active = status;

    if( sample->transition_length <= 0 ) {
        int len = DEFAULT_TRANSITION_LENGTH;
        long delta = sample->last_frame - sample->first_frame;
        if( len > delta )
           len = (int) delta;

        sample_set_transition_length( s1, len);
    }
}

/****************************************************************************************************
 *
 * sample_set_speed
 *
 * store playback speed in the sample.
 * returns -1  on error.
 *
 ****************************************************************************************************/
int sample_set_speed(int s1, int speed)
{
    sample_info *sample = sample_get(s1);
    if (!sample) return -1;
    int len = sample->last_frame -
            sample->first_frame;
    if( (speed < -(MAX_SPEED) ) || (speed > MAX_SPEED))
        return -1;
    if( speed > len )
        return -1;
    if( speed < -(len))
        return -1;
    
    sample->speed = speed;

    return 1;
}
int sample_set_framedups(int s1, int n) {
    sample_info *sample = sample_get(s1);
    if(!sample) return -1;
    sample->dups = n;
    return 1;
}

int sample_set_framedup(int s1, int n) {
    sample_info *sample = sample_get(s1);
    if(!sample) return -1;
    sample->dup = n;
    sample->dups = 0;
    return 1;
}

int sample_get_chain_channel(int s1, int position)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    return sample->effect_chain[position]->channel;
}

int sample_get_chain_source(int s1, int position)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;
    return sample->effect_chain[position]->source_type;
}

/****************************************************************************************************
 *
 * sample_set_looptype
 *
 * store looptype in the sample.
 * returns -1  on error.
 *
 ****************************************************************************************************/

int sample_set_looptype(int s1, int looptype)
{
    sample_info *sample = sample_get(s1);
    if(!sample) return -1;

    if( looptype >= 0 && looptype < 5 ) {
        sample->looptype = looptype;
        return 1;
    }
    return 0;
}

int sample_set_slow_mode(int s1, int mode)
{
    sample_info *sample = sample_get(s1);
    if(!sample) return -1;

    if(mode < SAMPLE_SLOW_MODE_BLEND || mode > SAMPLE_SLOW_MODE_MAX)
        return 0;

    sample->slow_mode = mode;
    return 1;
}

/* -1 when the sample does not exist */
int sample_get_slow_mode(int s1)
{
    sample_info *sample = sample_get(s1);
    if(!sample) return -1;
    return sample->slow_mode;
}

int sample_set_playmode(int s1, int playmode)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return -1;

    sample->playmode = playmode;
    return 1;
}

int sample_set_startframe(int s1, long frame_num)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return 0;

    if (frame_num < 0)
        return 0;

    if (sample->edit_list && frame_num > sample->edit_list->total_frames)
        frame_num = sample->edit_list->total_frames;

    if (frame_num >= sample->last_frame)
        frame_num = sample->last_frame - 1;

    if (frame_num < 0)
        frame_num = 0;

    sample->first_frame = frame_num;

    sample_normalize_marker_info(sample);
    sample_clamp_resume_info(sample);

    return 1;
}

int sample_usable_edl( int s1 )
{
    sample_info *sample = sample_get(s1);
    if(!sample) return 0;
    if( sample->edit_list )
        return 1;
    return 0;
}

int sample_max_video_length(int s1)
{
    sample_info *sample = sample_get(s1);
    if(!sample) return 0;

    return (int) sample->edit_list->total_frames;
}

int sample_video_length( int s1 )
{
    sample_info *sample = sample_get(s1);
    if(!sample) return 0;
    return sample->edit_list->total_frames;
}

int sample_set_endframe(int s1, long frame_num)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return 0;

    if (frame_num < 0)
        return 0;

    if (sample->edit_list && frame_num > sample->edit_list->total_frames)
        frame_num = sample->edit_list->total_frames;

    if (frame_num <= sample->first_frame) {
        frame_num = sample->first_frame + 1;

        if (sample->edit_list && frame_num > sample->edit_list->total_frames) {
            frame_num = sample->edit_list->total_frames;
            sample->first_frame = frame_num - 1;

            if (sample->first_frame < 0)
                sample->first_frame = 0;
        }
    }

    sample->last_frame = frame_num;

    sample_normalize_marker_info(sample);
    sample_clamp_resume_info(sample);

    return 1;
}

int sample_get_next(int s1)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return -1;
    return sample->next_sample_id;
}

int sample_get_subrender(int s1, int position, int *do_subrender)
{
    sample_info *sample = sample_get(s1);
    if(!sample)
        return 0;
    if(position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return 0;
    *do_subrender = sample->effect_chain[position]->is_rendering;
    return sample->subrender;
}

void sample_set_subrender(int s1, int status )
{
    sample_info *sample = sample_get(s1);
    if(sample)
        sample->subrender = status;
}   

int sample_get_sub_audio(int s1)
{
    sample_info *sample;
    sample = sample_get(s1);
    if (!sample)
        return -1;
    return sample->sub_audio;
}

int sample_set_sub_audio(int s1, int audio)
{
    sample_info *sample = sample_get(s1);
    if(!sample) return -1;
    if (audio < 0 || audio > 1)
        return -1;
    sample->sub_audio = audio;
    return 1;
}

int sample_get_audio_volume(int s1)
{
    sample_info *sample = sample_get(s1);
    if (sample) {
     return sample->audio_volume;
    }
   return -1;
}

int sample_set_audio_volume(int s1, int volume)
{
    sample_info *sample = sample_get(s1);
    if(sample == NULL)
        return -1;
    sample->audio_volume = sample_clamp_audio_volume(volume);
    return 1;
}


int sample_set_next(int s1, int next_sample_id)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return -1;
    /* just add, do not verify 
       on module generation, next sample may not yet be created.
       checks in parameter set in libveejayvj.c
     */
    sample->next_sample_id = next_sample_id;
    return 1;
}

/****************************************************************************************************
 *
 *
 * add a new effect to the chain, returns chain index number on success or -1  if  
 * the requested sample does not exist.
 *
 ****************************************************************************************************/

int sample_chain_free(int s1, int global)
{
    sample_info *sample = sample_get(s1);
    int i=0;
    int sum = 0;
    if (!sample)
        return -1;
    for(i=0; i < SAMPLE_MAX_EFFECTS; i++)
    {
        if( sample->effect_chain[i]->effect_id == -1 )
            continue;

        vjert_del_fx( sample->effect_chain[i] ,0,i,0);
        sum ++; 
        
        if( sample->effect_chain[i]->source_type == 1 && 
            vj_tag_get_active( sample->effect_chain[i]->channel ) &&
            vj_tag_get_type( sample->effect_chain[i]->channel ) == VJ_TAG_TYPE_NET ) {
                 vj_tag_disable( sample->effect_chain[i]->channel );
        }
    }

    return sum;
}

int sample_chain_reset_kf( int s1, int entry )
{
    sample_info *sample = sample_get(s1);
        if(!sample) return 0;
    if(entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
        return 0;
    sample->effect_chain[entry]->kf_status = 0;
    sample->effect_chain[entry]->kf_type = 0;
    if(sample->effect_chain[entry]->kf)
      vpf(sample->effect_chain[entry]->kf );
    sample->effect_chain[entry]->kf = NULL;
    return 1;
}

void    *sample_get_kf_port( int s1, int entry )
{
    sample_info *sample = sample_get(s1);
        if(!sample) return NULL;
    if(entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
        return NULL;
    return sample->effect_chain[entry]->kf;
}

int sample_get_kf_status( int s1, int entry, int *type )
{
        sample_info *sample = sample_get(s1);
        if(!sample) return 0;
    if(entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
        return 0;
    if(type != NULL)
        *type = sample->effect_chain[entry]->kf_type;

    return sample->effect_chain[entry]->kf_status;
}

void    sample_set_kf_type(int s1, int entry, int type )
{
        sample_info *sample = sample_get(s1);
        if(!sample) return;
    if(entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
        return;

    sample->effect_chain[entry]->kf_type = type;
}


int sample_chain_set_kf_status( int s1, int entry, int status )
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return -1;
    if(entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
        return -1;
    sample->effect_chain[entry]->kf_status = status;
    return 1;
}

void sample_set_offline_recorder( int s1, int duration, int linked_id, int rec_format )
{
    sample_info *sample = sample_get(s1);
    if(sample) {
        sample->offline_record.duration = duration;
        sample->offline_record.linked_id = linked_id;
        sample->offline_record.rec_format = rec_format;
    }
}

int sample_get_offline_recorder( int s1, int *duration, int *linked_id, int *rec_format )
{
    sample_info *sample = sample_get(s1);
    if(!sample)
        return 0;
    
    *duration = sample->offline_record.duration;
    *linked_id = sample->offline_record.linked_id;
    *rec_format = sample->offline_record.rec_format;

    return 1;
}


unsigned char * sample_chain_get_kfs( int s1, int entry, int parameter_id, int *len )
{
   sample_info *sample = sample_get(s1);
   if (!sample)
    return NULL;
   if ( entry < 0 || entry >= SAMPLE_MAX_EFFECTS )
        return NULL;
   if(keyframe_is_chain_opacity_parameter(parameter_id))
       return sample_chain_fade_get_kfs(s1, len);
   if( parameter_id < 0 || parameter_id > 99 )
    return NULL;
   if( sample->effect_chain[entry]->kf == NULL )
       return NULL;

   unsigned char *data = keyframe_pack( sample->effect_chain[entry]->kf, parameter_id, entry,len );
   if( data )
    return data;
   return NULL;
}

int sample_chain_set_kfs( int s1, int len, char *data )
{
   sample_info *sample = sample_get(s1);
   if (!sample)
    return -1;

   int entry = 0; //ignored
   return keyframe_unpack( (unsigned char*) data, len, &entry,s1,1 );
}

int sample_chain_add(int s1, int c, int effect_nr, int is_enabled)
{
    int effect_params = 0, i;
    sample_info *sample = sample_get(s1);
    if (!sample)
        return 0;
    if (c < 0 || c >= SAMPLE_MAX_EFFECTS)
        return 0;

    if(!vje_is_valid(effect_nr))
        return 0;

    if( sample->effect_chain[c]->effect_id == -1 ) {
        sample->effect_chain[c]->effect_id = effect_nr;
    }
    else if ( sample->effect_chain[c]->effect_id != effect_nr ) {
        vjert_del_fx( sample->effect_chain[c],0,c,1 );
        sample->effect_chain[c]->effect_id = effect_nr;
    }

    effect_params = vje_get_num_params(effect_nr);
    for (i = 0; i < effect_params; i++)
    {
        sample->effect_chain[c]->arg[i] = vje_get_param_default(effect_nr, i);
    }

    sample->effect_chain[c]->e_flag = is_enabled;
    sample->effect_chain[c]->beat_param_mask = SAMPLE_BEAT_PARAM_MASK_ALL;
    sample->effect_chain[c]->kf_status = 0;
    sample->effect_chain[c]->kf_type = 0;
    // sample->effect_chain[c]->beat_flag = 0;

    if (vje_get_extra_frame(effect_nr))
    {
        if(s1 > 1)
            s1 = s1 - 1;
        if(!sample_exists(s1)) s1 = s1 + 1;

        if(sample->effect_chain[c]->channel <= 0)
            sample->effect_chain[c]->channel = sample_highest_valid_id(); // follow newest
        if(sample->effect_chain[c]->source_type < 0)
            sample->effect_chain[c]->source_type = 0;

        veejay_msg(VEEJAY_MSG_DEBUG,"Effect %s on entry %d overlaying with sample %d",
            vje_get_description(sample->effect_chain[c]->effect_id),c,sample->effect_chain[c]->channel);

    }
    else
    {
        if( c == sample->fade_entry ) {
            if( sample->fade_method == 4 )
                sample->fade_method = 2; /* auto switch */
            else if (sample->fade_method == 3 )
                sample->fade_method = 1;
        }
    }
    return 1;           /* return position on which it was added */
}


int sample_chain_swap(int s1, int source, int destination)
{
    sample_info *sample = sample_get(s1);
    if(!sample)
        return 0;
    if(source < 0 || source >= SAMPLE_MAX_EFFECTS ||
       destination < 0 || destination >= SAMPLE_MAX_EFFECTS)
        return 0;
    if(source == destination)
        return 1;

    sample_eff_chain *entry = sample->effect_chain[source];
    sample->effect_chain[source] = sample->effect_chain[destination];
    sample->effect_chain[destination] = entry;

    if(sample->fade_entry == source)
        sample->fade_entry = destination;
    else if(sample->fade_entry == destination)
        sample->fade_entry = source;

    return 1;
}


void	sample_set_chain_paused( int s1, int paused )
{
	sample_info *sample = sample_get(s1);
	if(!sample)
		return;
	int entry;
	for( entry = 0; entry < SAMPLE_MAX_EFFECTS; entry ++ ) {
		if( sample->effect_chain[entry]->source_type != 0 ||
				sample->effect_chain[entry]->channel <= 0 )
			continue;

		if( paused == 1 ) {
			int speed = sample_get_speed( sample->effect_chain[entry]->channel );
			if( speed != 0 ) {
				sample->effect_chain[entry]->speed = sample_get_speed( sample->effect_chain[entry]->channel );
				sample_set_speed( sample->effect_chain[entry]->channel, 0 );
			}
		} 
		else {
				if( sample->effect_chain[entry]->speed == 0 ) {
					sample->effect_chain[entry]->speed = sample_get_speed( sample->effect_chain[entry]->channel );
					if( sample->effect_chain[entry]->speed == 0 ) {
						veejay_msg(VEEJAY_MSG_DEBUG, "Sample %d on mixing entry %d is paused. Please set speed manually",
								sample->effect_chain[entry]->channel, entry);
					}	
				}


				if( sample->effect_chain[entry]->speed != INT_MAX ) {
					sample_set_speed( sample->effect_chain[entry]->channel, sample->effect_chain[entry]->speed );
					veejay_msg(VEEJAY_MSG_DEBUG, "Restoring speed %d for sample %d on mixing entry %d",
									sample->effect_chain[entry]->speed, sample->effect_chain[entry]->channel, entry );
				}
		}
	}
}

int sample_set_chain_audio(int s1, int chain_entry, int val)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
        return -1;
    if (chain_entry < 0 || chain_entry >= SAMPLE_MAX_EFFECTS)
        return -1;
    sample->effect_chain[chain_entry]->a_flag = val;
    return 1;
}

int sample_set_chain_volume(int s1, int chain_entry, int volume)
{
    sample_info *sample = sample_get(s1);
    if (!sample)
    	return -1;
    if(chain_entry < 0 || chain_entry >= SAMPLE_MAX_EFFECTS)
        return -1;
    if (volume < 0)
		volume = 100;
    
	if (volume > 100)
		volume = 0;
    
	sample->effect_chain[chain_entry]->volume = volume;
    return 1;
}

/****************************************************************************************************
 *
 * sample_chain_clear( sample_nr )
 *
 * clear the entire effect chain.
 * 
 ****************************************************************************************************/

int sample_chain_clear(int s1)
{
    int i, j;
    sample_info *sample = sample_get(s1);

    if (!sample)
        return -1;
    
    for (i = 0; i < SAMPLE_MAX_EFFECTS; i++)
    {
        if( sample->effect_chain[i]->effect_id != - 1 ) {
            vjert_del_fx( sample->effect_chain[i],0,i,1 );
        }

        sample->effect_chain[i]->effect_id = -1;
        sample->effect_chain[i]->beat_flag = 0;
        sample->effect_chain[i]->beat_param_mask = SAMPLE_BEAT_PARAM_MASK_ALL;
        sample->effect_chain[i]->volume = 0;
        sample->effect_chain[i]->a_flag = 0;
        sample->effect_chain[i]->is_rendering = 1;

        if( sample->effect_chain[i]->source_type == 1 && 
            vj_tag_get_active( sample->effect_chain[i]->channel ) &&
            vj_tag_get_type( sample->effect_chain[i]->channel ) == VJ_TAG_TYPE_NET ) {
            vj_tag_disable( sample->effect_chain[i]->channel );
        }

        sample->effect_chain[i]->source_type = 0;
        sample->effect_chain[i]->channel = s1;
        for (j = 0; j < SAMPLE_MAX_PARAMETERS; j++) {
            sample->effect_chain[i]->arg[j] = 0;
		}
    }

    sample->fade_entry = -1;

    return 1;
}


/****************************************************************************************************
 *
 * sample_chain_size( sample_nr )
 *
 * returns the number of effects in the effect_chain 
 *
 ****************************************************************************************************/
int sample_chain_size(int s1)
{
    int i, e;

    sample_info *sample;
    sample = sample_get(s1);
    if (!sample)
        return -1;
    e = 0;
    for (i = 0; i < SAMPLE_MAX_EFFECTS; i++)
        if (sample->effect_chain[i]->effect_id != -1)
            e++;
    return e;
}

/****************************************************************************************************
 *
 * sample_chain_get_free_entry( sample_nr )
 *
 * returns last available entry 
 *
 ****************************************************************************************************/
int sample_chain_get_free_entry(int s1)
{
    int i;
    sample_info *sample;
    sample = sample_get(s1);
    if (!sample)
        return -1;
    for (i = 0; i < SAMPLE_MAX_EFFECTS; i++)
        if (sample->effect_chain[i]->effect_id == -1)
            return i;
    return -1;
}


/****************************************************************************************************
 *
 * sample_chain_remove( sample_nr, position )
 *
 * Removes an Effect from the chain of sample <sample_nr> on entry <position>
 *
 ****************************************************************************************************/
int sample_chain_remove(int s1, int position)
{
    int j;
    sample_info *sample;
    sample = sample_get(s1);
    if (!sample)
        return -1;
    if (position < 0 || position >= SAMPLE_MAX_EFFECTS)
        return -1;

    
    
    if(sample->effect_chain[position]->effect_id != -1)
    {
        vjert_del_fx( sample->effect_chain[position],0,position,1 );
    }

    sample->effect_chain[position]->effect_id = -1;
    sample->effect_chain[position]->beat_flag = 0;
    sample->effect_chain[position]->beat_param_mask = SAMPLE_BEAT_PARAM_MASK_ALL;
    sample->effect_chain[position]->volume = 0;
    sample->effect_chain[position]->a_flag = 0;
    sample->effect_chain[position]->is_rendering = 1;

    if( sample->effect_chain[position]->source_type == 1 && 
        vj_tag_get_active( sample->effect_chain[position]->channel ) &&
        vj_tag_get_type( sample->effect_chain[position]->channel ) == VJ_TAG_TYPE_NET ) {
        vj_tag_disable( sample->effect_chain[position]->channel );
    }

    sample->effect_chain[position]->source_type = 0;
    sample->effect_chain[position]->channel = 0;

    for (j = 0; j < SAMPLE_MAX_PARAMETERS; j++) {
        sample->effect_chain[position]->arg[j] = 0;
	}

    if( position == sample->fade_entry )
        sample->fade_entry = -1;

    return 1;
}

editlist *sample_get_editlist(int s1)
{
    sample_info *sample = sample_get(s1);
    if(!sample) return NULL;
    return sample->edit_list;
}

//@ is sample k in fx chain ?
int sample_cached(sample_info *s, int b_sample )
{
    int i = 0;
    for( i = 0; i < SAMPLE_MAX_EFFECTS ;i++ ) {
      if( s->effect_chain[i]->source_type == 0 && s->effect_chain[i]->channel == b_sample) {
        return 1;
      }
    }
    
    return 0;
}

void    sample_chain_alloc_kf( int s1, int entry )
{
    sample_info *sample = sample_get(s1);
        if(!sample) return;
    if(entry < 0 || entry >= SAMPLE_MAX_EFFECTS)
        return;
    sample->effect_chain[entry]->kf = vpn( VEVO_ANONYMOUS_PORT );
}

int sample_set_editlist(int s1, editlist *edl)
{
    sample_info *sample = sample_get(s1);
    if(!sample) return -1;
    if(sample->edit_list)
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Sample %d already has EDL", s1 );
        return 0;
    }
    sample->edit_list = edl;
    sample->soft_edl = 1;
    return 1;
}

int sample_chain_sprint_status( int s1,int tags,int n_samples,int cache,int sa,int ca, 
    int pfps, int frame, int mode,int total_slots, int record_sample_id,int curfps,
    uint32_t lo, uint32_t hi,int macro,char *str, int feedback, int global_fx, int vims_mirror )
{
    sample_info *sample;
    sample = sample_get(s1);

    if (!sample)
    {
        return -1;
    }
    int e_a, e_d, e_s;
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
    else
    {
        e_a = sample->encoder_active;
        e_d = sample->encoder_frames_to_record;
        e_s = sample->encoder_total_frames_recorded;
    }

    char *ptr = str;
    ptr = vj_sprintf( ptr, pfps ); //0
    ptr = vj_sprintf( ptr, frame );
    ptr = vj_sprintf( ptr, mode ); 
    ptr = vj_sprintf( ptr, s1 ); 
    ptr = vj_sprintf( ptr, sample->effect_toggle ); //4
    ptr = vj_sprintf( ptr, sample->first_frame ); 
    ptr = vj_sprintf( ptr, sample->last_frame ); 
    ptr = vj_sprintf( ptr, sample->speed ); 
    ptr = vj_sprintf( ptr, sample->looptype ); //8
    ptr = vj_sprintf( ptr, e_a);
    ptr = vj_sprintf( ptr, e_d );
    ptr = vj_sprintf( ptr, e_s );
    ptr = vj_sprintf( ptr, n_samples ); // 12
    ptr = vj_sprintf( ptr, sample->marker_start );
    ptr = vj_sprintf( ptr, sample->marker_end );
    ptr = vj_sprintf( ptr, sample->selected_entry );
    ptr = vj_sprintf( ptr, total_slots ); //16
    ptr = vj_sprintf( ptr, cache );
    ptr = vj_sprintf( ptr, curfps );
    ptr = vj_sprintf( ptr, lo );
    ptr = vj_sprintf( ptr, hi ); //20
    ptr = vj_sprintf( ptr, sa );
    ptr = vj_sprintf( ptr, ca );
    ptr = vj_sprintf( ptr, (int) sample->fader_val );
    ptr = vj_sprintf( ptr, sample->dup ); //24
    ptr = vj_sprintf( ptr, macro );
    ptr = vj_sprintf( ptr, sample->subrender );
    ptr = vj_sprintf( ptr, sample->fade_method );
    ptr = vj_sprintf( ptr, sample->fade_entry ); //28
    ptr = vj_sprintf( ptr, sample->fade_alpha );
    ptr = vj_sprintf( ptr, sample->loop_stat);
    ptr = vj_sprintf( ptr, sample->loop_stat_stop);
    ptr = vj_sprintf( ptr, sample->transition_active); // 32
    ptr = vj_sprintf( ptr, sample->transition_length);
    ptr = vj_sprintf( ptr, sample->transition_shape);
    ptr = vj_sprintf( ptr, feedback);
    ptr = vj_sprintf( ptr, tags ); // 36
    ptr = vj_sprintf( ptr, global_fx ); //37
    ptr = vj_sprintf( ptr, vims_mirror );
    return 0;
}


#ifdef HAVE_XML2
static void sample_sleep_us(long usec)
{
    const struct timespec ts = { usec / 1000000L, (usec % 1000000L) * 1000L };
    nanosleep(&ts, NULL);
}

/*************************************************************************************************
 *
 * ParseArguments()
 *
 * Parse the effect arguments using libxml2
 *
 ****************************************************************************************************/
void ParseArguments(xmlDocPtr doc, xmlNodePtr cur, int *arg)
{
    int argIndex = 0;
    if (cur == NULL)
        return;

    while (cur != NULL && argIndex < SAMPLE_MAX_PARAMETERS) {
    if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_ARGUMENT))
    {
        arg[argIndex] = get_xml_int( doc, cur );
        argIndex ++;
    }
    cur = cur->next;
    }
}

static void ParseKeys( xmlDocPtr doc, xmlNodePtr cur, void *port )
{
    while( cur != NULL )
    {
        if(!xmlStrcmp( cur->name, (const xmlChar*) "KEYFRAMES" ))
        {
            keyframe_xml_unpack( doc, cur->xmlChildrenNode, port );
        }
        cur = cur->next;
    }
}

int sample_chain_apply_full(sample_eff_chain **effect_chain,int chain_index,int effect_id,int *args,int anim,int channel,
    int source_type,int e_flag,int a_flag,int volume,int kf_status,int kf_type, int beat, uint32_t beat_param_mask)
{
    int i, num_params;

    if (!effect_chain)
        return 0;

    if (chain_index < 0 || chain_index >= SAMPLE_MAX_EFFECTS)
        return 0;

    sample_eff_chain *entry = effect_chain[chain_index];
    if(entry == NULL)
        return 0;

    if (!vje_is_valid(effect_id)) {
        return 0;
    }    

    entry->effect_id = effect_id;

    num_params = vje_get_num_params(effect_id);

    for (i = 0; i < num_params; i++) {
        entry->arg[i] = args[i];
    }

    entry->e_flag = e_flag;
    entry->a_flag = a_flag;

    if(anim) {
        if(!entry->kf)
            entry->kf = vpn(VEVO_ANONYMOUS_PORT);
        entry->kf_status = kf_status;
        entry->kf_type   = kf_type;
    }

    if (volume < 0)
        volume = 100;
    if (volume > 100)
        volume = 0;

    entry->volume = volume;
    entry->source_type = source_type;
    entry->channel     = channel;
    entry->clear = 1;
    entry->audio_opacity = 0.5f;
    entry->beat_flag = beat;
    entry->beat_param_mask = beat_param_mask & SAMPLE_BEAT_PARAM_MASK_ALL;

    return 1;
}

void ParseEffect(xmlDocPtr doc, xmlNodePtr cur, sample_info *skel, int start_at)
{
    int effect_id = -1;
    int arg[SAMPLE_MAX_PARAMETERS];
    int i;
    int source_type = 0;
    int channel = 0;
    int e_flag = 0;
    int volume = 0;
    int a_flag = 0;
    int chain_index = 0;
    int kf_status = 0;
    int kf_type = 0;
    int beat = 0;
    uint32_t beat_param_mask = SAMPLE_BEAT_PARAM_MASK_ALL;
    xmlNodePtr anim = NULL;

    for (i = 0; i < SAMPLE_MAX_PARAMETERS; i++) {
        arg[i] = 0;
    }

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

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_ARGUMENTS)) {

            ParseArguments(doc, cur->xmlChildrenNode, arg);
        }

        if( !xmlStrcmp(cur->name, (const xmlChar*) "ANIM" ))
        {
            anim = cur->xmlChildrenNode;
        }

        /* add source,channel,e_flag */
        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTSOURCE)) {
            source_type = get_xml_int( doc, cur );
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTCHANNEL)) {
            channel = get_xml_int( doc, cur );
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTACTIVE)) {
            e_flag = get_xml_int( doc, cur );
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTAUDIOFLAG)) {
            a_flag = get_xml_int( doc, cur );
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECTAUDIOVOLUME)) {
            volume = get_xml_int( doc, cur );
        }

        if(!xmlStrcmp( cur->name, (const xmlChar*) "kf_status" )) {
            kf_status = get_xml_int( doc, cur );
        }

        if(!xmlStrcmp( cur->name, (const xmlChar*) "kf_type" )) {
            kf_type = get_xml_int( doc, cur );
        }

        if(!xmlStrcmp( cur->name, (const xmlChar*) "beat_flag" )) {
            beat = get_xml_int(doc,cur);
        }

        if(!xmlStrcmp( cur->name, (const xmlChar*) "beat_param_mask" )) {
            beat_param_mask = ((uint32_t)get_xml_int(doc,cur)) & SAMPLE_BEAT_PARAM_MASK_ALL;
        }

        cur = cur->next;
    }

    if (effect_id != -1) {
        int ret = sample_chain_apply_full(
            skel->effect_chain,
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

        if (chain_index == skel->fade_entry) {
            if (skel->fade_method == 4)
                skel->fade_method = 2;
            else if (skel->fade_method == 3)
                skel->fade_method = 1;
        }

        if (ret == 0) {
            veejay_msg(VEEJAY_MSG_ERROR, "Error parsing effect %d (pos %d)", effect_id, chain_index);
        }
        else {
            if(anim)
            {
                ParseKeys( doc, anim, skel->effect_chain[ chain_index ]->kf );
            }
        }
    }   

}

void ParseEffects(xmlDocPtr doc, xmlNodePtr cur, sample_info * skel, int start_at)
{
    int effectIndex = 0;
    while (cur != NULL && effectIndex < SAMPLE_MAX_EFFECTS) {
    if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_EFFECT)) {
        ParseEffect(doc, cur->xmlChildrenNode, skel, start_at);
        effectIndex++;
    }
    //effectIndex++;
    cur = cur->next;
    }
}
static void ParseCalibration( xmlDocPtr doc, xmlNodePtr cur, sample_info *skel , void *vp)
{
    /* calibration data is not restored from sample lists; the element is accepted and ignored */
}

static void LoadCurrentPlaying( xmlDocPtr doc, xmlNodePtr cur , int *id, int *mode )
{
        while (cur != NULL)
        {
                if (!xmlStrcmp(cur->name, (const xmlChar *) "PLAYING_ID")) {
            *id = get_xml_int( doc, cur );
        }
    
        if( !xmlStrcmp(cur->name, (const xmlChar*) "PLAYING_MODE" ))
        {
            *mode = get_xml_int( doc, cur);
        }

        cur = cur->next;
    }

}

static int sampleadm_vims_pattern_payload_valid(const char *data, size_t data_len)
{
    int padding = 0;

    if(!data)
        return 0;
    if(data_len == 0)
        return 1;
    if((data_len & 3u) != 0)
        return 0;

    for(size_t i = 0; i < data_len; i++) {
        unsigned char c = (unsigned char)data[i];
        int valid = (c >= 'A' && c <= 'Z') ||
                    (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') ||
                    c == '+' || c == '/' || c == '=';

        if(!valid)
            return 0;
        if(c == '=') {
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

static int sampleadm_sequence_bank_valid(int bank)
{
    return bank >= 0 && bank < VJ_SEQUENCE_BANKS;
}

static int sampleadm_sequence_count_slots(seq_sample_t *samples)
{
    int count = 0;

    for(int i = 0; i < MAX_SEQUENCES; i++)
        if(samples[i].sample_id > 0)
            count++;

    return count;
}

static void sampleadm_sequence_store_active_bank(sequencer_t *s)
{
    int bank = s->active_bank;

    if(!sampleadm_sequence_bank_valid(bank))
        bank = 0;

    veejay_memcpy(s->banks[bank].samples, s->samples, sizeof(seq_sample_t) * MAX_SEQUENCES);
    s->banks[bank].size = sampleadm_sequence_count_slots(s->samples);
    s->banks[bank].current = s->current;

    if(s->banks[bank].revision == 0 && s->banks[bank].size > 0)
        s->banks[bank].revision = 1;

    s->size = s->banks[bank].size;
}

static void sampleadm_sequence_load_bank(sequencer_t *s, int bank)
{
    if(!sampleadm_sequence_bank_valid(bank))
        bank = 0;

    s->active_bank = bank;
    veejay_memcpy(s->samples, s->banks[bank].samples, sizeof(seq_sample_t) * MAX_SEQUENCES);
    s->size = sampleadm_sequence_count_slots(s->samples);
    s->current = s->banks[bank].current;

    if(s->current < 0 || s->current >= MAX_SEQUENCES)
        s->current = 0;

    s->queued_bank = -1;

    if(s->revision == 0)
        s->revision = 1;
}

static void LoadSequences( xmlDocPtr doc, xmlNodePtr cur, void *seq, int n_samples )
{
    sequencer_t *s = (sequencer_t*) seq;
    seq_sample_t tmp_seq[MAX_SEQUENCES];
    int bank = 0;
    int current = 0;
    unsigned int revision = 0;
    int tmp_idx = 0;

    (void)n_samples;

    veejay_memset(&tmp_seq, 0, sizeof(tmp_seq));

    while (cur != NULL)
    {
        if (!xmlStrcmp(cur->name, (const xmlChar *) "BANK")) {
            bank = get_xml_int(doc, cur);
        }
        else if (!xmlStrcmp(cur->name, (const xmlChar *) "CURRENT")) {
            current = get_xml_int(doc, cur);
        }
        else if (!xmlStrcmp(cur->name, (const xmlChar *) "REVISION")) {
            revision = (unsigned int)get_xml_int(doc, cur);
        }
        else if (!xmlStrcmp(cur->name, (const xmlChar *) "TYPE")) {
            if(tmp_idx < MAX_SEQUENCES)
                tmp_seq[tmp_idx].type = get_xml_int(doc, cur);
        }
        else if (!xmlStrcmp(cur->name, (const xmlChar *) "SEQ_ID")) {
            if(tmp_idx < MAX_SEQUENCES) {
                tmp_seq[tmp_idx].sample_id = get_xml_int(doc, cur);
                tmp_idx++;
            }
        }

        cur = cur->next;
    }

    if(!sampleadm_sequence_bank_valid(bank))
        bank = 0;

    veejay_memset(s->banks[bank].samples, 0, sizeof(seq_sample_t) * MAX_SEQUENCES);

    for(int i = 0; i < tmp_idx && i < MAX_SEQUENCES; i++)
        s->banks[bank].samples[i] = tmp_seq[i];

    s->banks[bank].size = sampleadm_sequence_count_slots(s->banks[bank].samples);
    s->banks[bank].current = current;
    s->banks[bank].revision = revision;

    if(s->banks[bank].revision == 0 && s->banks[bank].size > 0)
        s->banks[bank].revision = 1;
}


xmlNodePtr ParseSample(xmlDocPtr doc, xmlNodePtr cur, sample_info * skel, void *el, void *font, int start_at, void *vp, int skip_id, SampleLoadMode load_mode)
{
    xmlNodePtr subs = NULL;
    int original_id = -1;
    int marker_start = 0, marker_end = 0;
    int inherit_edl = (load_mode == SAMPLE_LOAD_UPDATE);
    int skip_edl_close = 0;

    xmlNodePtr node = cur;
    while (node != NULL)
    {
        if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_SAMPLEID)) {
            original_id = get_xml_int(doc, node);
            /*if (original_id == skip_id) {
                veejay_msg(VEEJAY_MSG_DEBUG, "Skipping sample ID %d", original_id);
                sample_del_internal(skel, 1);
                return NULL;
            }*/
            skel->sample_id = original_id + start_at;
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_EDIT_LIST_FILE)) {
            if (!skel->edit_list_file)
                skel->edit_list_file = get_xml_str(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_CHAIN_ENABLED)) {
            skel->effect_toggle = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_SAMPLEDESCR) && start_at == 0) {
            get_xml_str_n(doc, node, skel->descr, sizeof(skel->descr));
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FIRSTFRAME)) {
            skel->first_frame = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_VOL)) {
            skel->audio_volume = sample_clamp_audio_volume(get_xml_int(doc, node));
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_AUDIO_SYNC_SOURCE)) {
            skel->audio_sync_source = get_xml_int(doc, node);
            if(skel->audio_sync_source < SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL ||
               skel->audio_sync_source > SAMPLE_AUDIO_SYNC_SOURCE_SILENCE)
                skel->audio_sync_source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_AUDIO_SYNC_PROFILE)) {
            skel->audio_sync_profile = get_xml_int(doc, node);
            if(skel->audio_sync_profile < 0)
                skel->audio_sync_profile = 0;
            else if(skel->audio_sync_profile > SAMPLE_AUDIO_SYNC_PROFILE_MAX)
                skel->audio_sync_profile = SAMPLE_AUDIO_SYNC_PROFILE_MAX;
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_AUDIO_SYNC_MODE)) {
            skel->audio_sync_mode = get_xml_int(doc, node);
            if(skel->audio_sync_mode < SAMPLE_AUDIO_SYNC_OFF ||
               skel->audio_sync_mode > SAMPLE_AUDIO_SYNC_MODE_MAX)
                skel->audio_sync_mode = SAMPLE_AUDIO_SYNC_OFF;
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_AUDIO_SYNC_VIDEO_ANCHOR)) {
            skel->audio_sync_video_anchor = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_AUDIO_SYNC_WAV_ANCHOR_MS)) {
            skel->audio_sync_wav_anchor_ms = get_xml_int(doc, node);
            if(skel->audio_sync_wav_anchor_ms < 0)
                skel->audio_sync_wav_anchor_ms = 0;
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_AUDIO_SYNC_LOCK_DELTA_FRAMES)) {
            skel->audio_sync_lock_delta_frames = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_AUDIO_SYNC_LOCK_CONFIDENCE)) {
            skel->audio_sync_lock_confidence = get_xml_int(doc, node);
            if(skel->audio_sync_lock_confidence < 0)
                skel->audio_sync_lock_confidence = 0;
            else if(skel->audio_sync_lock_confidence > 100)
                skel->audio_sync_lock_confidence = 100;
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_LASTFRAME)) {
            skel->last_frame = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_SPEED)) {
            skel->speed = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FRAMEDUP)) {
            skel->dup = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_LOOPTYPE)) {
            skel->looptype = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_SLOWMODE)) {
            skel->slow_mode = get_xml_int(doc, node);
            if(skel->slow_mode < SAMPLE_SLOW_MODE_BLEND ||
               skel->slow_mode > SAMPLE_SLOW_MODE_MAX)
                skel->slow_mode = SAMPLE_SLOW_MODE_BLEND;
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) "subrender")) {
            skel->subrender = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar*) "loop_stat_stop")) {
            skel->loop_stat_stop = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_MAXLOOPS)) {
            skel->max_loops = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_NEXTSAMPLE)) {
            skel->next_sample_id = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_DEPTH)) {
            skel->depth = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_PLAYMODE)) {
            skel->playmode = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FADER_ACTIVE)) {
            skel->fader_active = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FADE_METHOD)) {
            skel->fade_method = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FADE_ALPHA)) {
            skel->fade_alpha = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FADE_ENTRY)) {
            skel->fade_entry = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FADE_KF_STATUS)) {
            skel->fade_kf_status = get_xml_int(doc, node) ? 1 : 0;
            if(skel->fade_kf_status)
                skel->fader_active = SAMPLE_FADER_CURVE;
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FADE_KF_TYPE)) {
            skel->fade_kf_type = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FADE_KF_AUDIO_MODE)) {
            skel->fade_kf_audio_mode = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FADE_KF_AUDIO_SOURCE)) {
            skel->fade_kf_audio_source = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FADE_KF_AUDIO_AMOUNT)) {
            skel->fade_kf_audio_amount = sample_chain_fade_clamp255(get_xml_int(doc, node));
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FX_TRANSPORT)) {
            vj_fx_transport_xml_load(doc, node, &skel->fx_transport);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FADE_KF_ANIM)) {
            if(!skel->fade_kf)
                skel->fade_kf = vpn(VEVO_ANONYMOUS_PORT);
            if(skel->fade_kf)
                ParseKeys(doc, node->xmlChildrenNode, skel->fade_kf);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_FADER_VAL)) {
            skel->fader_val = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar*) XMLTAG_FADER_INC)) {
            skel->fader_inc = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar*) XMLTAG_FADER_DIRECTION)) {
            skel->fader_direction = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar*) XMLTAG_LASTENTRY)) {
            skel->selected_entry = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_MARKERSTART)) {
            marker_start = get_xml_int(doc, node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar *) XMLTAG_MARKEREND)) {
            marker_end = get_xml_int(doc, node);
        }
        else if(!xmlStrcmp(node->name, (const xmlChar*) XMLTAG_TRANSITION_SHAPE)) {
            skel->transition_shape = get_xml_int(doc,node);
        }
        else if(!xmlStrcmp(node->name, (const xmlChar*) XMLTAG_TRANSITION_LENGTH)) {
            skel->transition_length = get_xml_int(doc,node);
        }
        else if(!xmlStrcmp(node->name, (const xmlChar*) XMLTAG_TRANSITION_ACTIVE)) {
            skel->transition_active = get_xml_int(doc,node);
        }
        else if(!xmlStrcmp(node->name, (const xmlChar*) XMLTAG_LOOP_STAT)) {
            skel->loop_stat = get_xml_int(doc,node);
        }
        else if(!xmlStrcmp(node->name, (const xmlChar*) XMLTAG_LOOP_STAT_STOP)) {
            skel->loop_stat_stop = get_xml_int(doc,node);
        }
        else if(!xmlStrcmp(node->name, (const xmlChar*) XMLTAG_LOOP_PP)) {
            skel->loop_pp = get_xml_int(doc,node);
        }
        else if(!xmlStrcmp(node->name, (const xmlChar*) XMLTAG_LOOP_PERIODS)) {
            skel->loop_periods = get_xml_int(doc,node);
        }
        else if(!xmlStrcmp(node->name, (const xmlChar*) XMLTAG_LOOP_DEC)) {
            skel->loop_dec = get_xml_int(doc,node);
        }
        else if (!xmlStrcmp(node->name, (const xmlChar*) "SUBTITLES")) {
            subs = node->xmlChildrenNode;
        }
        else if (!xmlStrcmp(node->name, (const xmlChar*) XMLTAG_MACRO)) {
            vj_macro_load(skel->macro, doc, node->xmlChildrenNode);
            int lss = vj_macro_get_loop_stat_stop(skel->macro);
            if (lss > skel->loop_stat_stop) skel->loop_stat_stop = lss;
        }

        ParseEffects(doc, node->xmlChildrenNode, skel, start_at);

        if (!xmlStrcmp(node->name, (const xmlChar*) "calibration")) {
            ParseCalibration(doc, node->xmlChildrenNode, skel, vp);
        }

        node = node->next;
    }

    if (original_id != -1)
    {
        sample_info *existing = NULL;
        if (inherit_edl) {
            existing = sample_get(skel->sample_id);
            if (existing && existing->edit_list) {
                skel->edit_list = existing->edit_list;
                skel->soft_edl = existing->soft_edl;
                if (!skel->edit_list_file && existing->edit_list_file)
                    skel->edit_list_file = strdup(existing->edit_list_file);
                skip_edl_close = 1;
            } else {
                inherit_edl = 0;
            }
        }

        if (!inherit_edl) {
            if (!skel->edit_list_file || start_at > 0) {
                if (skel->edit_list_file) free(skel->edit_list_file);
                skel->edit_list_file = sample_default_edl_name(original_id);
            }

            if (!sample_read_edl(skel, load_mode)) {
                skel->edit_list = el;
                skel->soft_edl = 1;
            } else {
                skel->soft_edl = 0;
            }
        }

        if (marker_end != marker_start || marker_end != 0) {
            skel->marker_start = marker_start;
            skel->marker_end = marker_end;
        }

        sample_normalize_marker_info(skel);

        if(skel->audio_sync_source < SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL ||
           skel->audio_sync_source > SAMPLE_AUDIO_SYNC_SOURCE_SILENCE)
            skel->audio_sync_source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
        if(skel->audio_sync_source == SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL && skel->audio_sync_mode != SAMPLE_AUDIO_SYNC_OFF) {
            skel->audio_sync_profile = 0;
            skel->audio_sync_wav_anchor_ms = 0;
            skel->audio_sync_mode = SAMPLE_AUDIO_SYNC_QUEUE;
        }
        if(skel->audio_sync_source == SAMPLE_AUDIO_SYNC_SOURCE_WAV && skel->audio_sync_profile == 0)
            skel->audio_sync_mode = SAMPLE_AUDIO_SYNC_OFF;
        if(skel->audio_sync_source == SAMPLE_AUDIO_SYNC_SOURCE_JACK ||
           skel->audio_sync_source == SAMPLE_AUDIO_SYNC_SOURCE_SILENCE)
            skel->audio_sync_profile = 0;
        if(skel->audio_sync_source == SAMPLE_AUDIO_SYNC_SOURCE_SILENCE && skel->audio_sync_mode == SAMPLE_AUDIO_SYNC_OFF)
            skel->audio_sync_mode = SAMPLE_AUDIO_SYNC_QUEUE;
        if(skel->audio_sync_mode == SAMPLE_AUDIO_SYNC_OFF) {
            skel->audio_sync_source = SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL;
            skel->audio_sync_profile = 0;
            skel->audio_sync_lock_delta_frames = 0;
            skel->audio_sync_lock_confidence = 0;
        }
        if(skel->audio_sync_source == SAMPLE_AUDIO_SYNC_SOURCE_SILENCE) {
            skel->audio_sync_wav_anchor_ms = 0;
            skel->audio_sync_lock_delta_frames = 0;
            skel->audio_sync_lock_confidence = 0;
        }

        if (existing) {
            sample_move_fx_pointers(skel->effect_chain, existing->effect_chain);
            sample_copy_rec_info(skel, existing);
        }

        sample_clamp_resume_info(skel);

        if (sample_store(skel, skip_edl_close) != 0)
            sample_del_internal(skel, 1);
    }
    else {
        sample_del_internal(skel, 1);
    }

    return subs;
}

int sample_read_edl( sample_info *sample, SampleLoadMode load_mode )
{
    char *files[1] = {0};

    files[0] = sample->edit_list_file;

    void *old = sample->edit_list;

    if(load_mode == SAMPLE_LOAD_UPDATE ) {
        if(old) {
            veejay_msg(VEEJAY_MSG_DEBUG, "Ignoring EDL changes in update mode");
            return 1;
        }
    }

    veejay_msg(VEEJAY_MSG_DEBUG, "Loading '%s' from current working directory" , files[0] );

    sample->edit_list = vj_el_init_with_args( files,1,
            __sample_project_settings.flags,
            __sample_project_settings.deinterlace,
            __sample_project_settings.force,
            __sample_project_settings.norm,
            __sample_project_settings.fmt,
            __sample_project_settings.width,
            __sample_project_settings.height);

    if(sample->edit_list)
    {
        if(plain_editlist && plain_editlist->has_audio && sample->edit_list->has_audio) {
            int audio_target = vj_el_retarget_audio(sample->edit_list,
                                                    plain_editlist->audio_rate,
                                                    plain_editlist->audio_chans,
                                                    plain_editlist->audio_bits);
            /* vj_el_retarget_audio only converts FFmpeg-backed media; check the
               resulting format the same way a new sample is checked */
            if(audio_target < 0 ||
               sample->edit_list->audio_rate != plain_editlist->audio_rate ||
               sample->edit_list->audio_chans != plain_editlist->audio_chans ||
               sample->edit_list->audio_bits != plain_editlist->audio_bits ||
               sample->edit_list->audio_bps != plain_editlist->audio_bps) {
                veejay_msg(VEEJAY_MSG_WARNING,
                           "Silencing sample audio that cannot match the project PCM format");
                sample->edit_list->has_audio = 0;
                sample->edit_list->audio_rate = 0;
                sample->edit_list->audio_chans = 0;
                sample->edit_list->audio_bits = 0;
                sample->edit_list->audio_bps = 0;
            }
        }

        sample->soft_edl = 0;

        if( old && load_mode == SAMPLE_LOAD_REPLACE ) {
            sample_close_edl( sample->sample_id, old );
        }

        sample->first_frame = 0;
        sample->last_frame = sample->edit_list->video_frames - 1;

        return 1;
    }
    else 
    {
        sample->edit_list = old;
        veejay_msg(VEEJAY_MSG_ERROR, "Failed to load '%s' from current working directory, current editlist is unchanged", files[0] );
    }

    return 0;
}

static void LoadSubtitles( sample_info *skel, char *file, void *font )
{
    char tmp[PATH_MAX];

    if(!skel || !file)
        return;

    int n = snprintf(tmp, sizeof(tmp), "%s-SUB-%d.srt", file, skel->sample_id);
    if(n < 0 || n >= (int)sizeof(tmp)) {
        veejay_msg(VEEJAY_MSG_WARNING,
            "Subtitle sidecar path too long for sample %d", skel->sample_id);
        return;
    }

    vj_font_load_srt( font, tmp );
}

#define XML_RETRY_COUNT 5
#define XML_RETRY_DELAY_US 1000

static xmlDocPtr read_xml_with_retry(const char *path)
{
    xmlDocPtr doc = NULL;
    const int parse_flags = XML_PARSE_RECOVER | XML_PARSE_NONET;

    for (int attempt = 0; attempt < XML_RETRY_COUNT; attempt++) {

        errno = 0;
        doc = xmlReadFile(path, NULL, parse_flags);
        if (doc)
            return doc;
        if (errno != EIO && errno != ENOENT && errno != EINTR) break;

        sample_sleep_us(XML_RETRY_DELAY_US);
    }

    return NULL;
}


int sample_readInfoFromSampleFile(char *sampleFile, int *video_wid, int *video_hei, float *fps, int *arate, int *achans, int *abits, int *abps )
{
    xmlDocPtr doc;
    xmlNodePtr cur;

    doc = read_xml_with_retry(sampleFile);
    if (!doc) return 0;

    cur = xmlDocGetRootElement(doc);
    if (cur == NULL) {
        veejay_msg(VEEJAY_MSG_ERROR,"Empty samplelist. Nothing to do.\n");
        xmlFreeDoc(doc);
        return 0;
    }

    if (xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_SAMPLES)) {
        veejay_msg(VEEJAY_MSG_ERROR, "This is not a samplelist: %s", XMLTAG_SAMPLES);
        xmlFreeDoc(doc);
        return 0;
    }

    cur = cur->xmlChildrenNode;

    while (cur != NULL)
    {

        if(!xmlStrcmp(cur->name, (const xmlChar *) "video_width")) {
            *video_wid = get_xml_int(doc,cur);
        } else if(!xmlStrcmp(cur->name, (const xmlChar *) "video_height")) {
            *video_hei = get_xml_int(doc,cur);
        } else if(!xmlStrcmp(cur->name, (const xmlChar *) "video_fps")) {
            *fps = get_xml_float(doc,cur);
        } else if(!xmlStrcmp(cur->name, (const xmlChar *) "audio_rate")) {
            *arate = get_xml_int(doc,cur);
        } else if(!xmlStrcmp(cur->name, (const xmlChar *) "audio_channels")) {
            *achans = get_xml_int(doc,cur);
        } else if(!xmlStrcmp(cur->name, (const xmlChar *) "audio_bits")) {
            *abits = get_xml_int(doc,cur);
        }
        cur = cur->next;
    }

    *abps = *achans * (*abits / 8);

    xmlFreeDoc(doc);
    return 1;
}

#ifdef HAVE_JACK
/*
 * WAV profile slots are saved with the sample list, because samples refer
 * to them by number:
 *
 *   <audio_sync_wav_profiles>
 *     <wav_profile><slot>1</slot><loop>0</loop><path>/a/b.wav</path></wav_profile>
 *   </audio_sync_wav_profiles>
 *
 * The element is always written. A sample list without it leaves the slots
 * as they are.
 */
typedef struct {
    int listed;
    int loop;
    char *path;
} sample_wav_profile_xml_t;

static void SaveWavProfiles(xmlNodePtr root)
{
    xmlNodePtr list;

    if(!veejay_info)
        return;

    list = xmlNewChild(root, NULL, (const xmlChar*) XMLTAG_AUDIO_SYNC_WAV_PROFILES, NULL);
    if(!list)
        return;

    for(int slot = 1; slot <= VJ_AUDIO_SYNC_WAV_PROFILES; slot++) {
        char path[4096];
        int loop = 0;
        xmlNodePtr node;

        if(!veejay_audio_sync_wav_profile_get(veejay_info, slot, &loop, path, sizeof(path)))
            continue;

        node = xmlNewChild(list, NULL, (const xmlChar*) XMLTAG_AUDIO_SYNC_WAV_PROFILE, NULL);
        if(!node)
            continue;

        put_xml_int(node, XMLTAG_AUDIO_SYNC_WAV_PROFILE_SLOT, slot);
        put_xml_int(node, XMLTAG_AUDIO_SYNC_WAV_PROFILE_LOOP, loop);
        /* escaped, kept as UTF-8 */
        xmlNewTextChild(node, NULL, (const xmlChar*) XMLTAG_AUDIO_SYNC_WAV_PROFILE_PATH, (const xmlChar*) path);
    }
}

static void LoadWavProfiles(xmlDocPtr doc, xmlNodePtr cur, sample_wav_profile_xml_t *slots)
{
    for(; cur != NULL; cur = cur->next) {
        int slot = 0;
        int loop = 0;
        char *path = NULL;

        if(xmlStrcmp(cur->name, (const xmlChar*) XMLTAG_AUDIO_SYNC_WAV_PROFILE))
            continue;

        for(xmlNodePtr n = cur->xmlChildrenNode; n != NULL; n = n->next) {
            if(!xmlStrcmp(n->name, (const xmlChar*) XMLTAG_AUDIO_SYNC_WAV_PROFILE_SLOT))
                slot = get_xml_int(doc, n);
            else if(!xmlStrcmp(n->name, (const xmlChar*) XMLTAG_AUDIO_SYNC_WAV_PROFILE_LOOP))
                loop = get_xml_int(doc, n);
            else if(!xmlStrcmp(n->name, (const xmlChar*) XMLTAG_AUDIO_SYNC_WAV_PROFILE_PATH)) {
                xmlChar *tmp = xmlNodeListGetString(doc, n->xmlChildrenNode, 1);
                if(tmp) {
                    if(path)
                        free(path);
                    path = vj_strdup((const char*) tmp);
                    xmlFree(tmp);
                }
            }
        }

        if(slot < 1 || slot > VJ_AUDIO_SYNC_WAV_PROFILES || !path || !path[0]) {
            if(path)
                free(path);
            continue;
        }

        if(slots[slot - 1].path)
            free(slots[slot - 1].path);
        slots[slot - 1].path = path;
        slots[slot - 1].loop = loop ? 1 : 0;
        slots[slot - 1].listed = 1;
    }
}

/*
 * Loading a sample list (SAMPLE_LOAD_REPLACE) restores the slot table it was
 * saved with: listed slots are stored again (and validated), the other
 * slots are cleared. Updating from a sample list (SAMPLE_LOAD_UPDATE: the
 * watched file, a list pushed by a client) stores the listed slots and
 * leaves the other slots as they are, so slots set meanwhile survive.
 * Appending a sample list only fills slots that are empty.
 */
static void ApplyWavProfiles(sample_wav_profile_xml_t *slots, SampleLoadMode load_mode)
{
    if(!veejay_info)
        return;

    for(int slot = 1; slot <= VJ_AUDIO_SYNC_WAV_PROFILES; slot++) {
        sample_wav_profile_xml_t *x = &slots[slot - 1];
        char current[4096];
        int current_loop = 0;
        int used = veejay_audio_sync_wav_profile_get(veejay_info, slot, &current_loop, current, sizeof(current));

        if(load_mode == SAMPLE_LOAD_APPEND) {
            if(!x->listed)
                continue;
            if(used) {
                if(strcmp(current, x->path) != 0)
                    veejay_msg(VEEJAY_MSG_WARNING,
                               "WAV profile slot %d keeps '%s'; the appended sample list uses '%s'",
                               slot, current, x->path);
                continue;
            }
        }

        if(!x->listed) {
            if(used && load_mode == SAMPLE_LOAD_REPLACE)
                veejay_audio_sync_wav_profile_clear(veejay_info, slot);
            continue;
        }

        if(used && current_loop == x->loop && strcmp(current, x->path) == 0)
            continue;

        if(veejay_audio_sync_wav_profile_set(veejay_info, slot, x->path, x->loop) < 0) {
            veejay_msg(VEEJAY_MSG_WARNING,
                       "WAV profile slot %d from the sample list is unavailable: '%s'%s",
                       slot, x->path,
                       (used && load_mode != SAMPLE_LOAD_REPLACE) ? "; the slot keeps its file" : "");
            if(used && load_mode == SAMPLE_LOAD_REPLACE)
                veejay_audio_sync_wav_profile_clear(veejay_info, slot);
        }
    }
}

static void FreeWavProfiles(sample_wav_profile_xml_t *slots)
{
    for(int slot = 0; slot < VJ_AUDIO_SYNC_WAV_PROFILES; slot++) {
        if(slots[slot].path)
            free(slots[slot].path);
        slots[slot].path = NULL;
        slots[slot].listed = 0;
    }
}
#endif

int sample_readFromFile(char *sampleFile, void *vp, void *seq, void *font, void *el, int *id, int *mode, SampleLoadMode load_mode)
{
    xmlDocPtr doc;
    xmlNodePtr cur;
    sample_info *skel;

    doc = read_xml_with_retry(sampleFile);
    if (!doc) return 0;

    int start_at = 0;

    if (load_mode == SAMPLE_LOAD_APPEND) {
        start_at = sample_size();
        if (start_at <= 0) start_at = 0;

        if (start_at != 0) {
            veejay_msg(VEEJAY_MSG_INFO, "Merging %s into current samplelist, auto number starts at %d", sampleFile, start_at);
        }
    }

    cur = xmlDocGetRootElement(doc);
    if (cur == NULL) {
        veejay_msg(VEEJAY_MSG_ERROR,"Empty samplelist. Nothing to do.\n");
        xmlFreeDoc(doc);
        return 0;
    }

    if (xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_SAMPLES)) {
        veejay_msg(VEEJAY_MSG_ERROR, "This is not a samplelist: %s", XMLTAG_SAMPLES);
        xmlFreeDoc(doc);
        return 0;
    }

    cur = cur->xmlChildrenNode;

    int desired_pm = -1;
    int desired_id = -1;
    int desired_seq_bank = 0;
    char *desired_pattern_format = NULL;
    char *desired_pattern_data = NULL;
    unsigned int desired_pattern_revision = 0;
    int saw_pattern_data = 0;
#ifdef HAVE_JACK
    sample_wav_profile_xml_t wav_profiles[VJ_AUDIO_SYNC_WAV_PROFILES];
    int saw_wav_profiles = 0;

    memset(wav_profiles, 0, sizeof(wav_profiles));
#endif

    while (cur != NULL)
    {
        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_SAMPLE)) {
            skel = sample_skeleton_new(0, 1);
            if (skel == NULL) {
                cur = cur->next;
                continue;
            }

            void *d = vj_font_get_dict(font);

            xmlNodePtr subs = ParseSample(doc, cur->xmlChildrenNode, skel, el, font, start_at, vp, *id, load_mode);
            if (subs) {
                LoadSubtitles(skel, sampleFile, font);
                vj_font_xml_unpack(doc, subs, font);
            }
    
            vj_font_set_dict(font, d);
        }

        if(!xmlStrcmp(cur->name, (const xmlChar *) "server_origin")) {
            if(veejay_info && !veejay_info->is_master &&
               veejay_info->master_origin == NULL &&
               !veejay_info->master_origin_explicit) {
                veejay_info->master_origin = get_xml_str( doc, cur);
                veejay_msg(VEEJAY_MSG_INFO, "Master origin is %s", veejay_info->master_origin);
            }
        }

        if(!xmlStrcmp(cur->name, (const xmlChar*) "server_port"))  {
            if(veejay_info && !veejay_info->is_master &&
               !veejay_info->master_origin_explicit) {
                veejay_info->master_origin_port = get_xml_int(doc, cur);
            }
        }

        if (!xmlStrcmp(cur->name, (const xmlChar*) "CURRENT")) {
            LoadCurrentPlaying(doc, cur->xmlChildrenNode, &desired_id, &desired_pm);
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) "SEQUENCE_ACTIVE_BANK")) {
            desired_seq_bank = get_xml_int(doc, cur);
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) "SEQUENCE")) {
            LoadSequences(doc, cur->xmlChildrenNode, seq, start_at);
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_VIMS_PATTERN_FORMAT)) {
            if(desired_pattern_format)
                free(desired_pattern_format);
            desired_pattern_format = get_xml_str(doc, cur);
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_VIMS_PATTERN_REVISION)) {
            desired_pattern_revision = (unsigned int)get_xml_int(doc, cur);
        }

        if (!xmlStrcmp(cur->name, (const xmlChar *) XMLTAG_VIMS_PATTERN_DATA)) {
            if(desired_pattern_data)
                free(desired_pattern_data);
            desired_pattern_data = get_xml_str(doc, cur);
            saw_pattern_data = 1;
        }

        if (!xmlStrcmp(cur->name, (const xmlChar*) "stream")) {
            tagParseStreamFX(sampleFile, doc, cur->xmlChildrenNode, font, vp, load_mode);
        }

#ifdef HAVE_JACK
        if (!xmlStrcmp(cur->name, (const xmlChar*) XMLTAG_AUDIO_SYNC_WAV_PROFILES)) {
            LoadWavProfiles(doc, cur->xmlChildrenNode, wav_profiles);
            saw_wav_profiles = 1;
        }
#endif

        cur = cur->next;
    }

#ifdef HAVE_JACK
    if(saw_wav_profiles)
        ApplyWavProfiles(wav_profiles, load_mode);
    FreeWavProfiles(wav_profiles);
#endif

    if(seq) {
        sequencer_t *sequencer = (sequencer_t*)seq;
        sampleadm_sequence_load_bank(sequencer, desired_seq_bank);

        if(load_mode != SAMPLE_LOAD_APPEND) {
            if(sequencer->vims_pattern_data) {
                free(sequencer->vims_pattern_data);
                sequencer->vims_pattern_data = NULL;
            }
            sequencer->vims_pattern_length = 0;

            if(desired_pattern_format && desired_pattern_format[0]) {
                snprintf(sequencer->vims_pattern_format,
                         sizeof(sequencer->vims_pattern_format),
                         "%s",
                         desired_pattern_format);
            }
            else {
                snprintf(sequencer->vims_pattern_format,
                         sizeof(sequencer->vims_pattern_format),
                         "%s",
                         "gvr-vims-pattern-b64-v1");
            }

            if(saw_pattern_data && desired_pattern_data) {
                size_t pattern_len = strnlen(desired_pattern_data,
                                             VJ_SEQUENCE_PATTERN_DATA_MAX + 1);
                if(pattern_len <= VJ_SEQUENCE_PATTERN_DATA_MAX &&
                   sampleadm_vims_pattern_payload_valid(desired_pattern_data, pattern_len)) {
                    sequencer->vims_pattern_data = (char*)vj_malloc(pattern_len + 1);
                    if(sequencer->vims_pattern_data) {
                        if(pattern_len > 0)
                            veejay_memcpy(sequencer->vims_pattern_data,
                                          desired_pattern_data,
                                          pattern_len);
                        sequencer->vims_pattern_data[pattern_len] = '\0';
                        sequencer->vims_pattern_length = pattern_len;
                    }
                }
                else {
                    veejay_msg(VEEJAY_MSG_WARNING,
                               "Ignoring invalid or oversized VIMS pattern document in samplelist");
                }
            }

            sequencer->vims_pattern_revision = desired_pattern_revision;
            if(sequencer->vims_pattern_revision == 0 &&
               sequencer->vims_pattern_length > 0)
                sequencer->vims_pattern_revision = 1;
        }
        else if(saw_pattern_data) {
            veejay_msg(VEEJAY_MSG_WARNING,
                       "Ignoring appended samplelist VIMS pattern document");
        }
    }

    if(desired_pattern_format)
        free(desired_pattern_format);
    if(desired_pattern_data)
        free(desired_pattern_data);

    if (desired_id > 0 && desired_pm >= 0) {
        if (desired_pm == 0 && sample_exists(desired_id)) {
            *id = desired_id;
            *mode = desired_pm;
        }
        else if (desired_pm > 0 && vj_tag_exists(desired_id)) {
            *id = desired_id;
            *mode = desired_pm;
        }
    }

    xmlFreeDoc(doc);

    sample_sanity_scan();
    vj_tag_sanity_scan();

    return 1;
}

void CreateArguments(xmlNodePtr node, int *arg, int argcount)
{
    int i;
    for (i = 0; i < argcount; i++) {
        put_xml_int( node, XMLTAG_ARGUMENT, arg[i] );
    }
}

void    CreateKeys( xmlNodePtr node, int argcount, void *port )
{
    int i;
    for( i = 0; i < argcount ; i++ )
    {
        xmlNodePtr childnode = xmlNewChild(node, NULL, (const xmlChar*) "KEYFRAMES", NULL);
        keyframe_xml_pack( childnode, port, i );
    }
}

void CreateEffect(xmlNodePtr node, sample_eff_chain * effect, int position)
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
    CreateArguments(childnode, effect->arg, vje_get_num_params(effect->effect_id));

    if( effect->kf != NULL ) {
     childnode = xmlNewChild(node,NULL,(const xmlChar*) "ANIM", NULL );
     CreateKeys( childnode, vje_get_num_params(effect->effect_id), effect->kf );
    }
}


void CreateEffects(xmlNodePtr node, sample_eff_chain ** effects)
{
    int i;
    xmlNodePtr childnode;

    for (i = 0; i < SAMPLE_MAX_EFFECTS; i++) {
        if (effects[i]->effect_id != -1) {
            childnode = xmlNewChild(node, NULL, (const xmlChar *) XMLTAG_EFFECT, NULL);
            CreateEffect(childnode, effects[i], i);
        }
    }
}

static void SaveSequenceBank(xmlNodePtr root, sequencer_t *s, int bank)
{
    xmlNodePtr node;
    seq_sample_t *samples;
    int current;
    unsigned int revision;

    if(!sampleadm_sequence_bank_valid(bank))
        return;

    node = xmlNewChild(root, NULL, (const xmlChar*) "SEQUENCE", NULL);

    if(bank == s->active_bank) {
        samples = s->samples;
        current = s->current;
        revision = s->banks[bank].revision;
    }
    else {
        samples = s->banks[bank].samples;
        current = s->banks[bank].current;
        revision = s->banks[bank].revision;
    }

    put_xml_int(node, "BANK", bank);
    put_xml_int(node, "CURRENT", current);
    put_xml_int(node, "REVISION", (int)revision);

    for(int i = 0; i < MAX_SEQUENCES; i++) {
        put_xml_int(node, "TYPE", samples[i].type);
        put_xml_int(node, "SEQ_ID", samples[i].sample_id);
    }
}

static void SaveSequences( xmlNodePtr root, void *seq )
{
    sequencer_t *s = (sequencer_t*) seq;

    sampleadm_sequence_store_active_bank(s);

    put_xml_int(root, "SEQUENCE_ACTIVE_BANK", s->active_bank);

    put_xml_str(root,
                XMLTAG_VIMS_PATTERN_FORMAT,
                s->vims_pattern_format[0] ? s->vims_pattern_format : "gvr-vims-pattern-b64-v1");
    put_xml_int(root,
                XMLTAG_VIMS_PATTERN_REVISION,
                (int)s->vims_pattern_revision);
    put_xml_str(root,
                XMLTAG_VIMS_PATTERN_DATA,
                s->vims_pattern_data ? s->vims_pattern_data : "");

    for(int bank = 0; bank < VJ_SEQUENCE_BANKS; bank++)
        SaveSequenceBank(root, s, bank);
}

static void SaveCurrentPlaying( xmlNodePtr node, int id, int mode )
{
    put_xml_int( node, "PLAYING_ID", id );
    put_xml_int( node, "PLAYING_MODE", mode );
}

void CreateSample(xmlNodePtr node, sample_info * sample, void *font)
{
    xmlNodePtr childnode;

    put_xml_int( node, XMLTAG_SAMPLEID, sample->sample_id );
    put_xml_int( node, XMLTAG_CHAIN_ENABLED, sample->effect_toggle );

    if(sample->edit_list_file)
    {
        put_xml_str( node, XMLTAG_EDIT_LIST_FILE, sample->edit_list_file );
    }

    put_xml_str( node, XMLTAG_SAMPLEDESCR, sample->descr );
    put_xml_int( node, XMLTAG_FIRSTFRAME, sample->first_frame );
    put_xml_int( node, XMLTAG_LASTFRAME, sample->last_frame );
    put_xml_int( node, XMLTAG_SPEED, sample->speed );
    put_xml_int( node, XMLTAG_FRAMEDUP, sample->dup );
    put_xml_int( node, XMLTAG_LOOPTYPE, sample->looptype );
    if(sample->slow_mode != SAMPLE_SLOW_MODE_BLEND)
        put_xml_int( node, XMLTAG_SLOWMODE, sample->slow_mode );
    put_xml_int( node, XMLTAG_MAXLOOPS, sample->max_loops );
    put_xml_int( node, XMLTAG_NEXTSAMPLE, sample->next_sample_id );
    put_xml_int( node, XMLTAG_DEPTH, sample->depth );
    put_xml_int( node, XMLTAG_PLAYMODE, sample->playmode );
    put_xml_int( node, XMLTAG_VOL, sample->audio_volume );
    if(sample->audio_sync_source != SAMPLE_AUDIO_SYNC_SOURCE_ORIGINAL && sample->audio_sync_mode != SAMPLE_AUDIO_SYNC_OFF) {
        put_xml_int( node, XMLTAG_AUDIO_SYNC_SOURCE, sample->audio_sync_source );
        put_xml_int( node, XMLTAG_AUDIO_SYNC_PROFILE, sample->audio_sync_profile );
        put_xml_int( node, XMLTAG_AUDIO_SYNC_MODE, sample->audio_sync_mode );
        put_xml_int( node, XMLTAG_AUDIO_SYNC_VIDEO_ANCHOR, sample->audio_sync_video_anchor );
        put_xml_int( node, XMLTAG_AUDIO_SYNC_WAV_ANCHOR_MS, sample->audio_sync_wav_anchor_ms );
        put_xml_int( node, XMLTAG_AUDIO_SYNC_LOCK_DELTA_FRAMES, sample->audio_sync_lock_delta_frames );
        put_xml_int( node, XMLTAG_AUDIO_SYNC_LOCK_CONFIDENCE, sample->audio_sync_lock_confidence );
    }
    put_xml_int( node, XMLTAG_MARKERSTART, sample->marker_start );
    put_xml_int( node, XMLTAG_MARKEREND, sample->marker_end );
    put_xml_int( node, XMLTAG_FADER_ACTIVE, sample->fader_active );
    put_xml_int( node, XMLTAG_FADE_METHOD, sample->fade_method );
    put_xml_int( node, XMLTAG_FADE_ALPHA, sample->fade_alpha );
    put_xml_int( node, XMLTAG_FADE_ENTRY, sample->fade_entry );
    put_xml_int( node, XMLTAG_FADE_KF_STATUS, sample->fade_kf_status );
    put_xml_int( node, XMLTAG_FADE_KF_TYPE, sample->fade_kf_type );
    put_xml_int( node, XMLTAG_FADE_KF_AUDIO_MODE, sample->fade_kf_audio_mode );
    put_xml_int( node, XMLTAG_FADE_KF_AUDIO_SOURCE, sample->fade_kf_audio_source );
    put_xml_int( node, XMLTAG_FADE_KF_AUDIO_AMOUNT, sample->fade_kf_audio_amount );
    vj_fx_transport_xml_save( node, &sample->fx_transport );
    if(sample->fade_kf) {
        xmlNodePtr fade_anim = xmlNewChild(node, NULL, (const xmlChar*) XMLTAG_FADE_KF_ANIM, NULL);
        xmlNodePtr fade_key = xmlNewChild(fade_anim, NULL, (const xmlChar*) "KEYFRAMES", NULL);
        keyframe_xml_pack(fade_key, sample->fade_kf, VJ_KF_PARAM_CHAIN_OPACITY);
    }
    put_xml_int( node, XMLTAG_FADER_INC, sample->fader_inc );
    put_xml_int( node, XMLTAG_FADER_VAL, sample->fader_val );
    put_xml_int( node, XMLTAG_FADER_DIRECTION, sample->fader_direction );
    put_xml_int( node, XMLTAG_LASTENTRY, sample->selected_entry );
    put_xml_int( node, XMLTAG_TRANSITION_SHAPE, sample->transition_shape);
    put_xml_int( node, XMLTAG_TRANSITION_ACTIVE, sample->transition_active);
    put_xml_int( node, XMLTAG_TRANSITION_LENGTH, sample->transition_length);
    put_xml_int( node, XMLTAG_LOOP_STAT, sample->loop_stat);
    put_xml_int( node, XMLTAG_LOOP_STAT_STOP, sample->loop_stat_stop);
    put_xml_int( node, XMLTAG_LOOP_PP, sample->loop_pp);
    put_xml_int( node, XMLTAG_LOOP_PERIODS, sample->loop_periods);
    put_xml_int( node, XMLTAG_LOOP_DEC, sample->loop_dec);

    put_xml_int( node, "subrender", sample->subrender );
	put_xml_int( node, "loop_stat_stop", sample->loop_stat_stop);

    vj_font_xml_pack( node, font );

    childnode = xmlNewChild(node, NULL, (const xmlChar *) XMLTAG_EFFECTS, NULL);
    CreateEffects(childnode, sample->effect_chain);

	childnode = xmlNewChild(node, NULL, (const xmlChar*) XMLTAG_MACRO, NULL );
	vj_macro_store( sample->macro, childnode );
} 

/****************************************************************************************************
 *
 * sample_writeToFile( filename )
 *
 * writes all sample info to a file. 
 *
 ****************************************************************************************************/
static  int sample_write_edl(sample_info *sample)
{
    editlist *edl = sample->edit_list;
    if(edl)
    {
        if(vj_el_write_editlist( sample->edit_list_file,
            sample->first_frame,
            sample->last_frame,
            edl ))
            veejay_msg(VEEJAY_MSG_DEBUG, "Saved EDL '%s' of sample %d",
                sample->edit_list_file, sample->sample_id );
        return 1;
    }
    else
    {
        veejay_msg(VEEJAY_MSG_ERROR, "Sample %d has no EDL", sample->sample_id );
    }
    return 0;
}

static void WriteSubtitles( sample_info *next_sample, void *font, char *file )
{
    char tmp[PATH_MAX];

    if(!next_sample || !file)
        return;

    int n = snprintf(tmp, sizeof(tmp), "%s-SUB-%d.srt", file, next_sample->sample_id);
    if(n < 0 || n >= (int)sizeof(tmp)) {
        veejay_msg(VEEJAY_MSG_WARNING,
            "Subtitle sidecar path too long for sample %d", next_sample->sample_id);
        return;
    }

    void *d = vj_font_get_dict( font );

    vj_font_set_dict( font, next_sample->dict );

    vj_font_save_srt( font, tmp );

    vj_font_set_dict( font, d );
}

static char watched_samplelist_path_[PATH_MAX] = { 0 };

static int sample_split_path(const char *path, char *dir, size_t dir_len, char *base, size_t base_len)
{
    if(!path || !path[0] || !dir || !base || dir_len == 0 || base_len == 0)
        return 0;

    const char *slash = strrchr(path, '/');
    if(slash) {
        size_t n = (size_t)(slash - path);
        const char *name = slash + 1;

        if(!name[0] || strlen(name) >= base_len)
            return 0;

        if(n == 0) {
            if(dir_len < 2)
                return 0;
            dir[0] = '/';
            dir[1] = '\0';
        }
        else {
            if(n >= dir_len)
                return 0;
            memcpy(dir, path, n);
            dir[n] = '\0';
        }

        snprintf(base, base_len, "%s", name);
        return 1;
    }

    if(strlen(path) >= base_len || dir_len < 2)
        return 0;

    snprintf(dir, dir_len, ".");
    snprintf(base, base_len, "%s", path);
    return 1;
}

static int sample_same_path(const char *a, const char *b)
{
    char ra[PATH_MAX];
    char rb[PATH_MAX];

    if(!a || !b || !a[0] || !b[0])
        return 0;

    if(realpath(a, ra) && realpath(b, rb))
        return strcmp(ra, rb) == 0;

    return strcmp(a, b) == 0;
}

static int sample_is_watched_samplelist(const char *path)
{
    return sample_same_path(path, watched_samplelist_path_);
}

static void sample_fsync_dir(const char *dir)
{
    int dfd = open(dir, O_DIRECTORY | O_RDONLY);
    if (dfd >= 0) {
        fsync(dfd);
        close(dfd);
    }
}

int write_xml_atomic(const char *path, xmlDocPtr doc)
{
    char dir[PATH_MAX];
    char base[NAME_MAX + 1];
    char tmp[PATH_MAX];

    if(!doc || !sample_split_path(path, dir, sizeof(dir), base, sizeof(base)))
        return 0;

    int n = snprintf(tmp, sizeof(tmp), "%s/.%s.tmp.%ld.XXXXXX",
                     dir, base, (long)getpid());
    if(n < 0 || n >= (int)sizeof(tmp))
        return 0;

    int fd = mkstemp(tmp);
    if (fd < 0)
        return 0;

    if (fchmod(fd, S_IRUSR | S_IWUSR | S_IRGRP) != 0) {
        close(fd);
        unlink(tmp);
        return 0;
    }

    xmlSaveCtxtPtr ctxt = xmlSaveToFd(fd, "UTF-8", XML_SAVE_FORMAT);
    if (!ctxt) {
        close(fd);
        unlink(tmp);
        return 0;
    }

    if (xmlSaveDoc(ctxt, doc) < 0) {
        xmlSaveClose(ctxt);
        close(fd);
        unlink(tmp);
        return 0;
    }

    if (xmlSaveClose(ctxt) < 0) {
        close(fd);
        unlink(tmp);
        return 0;
    }

    if (fsync(fd) != 0) {
        close(fd);
        unlink(tmp);
        return 0;
    }

    if (close(fd) != 0) {
        unlink(tmp);
        return 0;
    }

    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return 0;
    }

    sample_fsync_dir(dir);
    return 1;
}

int sample_writeToFile(char *sampleFile, void *vp,void *seq, void *font, int id, int mode)
{
    int i;
    xmlChar *version;
    sample_info *next_sample;
    xmlDocPtr doc;
    xmlNodePtr rootnode, childnode;

    if(veejay_info && veejay_info->is_master && sample_is_watched_samplelist(sampleFile)) {
        veejay_msg(VEEJAY_MSG_WARNING,
            "Refusing to sync-save watched samplelist '%s' from master; connect the client to the preview/editor instance",
            sampleFile ? sampleFile : "(null)");
        return 0;
    }

    version = xmlCharStrdup("1.0");
    doc = xmlNewDoc(version);
    rootnode = xmlNewDocNode(doc, NULL, (const xmlChar *) XMLTAG_SAMPLES, NULL);
    xmlDocSetRootElement(doc, rootnode);

    if(veejay_info != NULL) {
        if(veejay_info->is_master && veejay_info->server_origin) {
            put_xml_str( rootnode, "server_origin", veejay_info->server_origin );
            put_xml_int( rootnode, "server_port", veejay_info->uc->port);
        }
        else if(!veejay_info->is_master && veejay_info->master_origin) {
            put_xml_str( rootnode, "server_origin", veejay_info->master_origin );
            put_xml_int( rootnode, "server_port", veejay_info->master_origin_port);
        }
    }

    if( veejay_info != NULL ) {
        put_xml_int( rootnode, "video_width", veejay_info->edit_list->video_width);
        put_xml_int( rootnode, "video_height", veejay_info->edit_list->video_height);
        put_xml_float( rootnode, "video_fps", veejay_info->edit_list->video_fps);
        put_xml_int( rootnode, "audio_rate", veejay_info->edit_list->audio_rate);
        put_xml_int( rootnode, "audio_channels", veejay_info->edit_list->audio_chans);
        put_xml_int( rootnode, "audio_bits", veejay_info->edit_list->audio_bits);
    }

    SaveSequences( rootnode, seq );
#ifdef HAVE_JACK
    SaveWavProfiles( rootnode );
#endif
  
    childnode = xmlNewChild( rootnode, NULL, (const xmlChar*) "CURRENT" , NULL );
    
    SaveCurrentPlaying( childnode , id, mode );

    int n= sample_highest();
    for (i = 1; i <= n; i++) {
        next_sample = sample_get(i);
        if (next_sample) {
            if(sample_write_edl( next_sample ))
                veejay_msg(VEEJAY_MSG_DEBUG ,"Saved sample %d EDL '%s'", next_sample->sample_id,next_sample->edit_list_file );  
          
            childnode = xmlNewChild(rootnode, NULL, (const xmlChar *) XMLTAG_SAMPLE, NULL);

            WriteSubtitles( next_sample,font, sampleFile );

            CreateSample(childnode, next_sample, font);
        }
    }

    int max = vj_tag_highest_valid_id();
    i = 0; 
    for( i = 1; i <= max; i ++ )
    {
        if (!vj_tag_exists(i)) continue;
        childnode = xmlNewChild(rootnode,NULL,(const xmlChar*) "stream", NULL );
        tag_writeStream( sampleFile, i, childnode, font ,vp);
    }

    int watched_output = sample_is_watched_samplelist(sampleFile);
    if(watched_output)
        sample_watch_suppress_next();

    int ok = write_xml_atomic(sampleFile, doc);
    if(watched_output && !ok)
        sample_watch_enable_events();
    xmlFreeDoc(doc);
    xmlFree(version);

    return ok;
}

#define EVENT_BUF_LEN (1024 * (sizeof(struct inotify_event) + NAME_MAX + 1))

typedef struct {
    char filepath[PATH_MAX];
    void *vp, *seq, *font, *el;
    int id, mode;
} WatcherContext;

static WatcherContext global_ctx;
static volatile int needs_reload = 0;

static pthread_t active_thread = 0;
static volatile int watcher_running = 0;

static volatile int suppress_reload = 0;

void sample_watch_suppress_next(void) {
    atomic_store_int(&suppress_reload, 1);
}

void sample_watch_enable_events(void) {
    atomic_store_int(&suppress_reload, 0);
}


static void* watcher_thread_func(void* arg) {

    (void)arg;

    WatcherContext ctx = global_ctx;

    char dir_path[PATH_MAX];
    char target_file[NAME_MAX + 1];

    if(!sample_split_path(ctx.filepath, dir_path, sizeof(dir_path),
                          target_file, sizeof(target_file))) {
        atomic_store_int(&watcher_running, 0);
        return NULL;
    }

    int fd = inotify_init1(IN_NONBLOCK);
    if (fd < 0) {
        atomic_store_int(&watcher_running, 0);
        return NULL;
    }

    int wd = inotify_add_watch(fd, dir_path, IN_CLOSE_WRITE | IN_MOVED_TO);
    if (wd < 0) {
        close(fd);
        atomic_store_int(&watcher_running, 0);
        return NULL;
    }

    char buffer[EVENT_BUF_LEN];

    while (atomic_load_int(&watcher_running)) {

        ssize_t length = read(fd, buffer, sizeof(buffer));

        if (length < 0) {
            if(errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
                break;
            sample_sleep_us(10000);
            continue;
        }

        ssize_t i = 0;

        while (i + (ssize_t)sizeof(struct inotify_event) <= length) {

            struct inotify_event *event = (struct inotify_event *)&buffer[i];
            size_t event_size = sizeof(struct inotify_event) + event->len;

            if (i + (ssize_t)event_size > length)
                break;

            if (event->len > 0 && strcmp(event->name, target_file) == 0) {

                if (atomic_exchange_int(&suppress_reload, 0) == 1) {
                    veejay_msg(VEEJAY_MSG_INFO,
                        "Suppressed self-generated event for %s", target_file);
                } else {
                    sample_sleep_us(100000);
                    atomic_store_int(&needs_reload, 1);
                }
            }

            i += (ssize_t)event_size;
        }
    }

    inotify_rm_watch(fd, wd);
    close(fd);
    atomic_store_int(&watcher_running, 0);
    return NULL;
}

void sample_watch_stop(void)
{
    if (active_thread != 0) {
        atomic_store_int(&watcher_running, 0);
        pthread_join(active_thread, NULL);
        active_thread = 0;
    }

    atomic_store_int(&needs_reload, 0);
    atomic_store_int(&suppress_reload, 0);
    watched_samplelist_path_[0] = '\0';
    global_ctx.filepath[0] = '\0';
}

static void start_watcher_thread() {

    if (active_thread != 0) {
        atomic_store_int(&watcher_running, 0);
        pthread_join(active_thread, NULL);
        active_thread = 0;
    }

    atomic_store_int(&needs_reload, 0);
    atomic_store_int(&suppress_reload, 0);
    atomic_store_int(&watcher_running, 1);
    if (pthread_create(&active_thread, NULL, watcher_thread_func, NULL) != 0) {
        atomic_store_int(&watcher_running, 0);
        active_thread = 0;
    }
}

int sample_open_and_watch(const char *path,
                         void *vp, void *seq, void *font,
                         void *el, int *id, int *mode) {

    int loaded_id = id ? *id : 0;
    int loaded_mode = mode ? *mode : 0;

    if(!path || snprintf(global_ctx.filepath, sizeof(global_ctx.filepath), "%s", path) >= (int)sizeof(global_ctx.filepath))
        return 0;
    if(snprintf(watched_samplelist_path_, sizeof(watched_samplelist_path_), "%s", path) >= (int)sizeof(watched_samplelist_path_))
        return 0;

    global_ctx.vp = vp;
    global_ctx.seq = seq;
    global_ctx.font = font;
    global_ctx.el = el;
    global_ctx.id = loaded_id;
    global_ctx.mode = loaded_mode;

    if (!sample_readFromFile(global_ctx.filepath,
                             vp, seq, font, el, &loaded_id, &loaded_mode,
                             SAMPLE_LOAD_UPDATE)) {
        return 0;
    }

    global_ctx.id = loaded_id;
    global_ctx.mode = loaded_mode;

    if(id)
        *id = loaded_id;
    if(mode)
        *mode = loaded_mode;

    start_watcher_thread();
    return 1;
}

void sample_watch_list(void) {

    if (atomic_exchange_int(&needs_reload, 0) == 1) {

        WatcherContext ctx = global_ctx;
        int loaded_id = ctx.id;
        int loaded_mode = ctx.mode;

        if(veejay_info && veejay_info->uc) {
            loaded_id = veejay_info->uc->sample_id;
            loaded_mode = veejay_info->uc->playback_mode;
        }

        veejay_msg(VEEJAY_MSG_INFO, "Samplelist change detected on %s instance! Reloading: %s",
                   (veejay_info && veejay_info->is_master) ? "master" : "preview/editor",
                   ctx.filepath);

        for (int i = 0; i < 5; i++) {
            if (sample_readFromFile(ctx.filepath,
                                    ctx.vp, ctx.seq,
                                    ctx.font, ctx.el,
                                    &loaded_id, &loaded_mode,
                                    SAMPLE_LOAD_UPDATE)) {
                global_ctx.id = loaded_id;
                global_ctx.mode = loaded_mode;
                if(veejay_info && veejay_info->uc) {
                    veejay_info->uc->sample_id = loaded_id;
                    veejay_info->uc->playback_mode = loaded_mode;
                }
                return;
            }
            sample_sleep_us(200);
        }
    }
}

#endif
