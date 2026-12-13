/* veejay - Linux VeeJay
 * 	     (C) 2002-2005 Niels Elburg <nwelburg@gmail.com> 
 *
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
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <veejaycore/vevo.h>
#include <libveejay/vj-event.h>
#include <veejaycore/vims.h>

#ifndef VIMS_EDITLIST_MOVE_RANGE
#define VIMS_EDITLIST_MOVE_RANGE 454
#endif
#include <libveejay/vevo.h>
#include <veejaycore/libvevo.h>
#include <veejaycore/vj-msg.h>
#include <veejaycore/vjmem.h>

#define MAX_INDEX 1024


#define VIMS_DEFAULT_ARG_MAX 16

#define VIMS_REQUIRE_ALL_PARAMS (1<<0)			/* all params needed */
#define VIMS_DONT_PARSE_PARAMS (1<<1)		/* dont parse arguments */
#define VIMS_LONG_PARAMS (1<<3)				/* long string arguments (bundle, plugin) */
#define VIMS_ALLOW_ANY (1<<4)				/* use defaults when optional arguments are not given */	
#define	livido_port_t vevo_port_t

#define	SAMPLE_ID_HELP	"Sample ID (0=current playing, -1=last created, > 0 = Sample ID)"
#define	STREAM_ID_HELP	"Stream ID (-1=last created, > 0 = Stream ID)"
#define	SAMPLE_STREAM_ID_HELP	"Sample or Stream ID (0=current playing, -1=last created, > 0 = ID)"

extern void vj_event_audio_sync_wav_profile_set(void *ptr, const char format[], va_list ap);
extern void vj_event_audio_sync_wav_profile_clear(void *ptr, const char format[], va_list ap);
extern void vj_event_sample_audio_sync_set(void *ptr, const char format[], va_list ap);
extern void vj_event_sample_audio_sync_clear(void *ptr, const char format[], va_list ap);
extern void vj_event_sample_audio_sync_rearm(void *ptr, const char format[], va_list ap);
extern void vj_event_sample_audio_sync_apply_lock(void *ptr, const char format[], va_list ap);
extern void vj_event_audio_sync_wav_slot_info(void *ptr, const char format[], va_list ap);
extern void vj_event_audio_sync_wav_peaks(void *ptr, const char format[], va_list ap);
extern void vj_event_sample_audio_peaks(void *ptr, const char format[], va_list ap);
extern void vj_event_audio_mux_wav(void *ptr, const char format[], va_list ap);
extern void vj_event_audio_mux_auto(void *ptr, const char format[], va_list ap);
extern void vj_event_el_move_range(void *ptr, const char format[], va_list ap);
static	vevo_port_t **index_map_ = NULL;
static  int *requires_id_map_ = NULL;

static inline int vj_event_vevo_valid_id(int id)
{
    return id >= 0 && id < MAX_INDEX && index_map_ != NULL && index_map_[id] != NULL;
}

static const char *vj_event_vevo_indexed_key(const char *const *lut,
                                             int lut_len,
                                             const char *prefix,
                                             int index,
                                             char *fallback,
                                             size_t fallback_len)
{
    if(index < 0)
        return NULL;

    if(index < lut_len)
        return lut[index];

    if(fallback_len == 0)
        return NULL;

    if(snprintf(fallback, fallback_len, "%s%d", prefix, index) < 0) {
        fallback[0] = '\0';
        return NULL;
    }

    return fallback;
}

static const char *vj_event_vevo_argument_key(int index, char *fallback, size_t fallback_len)
{
    static const char *const keys[] = {
        "argument_0", "argument_1", "argument_2", "argument_3",
        "argument_4", "argument_5", "argument_6", "argument_7",
        "argument_8", "argument_9", "argument_10", "argument_11",
        "argument_12", "argument_13", "argument_14", "argument_15"
    };

    return vj_event_vevo_indexed_key(keys,
                                     (int)(sizeof(keys) / sizeof(keys[0])),
                                     "argument_",
                                     index,
                                     fallback,
                                     fallback_len);
}

static const char *vj_event_vevo_help_key(int index, char *fallback, size_t fallback_len)
{
    static const char *const keys[] = {
        "help_0", "help_1", "help_2", "help_3",
        "help_4", "help_5", "help_6", "help_7",
        "help_8", "help_9", "help_10", "help_11",
        "help_12", "help_13", "help_14", "help_15"
    };

    return vj_event_vevo_indexed_key(keys,
                                     (int)(sizeof(keys) / sizeof(keys[0])),
                                     "help_",
                                     index,
                                     fallback,
                                     fallback_len);
}

/* define the function pointer to any event */
typedef void (*vevo_event)(void *ptr, const char format[], va_list ap);

void vj_event_get_sample_sequences_all(void *ptr, const char format[], va_list ap);
void vj_event_sequence_select(void *ptr, const char format[], va_list ap);
void vj_event_sequence_queue(void *ptr, const char format[], va_list ap);
void vj_event_sequence_copy(void *ptr, const char format[], va_list ap);
void vj_event_sequence_clear_all(void *ptr, const char format[], va_list ap);
void vj_event_sequence_timeline(void *ptr, const char format[], va_list ap);
void vj_event_sequence_pattern_get(void *ptr, const char format[], va_list ap);
void vj_event_sequence_pattern_set(void *ptr, const char format[], va_list ap);
void vj_event_sequence_pattern_clear(void *ptr, const char format[], va_list ap);
void vj_event_audio_beat_scratch_sensitivity(void *ptr, const char format[], va_list ap);
void vj_event_audio_beat_source_loss_pause(void *ptr, const char format[], va_list ap);
void vj_event_audio_beat_monitor_latency(void *ptr, const char format[], va_list ap);
void vj_event_audio_beat_fx_param(void *ptr, const char format[], va_list ap);
void vj_event_audio_mix_mode(void *ptr, const char format[], va_list ap);
void vj_event_audio_mix_crossfade(void *ptr, const char format[], va_list ap);
void vj_event_audio_master_dynamics(void *ptr, const char format[], va_list ap);
void vj_event_play_sync_start(void *ptr, const char format[], va_list ap);
void vj_event_multitrack_transition_take(void *ptr, const char format[], va_list ap);
void vj_event_play_sync_adjust(void *ptr, const char format[], va_list ap);



static	void		dump_event_stderr(vevo_port_t *event)
{
	char *fmt = NULL;
	char *name = NULL;	
	int  n_arg = 0;
 	int  vims_id = 0;
	char *param = NULL;
	int i;
	char keybuf[32];

	size_t len = vevo_property_element_size(event, "format", 0 );
	if(len > 0 )
	{
		fmt = vj_malloc(sizeof(char) * len);
		vevo_property_get( event, "format", 0, &fmt );
	}

	name = vj_malloc(sizeof(char) * vevo_property_element_size( event, "description", 0 ));
	vevo_property_get( event, "description", 0, &name );
	vevo_property_get( event, "arguments", 0, &n_arg );
	vevo_property_get( event, "vims_id", 0, &vims_id );

	veejay_msg(VEEJAY_MSG_INFO, "VIMS selector %03d\t'%s'", vims_id, name );  
	if(fmt)
		veejay_msg(VEEJAY_MSG_INFO, "\tFORMAT: '%s', where:", fmt );
	
	for( i = 0; i < n_arg; i ++ )
	{
		const char *key = vj_event_vevo_help_key(i, keybuf, sizeof(keybuf));
		if(!key)
			continue;
		size_t len2 = vevo_property_element_size( event, key, 0 );
		if(len2 > 0 )
		{
			param = vj_malloc(sizeof(char) * len2 );
			vevo_property_get( event, key, 0, &param );
			veejay_msg(VEEJAY_MSG_INFO,"\t\tArgument %d is %s", i, param );
			free(param);
		}
	}
	
    if(fmt)
        free(fmt);
    if(name)
        free(name);
}

static int	vj_event_vevo_list_size(void)
{
	int i;	
	int len =0;

    if(!index_map_) {
        return 0;
    }

	for ( i = 0; i < MAX_INDEX ;i ++ )
	{
		if( index_map_[i] != NULL )
		{
			char *name  = vj_event_vevo_get_event_name( i );
			char *format= vj_event_vevo_get_event_format( i ); 
			len += (name == NULL ?  0: strlen( name ));
			len += (format == NULL ? 0: strlen( format ));
			len += 12;	
			if(name) free(name);
			if(format)free(format);
		}
	}
	return len;
}

char	*vj_event_vevo_help_vims( int id, int n )
{
    char *help = NULL;
    char keybuf[32];

    if(!vj_event_vevo_valid_id(id) || n < 0)
        return NULL;

    const char *key = vj_event_vevo_help_key(n, keybuf, sizeof(keybuf));
    if(!key)
        return NULL;

    size_t len = vevo_property_element_size(index_map_[id], key, 0);
    if(len > 0) {
        help = (char*) vj_malloc(sizeof(char) * len);
        if(help && vevo_property_get(index_map_[id], key, 0, &help) != VEVO_NO_ERROR) {
            free(help);
            help = NULL;
        }
    }
    return help;
}

char *vj_event_vevo_list_serialize(void)
{
    int len = vj_event_vevo_list_size();
    size_t cap = (size_t) len + 6u;

    char *res = (char*) vj_calloc(sizeof(char) * cap);
    if (!res)
        return NULL;

    size_t off = 0;
    int n = snprintf(res, cap, "%05d", len);

    if (n < 0 || (size_t)n >= cap)
        return res;

    off = (size_t)n;

    if(!index_map_) {
        return res;
    }

    for (int i = 0; i < MAX_INDEX; i++)
    {
        if (index_map_[i] != NULL)
        {
            char *name   = vj_event_vevo_get_event_name(i);
            char *format = vj_event_vevo_get_event_format(i);

            int name_len = name   ? (int) strlen(name)   : 0;
            int fmt_len  = format ? (int) strlen(format) : 0;

            char tmp[16];
            n = snprintf(tmp, sizeof(tmp), "%04d%02d%03d%03d",
                         i,
                         vj_event_vevo_get_num_args(i),
                         fmt_len,
                         name_len);

            if (n > 0 && off + (size_t)n < cap) {
                memcpy(res + off, tmp, (size_t)n);
                off += (size_t)n;
            }

            if (format && fmt_len > 0 && off + (size_t)fmt_len < cap) {
                memcpy(res + off, format, (size_t)fmt_len);
                off += (size_t)fmt_len;
            }

            if (name && name_len > 0 && off + (size_t)name_len < cap) {
                memcpy(res + off, name, (size_t)name_len);
                off += (size_t)name_len;
            }

            if (name)
                free(name);
            if (format)
                free(format);
        }
    }

    res[off] = '\0';
    return res;
}

void	vj_event_vevo_inline_fire(void *super, int vims_id, const char *format, ... )
{
    va_list ap;
    void *func = NULL;

    if(!vj_event_vevo_valid_id(vims_id))
        return;

    va_start(ap, format);
    if(vevo_property_get(index_map_[vims_id], "function", 0, &func) == VEVO_NO_ERROR) {
        vevo_event f = (vevo_event) func;
        f(super, format, ap);
    }
    va_end(ap);
}

void		vj_event_vevo_inline_fire_default( void *super, int vims_id, const char *format )
{
	char keybuf[32];
	int i = 0;
	int n = 0;
	int dval[VIMS_DEFAULT_ARG_MAX];

	if(!vj_event_vevo_valid_id(vims_id))
	{
		veejay_msg(0, "No such event: %d", vims_id);
		return;
	}

	for(i = 0; i < VIMS_DEFAULT_ARG_MAX; i++)
		dval[i] = 0;

	vevo_property_get( index_map_[vims_id] , "arguments", 0, &n );

	if(n < 0)
		n = 0;

	if(n > VIMS_DEFAULT_ARG_MAX)
	{
		veejay_msg(0, "Too many default arguments for VIMS %d: %d", vims_id, n);
		return;
	}

	for(i = 0; i < n; i++)
	{
		const char *key = vj_event_vevo_argument_key(i, keybuf, sizeof(keybuf));
		if(key)
			vevo_property_get( index_map_[vims_id], key, 0, &dval[i] );
	}

	switch(n)
	{
		case 0:
			vj_event_vevo_inline_fire( super, vims_id, format );
			break;
		case 1:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0] );
			break;
		case 2:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1] );
			break;
		case 3:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2] );
			break;
		case 4:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3] );
			break;
		case 5:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3], &dval[4] );
			break;
		case 6:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3], &dval[4], &dval[5] );
			break;
		case 7:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3], &dval[4], &dval[5], &dval[6] );
			break;
		case 8:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3], &dval[4], &dval[5], &dval[6], &dval[7] );
			break;
		case 9:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3], &dval[4], &dval[5], &dval[6], &dval[7], &dval[8] );
			break;
		case 10:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3], &dval[4], &dval[5], &dval[6], &dval[7], &dval[8], &dval[9] );
			break;
		case 11:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3], &dval[4], &dval[5], &dval[6], &dval[7], &dval[8], &dval[9], &dval[10] );
			break;
		case 12:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3], &dval[4], &dval[5], &dval[6], &dval[7], &dval[8], &dval[9], &dval[10], &dval[11] );
			break;
		case 13:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3], &dval[4], &dval[5], &dval[6], &dval[7], &dval[8], &dval[9], &dval[10], &dval[11], &dval[12] );
			break;
		case 14:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3], &dval[4], &dval[5], &dval[6], &dval[7], &dval[8], &dval[9], &dval[10], &dval[11], &dval[12], &dval[13] );
			break;
		case 15:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3], &dval[4], &dval[5], &dval[6], &dval[7], &dval[8], &dval[9], &dval[10], &dval[11], &dval[12], &dval[13], &dval[14] );
			break;
		case 16:
			vj_event_vevo_inline_fire( super, vims_id, format, &dval[0], &dval[1], &dval[2], &dval[3], &dval[4], &dval[5], &dval[6], &dval[7], &dval[8], &dval[9], &dval[10], &dval[11], &dval[12], &dval[13], &dval[14], &dval[15] );
			break;
	}
}	

static vevo_port_t	*_new_event(
		const char *format,
		int vims_id,	
		const char *name,
		void *function,
		int n_arg,
		int flags,
		... )
{
	int n = 0;
	int it = 1;
	char param_name_buf[32];
	char descr_name_buf[32];

	vevo_port_t *p = (void*) vpn( VEVO_EVENT_PORT );
    if(!p) {
        return NULL;
    }

	if( format )
		vevo_property_set( p, "format", VEVO_ATOM_TYPE_STRING, 1, &format );
	else
		vevo_property_set( p, "format", VEVO_ATOM_TYPE_STRING, 0, NULL );

	vevo_property_set( p, "description", VEVO_ATOM_TYPE_STRING, 1, &name );
	vevo_property_set( p, "function", VEVO_ATOM_TYPE_VOIDPTR, 1,&function );
	vevo_property_set( p, "arguments", VEVO_ATOM_TYPE_INT, 1, &n_arg );
	vevo_property_set( p, "flags",	VEVO_ATOM_TYPE_INT, 1, &flags );
	vevo_property_set( p, "vims_id", VEVO_ATOM_TYPE_INT, 1, &vims_id );

	va_list ap;
	va_start(ap, flags);

	for( n = 0; n < n_arg ; n ++)
	{
		int dd   = 0;
		char *ds = NULL;

		const char *param_name = vj_event_vevo_argument_key(n, param_name_buf, sizeof(param_name_buf));
		const char *arg = va_arg( ap, const char*);
		char *descr = arg ? (char*) vj_strdup( arg ) : NULL;
		const char *descr_name = vj_event_vevo_help_key(n, descr_name_buf, sizeof(descr_name_buf));
		char fmtc = (format && format[it]) ? format[it] : 'd';
		
        if(!param_name || !descr_name) {
            if(fmtc == 'd')
                (void) va_arg( ap, int );
            else
                (void) va_arg( ap, char* );
            if(descr)
                free(descr);
            it += 3;
            continue;
        }

		if (fmtc == 'd')
		{
			dd = va_arg( ap, int );
			vevo_property_set( p, param_name, VEVO_ATOM_TYPE_INT,1, &dd );
		}
		else
		{
			ds = va_arg( ap, char*);
			if(!ds)
			 vevo_property_set( p, param_name, VEVO_ATOM_TYPE_STRING, 0, NULL );
			else
			 vevo_property_set( p, param_name, VEVO_ATOM_TYPE_STRING,1, &ds );
		}

		if(descr)
			vevo_property_set( p, descr_name, VEVO_ATOM_TYPE_STRING, 1,&descr );
		else
			vevo_property_set( p, descr_name, VEVO_ATOM_TYPE_STRING, 0,NULL );

		it += 3;

		if( descr )
			free( descr );
	}

	va_end(ap);

	return p;
}

void *		vj_event_vevo_get_event_function( int id )
{
    void *func = NULL;
    if(vj_event_vevo_valid_id(id))
        vevo_property_get(index_map_[id], "function", 0, &func);
    return func;
}

char	*vj_event_vevo_get_event_name( int id )
{
    char *descr = NULL;

    if(!vj_event_vevo_valid_id(id))
        return NULL;

    size_t len = vevo_property_element_size(index_map_[id], "description", 0);
    if(len > 0) {
        descr = (char*) vj_calloc(sizeof(char) * len);
        if(descr == NULL)
            return NULL;

        if(vevo_property_get(index_map_[id], "description", 0, &descr) != VEVO_NO_ERROR) {
            veejay_msg(0,"Error getting name of VIMS %d", id);
            free(descr);
            return NULL;
        }
    }
    return descr;
}
char	*vj_event_vevo_get_event_format( int id )
{
    char *fmt = NULL;

    if(!vj_event_vevo_valid_id(id))
        return NULL;

    size_t len = vevo_property_element_size(index_map_[id], "format", 0);
    if(len > 0) {
        fmt = (char*) vj_calloc(sizeof(char) * len);
        if(fmt == NULL)
            return NULL;

        if(vevo_property_get(index_map_[id], "format", 0, &fmt) != VEVO_NO_ERROR) {
            veejay_msg(0, "Error getting format specifier for VIMS %d", id);
            free(fmt);
            return NULL;
        }
    }
    return fmt;
}

int	vj_event_exists( int id )
{
    return vj_event_vevo_valid_id(id) ? 1 : 0;
}


int	vj_event_vevo_get_default_value(int id, int p)
{
	int n =0;
	if(!vj_event_vevo_valid_id(id))
		return 0;
	if(p < 0)
		return 0;
	char keybuf[32];
	const char *key = vj_event_vevo_argument_key(p, keybuf, sizeof(keybuf));
	if(!key)
		return 0;
	vevo_property_get(index_map_[id], key, 0, &n );
	return n;
}
int	vj_event_vevo_get_num_args(int id)
{
	if(!vj_event_vevo_valid_id(id))
		return 0;
	int n =0;
	vevo_property_get(index_map_[id], "arguments", 0, &n );
	return n;
}
int		vj_event_vevo_get_flags( int id )
{
	if(!vj_event_vevo_valid_id(id))
		return 0;
	int flags = 0;
	vevo_property_get( index_map_[id], "flags", 0, &flags );
	return flags;
}

int		vj_event_vevo_get_vims_id( int id )
{
	if(!vj_event_vevo_valid_id(id))
		return 0;
	int vims_id = 0;
	vevo_property_get( index_map_[id], "vims_id", 0, &vims_id );
	return vims_id;
}

void		vj_event_vevo_dump(void)
{
	int i;
	veejay_msg(VEEJAY_MSG_INFO, "\n\n" );
	veejay_msg(VEEJAY_MSG_INFO, "VIMS Syntax: '<selector>:<arguments>;'");
	veejay_msg(VEEJAY_MSG_INFO, "Use arguments according to FORMAT");
	veejay_msg(VEEJAY_MSG_INFO, "\n\n" );
	veejay_msg(VEEJAY_MSG_INFO, "FORMAT controls the arguments as in C printf. Interpreted sequences are:");
	veejay_msg(VEEJAY_MSG_INFO, "\t%%d\tinteger");
	veejay_msg(VEEJAY_MSG_INFO, "\t%%s\tstring");
	veejay_msg(VEEJAY_MSG_INFO, "\n\n" );
	
	for( i = 0; i < MAX_INDEX; i ++ )
	{
		if( index_map_[i] )
		{
			dump_event_stderr( index_map_[i] );
		}
	}
}

void		vj_event_vevo_free(void)
{
	unsigned int i;
	if( index_map_ ) {
		for( i = 0 ; i < MAX_INDEX  ; i ++ ) {
		  if( index_map_[i] ) vpf( index_map_[i] );
		}
		free(index_map_);
        index_map_ = NULL;
	}
    if(requires_id_map_) {
        free(requires_id_map_);
        requires_id_map_ = NULL;
    }
}	

void		vj_init_vevo_events(void)
{	
	index_map_ = (vevo_port_t**) vj_calloc(sizeof(vevo_port_t*) * MAX_INDEX );
	requires_id_map_ = (int*) vj_calloc(sizeof(int) * MAX_INDEX);

    index_map_[ VIMS_SET_TRANSITION ] = _new_event(
                "%d %d %d %d %d",
                VIMS_SET_TRANSITION,
                "Set shape transition when switching samples",
                vj_event_set_transition,
                5,
                VIMS_ALLOW_ANY,
                "Playback mode (0=sample,1=stream)",
                0,
                "Sample ID",
                0,
                "Transition Enabled (0=disabled,1=enabled)",
                0,
                "Transition Shape (0 .. MAX SHAPES)",
                0,
                "Transition Length (in frames)",
                0,
                NULL );

	index_map_[VIMS_VIDEO_PLAY_FORWARD] = _new_event(  
				NULL,
				VIMS_VIDEO_PLAY_FORWARD,
				"Play forward",
				vj_event_play_forward,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_VIDEO_PLAY_BACKWARD]	= 	_new_event(
				NULL,
				 VIMS_VIDEO_PLAY_BACKWARD,
				"Play backward",
				vj_event_play_reverse,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_VIDEO_PLAY_STOP]	=	_new_event(
				NULL,
				VIMS_VIDEO_PLAY_STOP,
				"Play stop",
				vj_event_play_stop,
				0,	
				VIMS_ALLOW_ANY,
				NULL );

    index_map_[VIMS_VIDEO_SYNC_START] = _new_event(
                "%d %d",
                VIMS_VIDEO_SYNC_START,
                "Arm synchronized playback start",
                vj_event_play_sync_start,
                2,
                VIMS_REQUIRE_ALL_PARAMS,
                "Unix epoch seconds",
                0,
                "Microseconds within the second",
                0,
                NULL );

    index_map_[VIMS_VIDEO_TRANSITION_TAKE] = _new_event(
                "%d %d %d %d",
                VIMS_VIDEO_TRANSITION_TAKE,
                "Transition the persistent A/B compositor output to a master or unicast video source",
                vj_event_multitrack_transition_take,
                4,
                VIMS_ALLOW_ANY,
                "Target unicast stream ID (0=master dry output)",
                0,
                "Duration in rendered frames (0=cut)",
                25,
                "Transition method (0=dissolve, 1=shape wipe)",
                VJ_MULTITRACK_TRANSITION_DISSOLVE,
                "Shape Wipe index (-1=random)",
                0,
                NULL );

    index_map_[VIMS_VIDEO_SYNC_ADJUST] = _new_event(
                "%d",
                VIMS_VIDEO_SYNC_ADJUST,
                "Apply one bounded frame correction on the next playback step",
                vj_event_play_sync_adjust,
                1,
                VIMS_REQUIRE_ALL_PARAMS,
                "Signed frame adjustment [-4,4]",
                0,
                NULL );

	index_map_[VIMS_VIDEO_SET_FREEZE]    =   _new_event(
				NULL,
				VIMS_VIDEO_SET_FREEZE,
				"Toggle final output freeze",
				vj_event_set_freeze,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	

	index_map_[VIMS_VIDEO_PLAY_STOP_ALL]	=	_new_event(
				NULL,
				VIMS_VIDEO_PLAY_STOP,
				"Play stop all samples",
				vj_event_play_stop_all,
				0,	
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_VIDEO_SKIP_FRAME]	=	_new_event(
				"%d",
				VIMS_VIDEO_SKIP_FRAME,
				"Skip N frames forward",
				vj_event_inc_frame,
				1,
				VIMS_ALLOW_ANY,
				"Number of frames", // param label
				1,		 // default
				NULL );

	index_map_[VIMS_SAMPLE_SKIP_FRAME]	=	_new_event(
				"%d %d",
				VIMS_SAMPLE_SKIP_FRAME,
				"Skip N frames forward or backward",
				vj_event_sample_skip_frame,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
                                SAMPLE_ID_HELP,
                                0,
                                "Increment value",
                                0,
                                NULL );

	index_map_[VIMS_VIDEO_PREV_FRAME]	=	_new_event(
				"%d",
				VIMS_VIDEO_PREV_FRAME,
				"Skip N frames backward",
				vj_event_dec_frame,
				1,
				VIMS_ALLOW_ANY,
				"Number of frames",
				1,
				NULL );

	index_map_[VIMS_VIDEO_SKIP_SECOND]	=	_new_event(
				"%d",
				VIMS_VIDEO_SKIP_SECOND,
				"Skip N seconds forward",
				vj_event_next_second,
				1,
				VIMS_ALLOW_ANY,
				"Number of seconds",
				1,
				NULL );

	index_map_[VIMS_VIDEO_PREV_SECOND]	=	_new_event(
				"%d",
				VIMS_VIDEO_PREV_SECOND,
				"Skip N seconds backward",
				vj_event_prev_second,
				1,
				VIMS_ALLOW_ANY,
				"Number of seconds",
				1,
				NULL );

	index_map_[VIMS_VIDEO_GOTO_START]	=	_new_event(
				NULL,
				VIMS_VIDEO_GOTO_START,
				"Go to starting position",
				vj_event_goto_start,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_VIDEO_GOTO_END]		=	_new_event(	
				NULL,
				VIMS_VIDEO_GOTO_END,
				"Go to ending position",
				vj_event_goto_end,
				0,
				VIMS_ALLOW_ANY,		
				NULL );

	index_map_[VIMS_VIDEO_SET_SPEEDK] 	= 	_new_event(
				"%d",
				VIMS_VIDEO_SET_SPEED,
				"Change trickplay speed depending on play direction",
				vj_event_play_speed_kb,
				1,
				VIMS_ALLOW_ANY,
				"Frame step",	
				1,	
				NULL );

	index_map_[VIMS_VIDEO_SET_SPEED] 	= 	_new_event(
				"%d",
				VIMS_VIDEO_SET_SPEED,
				"Change trickplay speed",
				vj_event_play_speed,
				1,
				VIMS_ALLOW_ANY,
				"Frame step",	
				1,	
				NULL );

	index_map_[VIMS_VIDEO_SET_SLOW] 	= 	_new_event(
				"%d",
				VIMS_VIDEO_SET_SLOW,
				"Change frameduplication",
				vj_event_play_slow,
				1,
				VIMS_ALLOW_ANY,
				"Frame repeat",
				0,
				NULL );

	index_map_[VIMS_VIDEO_SET_FRAME]	= 	_new_event(
				"%d",
				VIMS_VIDEO_SET_FRAME,
				"Set current frame number",
				vj_event_set_frame,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Frame number",
				0,
				NULL );

    index_map_[VIMS_VIDEO_SET_FRAME_PERCENTAGE] = _new_event(
                "%d",
                VIMS_VIDEO_SET_FRAME_PERCENTAGE,
                "Set current frame number by percentage of sample length",
                vj_event_set_frame_percentage,
                1,
                VIMS_ALLOW_ANY,
                "Percentage",
                10,
                NULL );

	index_map_[VIMS_CHAIN_ENTRY_UP]		= 	_new_event(
				"%d",
				VIMS_CHAIN_ENTRY_UP,
				"Increment current FX chain entry",
				vj_event_entry_up,
				1,
				VIMS_ALLOW_ANY,
				"Increment value",
				1,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_DOWN] 	= 	_new_event(
				"%d",
				VIMS_CHAIN_ENTRY_DOWN,
				"Decrement current FX chain entry",
				vj_event_entry_down,
				1,
				VIMS_ALLOW_ANY,
				"Decrement value",
				-1,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_CHANNEL_INC]	= 	_new_event(
				"%d",
				VIMS_CHAIN_ENTRY_CHANNEL_INC,
				"Increment current Channel ID on selected chain entry",
				vj_event_chain_entry_channel_inc,
				1,
				VIMS_ALLOW_ANY,
				"Increment vale",
				1,	
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_CHANNEL_DEC] 	= 	_new_event(
				"%d",
				VIMS_CHAIN_ENTRY_CHANNEL_DEC,
				"Decrement current Channel ID on selected chain entry",
				vj_event_chain_entry_channel_dec,
				1,
				VIMS_ALLOW_ANY,
				"Decrement value",
				1,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_SOURCE_TOGGLE]	= 	_new_event(
				"%d %d",
				VIMS_CHAIN_ENTRY_SOURCE_TOGGLE,
				"Change source type of a chain entry",
 				vj_event_chain_entry_src_toggle,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"Chain entry",
				1,
				"Source type (0=Sample, 1=Stream)",
				0,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_INC_ARG] 	= 	_new_event(
				"%d %d",
				VIMS_CHAIN_ENTRY_INC_ARG,
				"Increment current value of a parameter",
				vj_event_chain_arg_inc,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"Parameter number",	
				0,
				"Step size",
				0,
				NULL );



	index_map_[VIMS_CHAIN_ENTRY_DEC_ARG]	=	_new_event(
				"%d %d",
				VIMS_CHAIN_ENTRY_DEC_ARG,
				"Decrement current value of a parameter",
				vj_event_chain_arg_inc,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"Parameter number",
				0,
				"Step size",
				0,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_SET_STATE]		=	_new_event(
				"%d %d",
				VIMS_CHAIN_ENTRY_SET_STATE,
				"Enable / disable effect on current entry",
				vj_event_chain_entry_video_toggle,
				2,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_BEAT_TOGGLE]		=	_new_event(
				"%d %d %d",
				VIMS_CHAIN_ENTRY_BEAT_TOGGLE,
				"Enable / disable beat on current entry",
				vj_event_audio_beat_fx_entry,
				3,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				"Enable/Disable beat detector (0=disable,1=enable)",
				0,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_BEAT_PARAM]		=	_new_event(
				"%d %d %d %d",
				VIMS_CHAIN_ENTRY_BEAT_PARAM,
				"Enable / disable beat ownership for parameter on current entry",
				vj_event_audio_beat_fx_param,
				4,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				"Parameter Index",
				0,
				"Beat owns parameter (0=user,1=beat,-1=toggle)",
				-1,
				NULL );

	index_map_[VIMS_CHAIN_TOGGLE]			=	_new_event(
				NULL,
				VIMS_CHAIN_TOGGLE,
				"Enable / disable Effect Chain",
				vj_event_chain_toggle,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_SET_SAMPLE_START]		=	_new_event(
				NULL,
				VIMS_SET_SAMPLE_START,
				"Store current frame as starting position of new sample",
				vj_event_sample_start,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_GLOBAL_CHAIN_COPY]			= 	_new_event(
				"%d %d",
				VIMS_GLOBAL_CHAIN_COPY,
				"Copy FX chain to global chain",
				vj_event_chain_global_copy,
				2,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Status (On = 1, Off = 0)",
				1,
				NULL );
	
	index_map_[VIMS_GLOBAL_CHAIN]			= 	_new_event(
				"%d %d",
				VIMS_GLOBAL_CHAIN,
				"Render global chain after/before FX chain",
				vj_event_chain_global,
				2,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Status (On = 1, Off = 0)",
				1,
				NULL );			

	index_map_[VIMS_SAMPLE_KF_STATUS_PARAM]		=	_new_event(
				"%d %d %d %d",
				VIMS_SAMPLE_KF_STATUS_PARAM,
				"Change KF parameter status for entry X",
				vj_event_set_kf_status_param,
				4,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Entry ID",
				0,
				"Parameter ID",
				0,
				"Status",
				0,
				NULL );

	index_map_[VIMS_SAMPLE_KF_STATUS]		=	_new_event(
				"%d %d %d",
				VIMS_SAMPLE_KF_STATUS,
				"Change KF play status for entry X",
				vj_event_set_kf_status,
				3,
				VIMS_REQUIRE_ALL_PARAMS,
				"Entry ID",
				0,
				"Status value",
				0,
				"Curve type",
				0,
				NULL );
	index_map_[VIMS_SAMPLE_KF_RESET]		=	_new_event(
				"%d",
				VIMS_SAMPLE_KF_RESET,
				"Clear KF series on entry X",
				vj_event_reset_kf,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Entry ID",
				0,
				NULL );
	index_map_[VIMS_SAMPLE_KF_GET]		=	_new_event(
				"%d %d",
				VIMS_SAMPLE_KF_GET,
				"Get keyframes for parameter Y on entry X",
				vj_event_get_keyframes,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"Entry ID",
				0,
				"Parameter ID",
				0,
				NULL );

	index_map_[VIMS_SAMPLE_KF_CLEAR]		=	_new_event(
				"%d %d",
				VIMS_SAMPLE_KF_CLEAR,
				"Clear animated FX parameter Y on entry X",
				vj_event_del_keyframes,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"Entry ID",
				0,
				"Parameter ID",
				0,
				NULL );


	index_map_[VIMS_SET_SAMPLE_END] 		=	_new_event(
				NULL,
				VIMS_SET_SAMPLE_END,
				"Store current frame as ending position of a new sample ( and commit )",
				vj_event_sample_end,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_COLOR_VIBRANCE] = _new_event(
				"%d",
				VIMS_COLOR_VIBRANCE,
				"Color Vibrance",
				vj_event_color_vibrance,
				1,
				VIMS_ALLOW_ANY,
				"Step size",
				1,
				NULL );

	index_map_[VIMS_FXLIST_INC]	=	_new_event(
				"%d",
				VIMS_FXLIST_INC,
				"Increment index of Effect List",
				vj_event_effect_inc,
				1,
				VIMS_ALLOW_ANY,
				"Step size",
				1,	
				NULL );

	index_map_[VIMS_FXLIST_DEC]	= 	_new_event(
				"%d",
				VIMS_FXLIST_DEC,
				"Decrement index of Effect List",
				vj_event_effect_dec,
				1,	
				VIMS_ALLOW_ANY,
				"Step size",
				1,
				NULL );

	index_map_[VIMS_FXLIST_ADD]	=	_new_event(
				"%d",
				VIMS_FXLIST_ADD,
				"Put selected effect in Effect List to current sample and current entry",
				vj_event_effect_add,
				1,
				VIMS_ALLOW_ANY,
				"On = 1, Off = 0",
				1,
				NULL );

	index_map_[VIMS_SELECT_BANK]	=	_new_event(
				"%d",
				VIMS_SELECT_BANK,
				"Set current sample bank",
				vj_event_select_bank,
				1, 
				VIMS_ALLOW_ANY,
				"Bank number",
				0,
				NULL );
	index_map_[VIMS_SELECT_ID]	= 	_new_event(
				"%d",
				VIMS_SELECT_ID,
				"Play stream or sample slot (depends on current playmode)",
				vj_event_select_id,
				1,
				VIMS_ALLOW_ANY,
				"Slot number",
				1,
				NULL );

	index_map_[VIMS_RESUME_ID]	= 	_new_event(
				"%d",
				VIMS_RESUME_ID,
				"Resume playing sample from last known position",
				vj_event_resume_id,
				1,
				VIMS_ALLOW_ANY,
				"Slot number",
				1,
				NULL );


	index_map_[VIMS_SAMPLE_RAND_START]	=	_new_event(
				"%d",
				VIMS_SAMPLE_RAND_START,
				"Start sample randomizer",
				vj_event_sample_rand_start,
				1,
				VIMS_ALLOW_ANY,
				"Mode (0=Random duration, 1=Sample duration)",
				0,
				NULL );

	index_map_[VIMS_SAMPLE_RAND_STOP]	=	_new_event(
				NULL,
				VIMS_SAMPLE_RAND_STOP,
				"Stop sample randomizer",
				vj_event_sample_rand_stop,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_SAMPLE_TOGGLE_LOOP]	=	_new_event(
				"%d %d",
				VIMS_SAMPLE_TOGGLE_LOOP,
				"Switch between loop types",
				vj_event_sample_set_loop_type,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Looptype (0=None, 1=Normal, 2=Pingpong)",
				-1,
				NULL);

	index_map_[VIMS_SAMPLE_TOGGLE_RAND_LOOP] = _new_event(
				"%d %d",
				VIMS_SAMPLE_TOGGLE_RAND_LOOP,
				"Switch between loop types random and play once",
				vj_event_sample_set_rand_loop,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Looptype (3=Random, 4=Play Once)",
				-1,
				NULL );


	index_map_[VIMS_PREVIEW_BW]	=	_new_event(
				NULL,
				VIMS_PREVIEW_BW,
				"Toggle grayscale preview on/off (default=off)",
				vj_event_toggle_bw,	
				0,
				VIMS_ALLOW_ANY,
				NULL,
				NULL );	
	index_map_[VIMS_RECORD_DATAFORMAT]	=	_new_event(
				"%s",
				VIMS_RECORD_DATAFORMAT,
				"Set codec to use for recording (global setting)",
				vj_event_tag_set_format,	
				1,
				VIMS_REQUIRE_ALL_PARAMS | VIMS_LONG_PARAMS,
				"Codec name (use 'x' to see list)",
				NULL,
				NULL );

    index_map_[VIMS_RECORD_AUDIO_SOURCE] = _new_event(
                "%d",
                VIMS_RECORD_AUDIO_SOURCE,
                "Set audio source for sample recording",
                vj_event_record_audio_source,
                1,
                VIMS_REQUIRE_ALL_PARAMS,
                "Audio source: 0=auto, 1=original source, 2=external sync source, 3=silence",
                VJ_RECORD_AUDIO_SOURCE_AUTO,
                NULL );

	index_map_[VIMS_REC_AUTO_START]		=	_new_event(
				NULL,
				VIMS_REC_AUTO_START,
				"Start recording now and play when finished",
				vj_event_misc_start_rec_auto,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_REC_START]		=	_new_event(
				NULL,
				VIMS_REC_START,
				"Start recording",
				vj_event_misc_start_rec,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_REC_STOP]		=	_new_event(
				NULL,
				VIMS_REC_STOP,
				"Stop recording",	
				vj_event_misc_stop_rec,
				0,
				VIMS_ALLOW_ANY ,
				NULL );

	index_map_[VIMS_SAMPLE_NEW] 		=	_new_event(
				"%d %d",
				VIMS_SAMPLE_NEW,
				"Create a new sample",
				vj_event_sample_new,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"Starting position",
				0,
				"Inclusive ending position (-1=final frame)",
				-1,
				NULL );

	index_map_[VIMS_PRINT_INFO]		=	_new_event(
				"%d",
				VIMS_PRINT_INFO,
				"Print current settings",
				vj_event_print_info,
				1,
				VIMS_ALLOW_ANY,
				"Sample or Stream ID (depends on playmode, 0=current playing)",
				0,
				NULL );

	index_map_[VIMS_SET_PLAIN_MODE]		=	_new_event(
				"%d",
				VIMS_SET_PLAIN_MODE,
				"Change playback mode",
				vj_event_set_play_mode,
				1,
				VIMS_ALLOW_ANY,	
				"Playback (2=plain,1=stream,0=sample)",
				2,
				NULL );

	index_map_[VIMS_SAMPLE_SET_LOOPTYPE]	=	_new_event(
				"%d %d",
				VIMS_SAMPLE_SET_LOOPTYPE,
				"Change looptype of sample",
				vj_event_sample_set_loop_type,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Looptype (0=Play once,1=Normal,2=Pingpong,3=Random frame,4=Play once (no pause))",
				1,
				NULL );

	index_map_[VIMS_SAMPLE_SET_SLOW_MODE]	=	_new_event(
				"%d %d",
				VIMS_SAMPLE_SET_SLOW_MODE,
				"Set how a sample slowed by frame repeat fills the repeated frames",
				vj_event_sample_set_slow_mode,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Mode (0=Blend: crossfade toward the next frame, 1=Hold: plain repeat, 2=Motion: motion-compensated in-between frames)",
				0,
				NULL );

    index_map_[VIMS_SAMPLE_SET_LOOPS]   = _new_event(
                "%d %d",
                VIMS_SAMPLE_SET_LOOPS,
                "Set the number of loops",
                vj_event_sample_set_loops,
                2,
                VIMS_REQUIRE_ALL_PARAMS,
                SAMPLE_ID_HELP,
                0,
                "Number of loops",
                -1,
                NULL
                );

	index_map_[VIMS_SAMPLE_SET_SPEED]	=	_new_event(
				"%d %d",
				VIMS_SAMPLE_SET_SPEED,
				"Change playback speed of sample",
				vj_event_sample_set_speed,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Speed (0=pause, > 0  and < (end-start)",
				1,
				NULL );

	index_map_[VIMS_SAMPLE_SET_VOLUME]	=	_new_event(
				"%d %d",
				VIMS_SAMPLE_SET_VOLUME,
				"Set sample audio volume",
				vj_event_sample_set_volume,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Volume 0-100",
				100,
				NULL );

	index_map_[VIMS_SAMPLE_HOLD_FRAME]	=	_new_event(
				"%d %d %d",
				VIMS_SAMPLE_HOLD_FRAME,
				"Hold/freeze the final output frame after all FX",
				vj_event_hold_frame,
				3,
				VIMS_ALLOW_ANY,
				"Compatibility argument (ignored; use 0)",
				0,
				"Compatibility argument (ignored; use 0)",
				0,
				"Hold duration in presented output frames (1-999, 0=release)",
				5,
				NULL );

	index_map_[VIMS_SAMPLE_NEXT] 		= _new_event(
				NULL,
				VIMS_SAMPLE_NEXT,
				"Play next sample in queue",
				vj_event_sample_next,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_SAMPLE_SET_POSITION]	=	_new_event(
				"%d %d %d",
				VIMS_SAMPLE_SET_POSITION,
				"Change mixing position of sample",
				vj_event_sample_set_position,
				3,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Chain entry",
				-1,
				"Relative position",
				-1,
				NULL );


	index_map_[VIMS_SAMPLE_SET_DESCRIPTION]	=	_new_event(
				"%d %s",
				VIMS_SAMPLE_SET_DESCRIPTION,
				"Change title of sample",
				vj_event_sample_set_descr,
				2,
				VIMS_REQUIRE_ALL_PARAMS |  VIMS_LONG_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Title",
				NULL,
				NULL );

	index_map_[VIMS_SAMPLE_SET_END]		=	_new_event(
				"%d %d",
				VIMS_SAMPLE_SET_END,
				"Change end position of sample",
				vj_event_sample_set_end,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Frame number",
				0,
				NULL );

	index_map_[VIMS_SAMPLE_SET_START]	=	_new_event(
				"%d %d",
				VIMS_SAMPLE_SET_START,
				"Change start position of sample",
				vj_event_sample_set_start,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Frame number",
				0,
				NULL );

	index_map_[VIMS_SAMPLE_SET_DUP]		=	_new_event(
				"%d %d",
				VIMS_SAMPLE_SET_DUP,
				"Change frame repeat for this sample",
				vj_event_sample_set_dup,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Frame repeat",
				0,
				NULL );

	index_map_[VIMS_SAMPLE_SET_MARKER_START]	=	_new_event(
				"%d %d",
				VIMS_SAMPLE_SET_MARKER_START,
				"Set in point in sample",
				vj_event_sample_set_marker_start,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Position",
				0,
				NULL );

	index_map_[VIMS_SAMPLE_SET_MARKER_END]		=	_new_event(
				"%d %d",
				VIMS_SAMPLE_SET_MARKER_END,
				"Set out point in sample",
				vj_event_sample_set_marker_end,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Position",
				0,
				NULL );

	index_map_[VIMS_SAMPLE_SET_MARKER]		=	_new_event(
				"%d %d %d",
				VIMS_SAMPLE_SET_MARKER,
				"Set in and out points in sample",
				vj_event_sample_set_marker,
				3,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Starting position",
				0,
				"Ending position",
				0,
				NULL );
	
	index_map_[ VIMS_SAMPLE_GROW_MARKER ]          =       _new_event(
				"%d",
				VIMS_SAMPLE_GROW_MARKER,
				"Grow marker",
				vj_event_sample_grow_marker,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				NULL);
	index_map_[ VIMS_SAMPLE_SHRINK_MARKER ]         =       _new_event(
				"%d",
				VIMS_SAMPLE_SHRINK_MARKER,
				"Shrink marker",
				vj_event_sample_shrink_marker,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				NULL);


	index_map_[ VIMS_SAMPLE_MOVE_MARKER ]		=	_new_event(
				"%d %d",
				VIMS_SAMPLE_MOVE_MARKER,
				"Move in/out point selection",
				vj_event_sample_move_marker,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Position",
				0,
				NULL);		

	index_map_[VIMS_SAMPLE_CLEAR_MARKER]		=	_new_event(
				"%d",
				VIMS_SAMPLE_CLEAR_MARKER,
				"Clear in and out points",
				vj_event_sample_set_marker_clear,
				1,
				VIMS_ALLOW_ANY,
				SAMPLE_ID_HELP,
				0,
				NULL );
#ifdef HAVE_XML2
	index_map_[VIMS_SAMPLE_LOAD_SAMPLELIST]		=	_new_event(
				"%s",
				VIMS_SAMPLE_LOAD_SAMPLELIST,
				"Load samples from file",
				vj_event_sample_load_list,
				1,
				VIMS_REQUIRE_ALL_PARAMS | VIMS_LONG_PARAMS,
				"Filename",
				NULL,
				NULL );
	index_map_[VIMS_SAMPLE_SAVE_SAMPLELIST]		=	_new_event(
				"%s",
				VIMS_SAMPLE_SAVE_SAMPLELIST,
				"Save samples to file",
				vj_event_sample_save_list,
				1,
				VIMS_REQUIRE_ALL_PARAMS|VIMS_LONG_PARAMS,
				"Filename",
				NULL,
				NULL );
	index_map_[VIMS_SAMPLE_SYNC_SAMPLELIST]		=	_new_event(
				NULL,
				VIMS_SAMPLE_SYNC_SAMPLELIST,
				"Send current samplelist to connected master over VIMS",
				vj_event_sample_sync_list_to_master,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_SAMPLE_LOAD_SAMPLELIST_B64]	=	_new_event(
				"%s",
				VIMS_SAMPLE_LOAD_SAMPLELIST_B64,
				"Load samples from base64 encoded samplelist blob",
				vj_event_sample_load_list_b64,
				1,
				VIMS_REQUIRE_ALL_PARAMS|VIMS_LONG_PARAMS,
				"Base64 encoded samplelist",
				NULL,
				NULL );
#endif


	index_map_[VIMS_SAMPLE_CHAIN_ENABLE]			=	_new_event(
				"%d",	
				VIMS_SAMPLE_CHAIN_ENABLE,
				"Enable effect chain of sample",
				vj_event_sample_chain_enable,
				1,
				VIMS_ALLOW_ANY,
				SAMPLE_ID_HELP,
				0,
				NULL );

	index_map_[VIMS_SAMPLE_CHAIN_DISABLE]			=	_new_event(
				"%d",
				VIMS_SAMPLE_CHAIN_DISABLE,
				"Disable effect chain of sample",	
				vj_event_sample_chain_disable,
				1,
				VIMS_ALLOW_ANY,
				SAMPLE_ID_HELP,
				0,	
				NULL );

	index_map_[VIMS_SAMPLE_REC_START]			=	_new_event(
				"%d %d",
				VIMS_SAMPLE_REC_START,
				"Start recording from sample",
				vj_event_sample_rec_start,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"Number of frames (0=sample duration)",
				0,
				"Auto Play (0=disable, 1=enable)",
				0,
				NULL );
 
	index_map_[VIMS_SAMPLE_REC_STOP]			=	_new_event(
				NULL,
				VIMS_SAMPLE_REC_STOP,
				"Stop recording from this sample",
				vj_event_sample_rec_stop,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	
	index_map_[VIMS_SAMPLE_DEL]				=	_new_event(
				"%d",
				VIMS_SAMPLE_DEL,
				"Delete sample",
				vj_event_sample_del,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Sample ID >= 1",
				0,
				NULL );

	index_map_[VIMS_SAMPLE_DEL_ALL]				=	_new_event(
				NULL,
				VIMS_SAMPLE_DEL_ALL,
				"Delete all samples (caution!)",
				vj_event_sample_clear_all,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_SAMPLE_COPY]				=	_new_event(
				"%d",
				VIMS_SAMPLE_COPY,	
				"Copy sample to new",
				vj_event_sample_copy,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				NULL );

	index_map_[VIMS_SAMPLE_SELECT]				=	_new_event(
				"%d",
				VIMS_SAMPLE_SELECT,
				"Select and play sample",
				vj_event_sample_select,
				1,
				VIMS_ALLOW_ANY,
				SAMPLE_ID_HELP,
				0,
				NULL );

	index_map_[VIMS_SAMPLE_MIX_SET_SPEED]	=	_new_event(
				"%d",
				VIMS_SAMPLE_MIX_SET_SPEED,
				"Change playback speed of the mixing sample on the current chain entry",
				vj_event_mixing_sample_set_speed,
				1,
				VIMS_ALLOW_ANY,
				"Speed (0=pause, > 0  and < (end-start)",
				1,
				NULL );

	index_map_[VIMS_SAMPLE_MIX_SET_DUP]		=	_new_event(
				"%d",
				VIMS_SAMPLE_MIX_SET_DUP,
				"Change frame repeat of current mix sample",
				vj_event_mixing_sample_set_dup,
				1,
				VIMS_ALLOW_ANY,
				"Frame repeat",
				0,
				NULL );

	index_map_[VIMS_STREAM_SELECT]				=	_new_event(
				"%d",
				VIMS_STREAM_SELECT,
				"Select and play stream",	
				vj_event_tag_select,
				1,
				VIMS_ALLOW_ANY,
				"Stream ID >= 1",
				0,
				NULL );

	index_map_[VIMS_STREAM_DELETE]				=	_new_event(
				"%d",
				VIMS_STREAM_DELETE,
				"Delete stream",
				vj_event_tag_del,
				1,	
				VIMS_REQUIRE_ALL_PARAMS,
				"Stream ID >= 1",
				0,
				NULL );
	index_map_[VIMS_V4L_CALI]				=	_new_event(
				"%d %s",
				VIMS_V4L_CALI,
				"Write calibration data to file",
				vj_event_cali_write_file,
				2,
				VIMS_REQUIRE_ALL_PARAMS | VIMS_LONG_PARAMS,
				"Stream ID (0=current)",
				0,
				"Filename",
				NULL,
				NULL );
	index_map_[VIMS_STREAM_NEW_CALI]			=	_new_event(
				"%s",
				VIMS_STREAM_NEW_CALI,
				"Load calibration data",
				vj_event_stream_new_cali,
				1,
				VIMS_REQUIRE_ALL_PARAMS | VIMS_LONG_PARAMS,
				"Filename",
				NULL,
				NULL );
	index_map_[VIMS_V4L_BLACKFRAME]				=	_new_event(
				"%d %d %d %d",
				VIMS_V4L_BLACKFRAME,
				"Capture a black/light frame and subtract it from the video stream",
				vj_event_v4l_blackframe,
				4,
				VIMS_REQUIRE_ALL_PARAMS,
				"Tag ID",
				0,
				"Frame Duration (Use 0 to drop blackframe)",
				5,
				"Median Radius (0=Average, N=NxN square)",
				0,
				"Blackframe=0,Lightframe=1",
				0,
				NULL);

	index_map_[VIMS_STREAM_NEW_SHARED]			=	_new_event(
				"%d %d",
			   VIMS_STREAM_NEW_SHARED,
		   		"Request shared resource from another veejay",
		 		vj_event_connect_shm,
				2,
				VIMS_ALLOW_ANY,
				"Port number",
				0,
				"Known shared-memory key (0=query source)",
				0,
				NULL );	

	index_map_[VIMS_STREAM_NEW_GENERATOR]		=	_new_event(
				"%d %s",
				VIMS_STREAM_NEW_GENERATOR,
				"Open a generator plugin that was loaded. use .so name",
				vj_event_tag_new_generator,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"Optional argument (some value)",
				0,
				".so plugin filename (must have been loaded at startup)",
				NULL );

	index_map_[VIMS_STREAM_NEW_CLONE]			=	_new_event(
				"%d",
				VIMS_STREAM_NEW_CLONE,
				"Clone an existing non-capture stream as a new stream",
				vj_event_stream_new_clone,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				NULL );

	index_map_[VIMS_STREAM_NEW_AVFORMAT]			=	_new_event(
				"%s",
				VIMS_STREAM_NEW_AVFORMAT,
				"Open video stream using libavformat",
				vj_event_tag_new_avformat,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Filename or connection string",
				NULL,
				NULL
				);

	index_map_[VIMS_STREAM_NEW_V4L]				=	_new_event(
				"%d %d",
				VIMS_STREAM_NEW_V4L,
				"Open video4linux device as new input stream",
				vj_event_tag_new_v4l,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"Device Number (0=/dev/video0,1=/dev/video1, ... )",
				0,
				"Channel Number (0=TV,1=composite,2=svideo)",
				0,
				NULL );
#ifdef SUPPORT_READ_DV2
	index_map_[VIMS_STREAM_NEW_DV1394]			=	_new_event(
				"%d",
				VIMS_STREAM_NEW_DV1394,
				"Open dv1394 device as new input stream",
				vj_event_tag_new_dv1394,
				1,
				VIMS_ALLOW_ANY,
				"Channel number",
				63,
				NULL );
#endif
	index_map_[VIMS_STREAM_NEW_Y4M]				=	_new_event(
				"%s",
				VIMS_STREAM_NEW_Y4M,
				"Open yuv4mpeg (special) file as new input stream",
				vj_event_tag_new_y4m,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Filename",
				NULL,
				NULL );
	index_map_[VIMS_STREAM_NEW_COLOR]			=	_new_event(
				"%d %d %d",
				VIMS_STREAM_NEW_COLOR,
				"Solid RGB color fill as new input stream",
				vj_event_tag_new_color,
				3,
				VIMS_REQUIRE_ALL_PARAMS,
				"Red",
				0,
				"Green",
				0,
				"Blue",
				0,
				NULL );
	index_map_[VIMS_RGB_PARAMETER_TYPE]			=	_new_event(
				"%d",
				VIMS_RGB_PARAMETER_TYPE,
				"Change YUV <-> RGB conversion",
				vj_event_set_rgb_parameter_type,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Mode (0=GIMP,1=CCIR701,2=broken)",
				0,
				NULL );
	index_map_[VIMS_STREAM_COLOR]				=	_new_event(
				"%d %d %d %d",
				VIMS_STREAM_COLOR,
				"Change RGB color of solid stream",
				vj_event_set_stream_color,
				4,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Red",
				0,
				"Green",
				0,
				"Blue",
				0,
				NULL );

	index_map_[VIMS_STREAM_SET_ARG]				=	_new_event(
				"%d %s",
				VIMS_STREAM_SET_ARG,
				"Change generator or calibration source parameters",
				vj_event_set_stream_arg,
				2,
				VIMS_LONG_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Optional space-separated values (empty=effect defaults)",
				NULL,
				NULL );	

	index_map_[VIMS_STREAM_NEW_UNICAST]			=	_new_event(
				"%d %s",
				VIMS_STREAM_NEW_UNICAST,
				"Open TCP veejay connection (peer to peer, raw data) as new input stream",
				vj_event_tag_new_net,
				2,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				"Port number",
				0,
				"Hostname or IP address",
				NULL,
				NULL );
	index_map_[VIMS_STREAM_NEW_MCAST]			=	_new_event(
				"%d %s",
				VIMS_STREAM_NEW_MCAST,
				"Open UDP multicast as new input stream",
				vj_event_tag_new_mcast,
				2,	
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				"Port Number",
				0,
				"Multicast Address",
				NULL,
				NULL );
#ifdef USE_GDK_PIXBUF
	index_map_[VIMS_STREAM_NEW_PICTURE]			=	_new_event(
				"%s",
				VIMS_STREAM_NEW_PICTURE,
				"Open image from file as new input stream",
				vj_event_tag_new_picture,
				1,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				"Filename",
				NULL,
				NULL );
#endif

	index_map_[VIMS_STREAM_OFFLINE_REC_START]		=	_new_event(
				"%d %d %d %d",
				VIMS_STREAM_OFFLINE_REC_START,
				"Start offline recording from stream",
				vj_event_tag_rec_offline_start,
				4,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Number of frames",
				0,
				"Auto Play (0=disable,1=enable)",
				0,
                "Sample Link ID",
                0,
				NULL );

	index_map_[VIMS_STREAM_OFFLINE_REC_STOP]			=	_new_event(
				NULL,
				VIMS_STREAM_OFFLINE_REC_STOP,
				"Stop offline recording from this stream",
				vj_event_tag_rec_offline_stop,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_STREAM_SET_DESCRIPTION]			=	_new_event(
				"%d %s",
				VIMS_STREAM_SET_DESCRIPTION,
				"Change title of stream",
				vj_event_tag_set_descr,
				2,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Title",
				NULL,
				NULL );
	index_map_[VIMS_STREAM_REC_START]			=	_new_event(
				"%d %d",
				VIMS_STREAM_REC_START,
				"Start recording from stream",
				vj_event_tag_rec_start,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"Number of frames",
				0,
				"Auto Play (0=disable,1=enable)",
				0,
				NULL );
	index_map_[VIMS_STREAM_REC_STOP]			=	_new_event(
				NULL,
				VIMS_STREAM_REC_STOP,
				"Stop recording from this stream",
				vj_event_tag_rec_stop,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_STREAM_CHAIN_ENABLE]			=	_new_event(
				"%d",
				VIMS_STREAM_CHAIN_ENABLE,
				"Enable effect chain of stream",
				vj_event_tag_chain_enable,
				1,
				VIMS_ALLOW_ANY,
				STREAM_ID_HELP,
				0,
				NULL );
	index_map_[VIMS_STREAM_CHAIN_DISABLE]			=	_new_event(
				"%d",
				VIMS_STREAM_CHAIN_DISABLE,
				"Disable effect chain of stream",
				vj_event_tag_chain_disable,
				1,
				VIMS_ALLOW_ANY,
				STREAM_ID_HELP,
				0,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_SET_EFFECT]			=	_new_event(
				"%d %d %d %d",
				VIMS_CHAIN_ENTRY_SET_EFFECT,
				"Legacy alias for setting an effect with default values",
				vj_event_chain_entry_preset,
				4,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				"Effect ID",
				0,
				"Effect enabled (1) or disabled (0)",
				1,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_SWAP]			= 	_new_event(
				"%d %d %d",
				VIMS_CHAIN_ENTRY_SWAP,
				"Swap two FX chain entries without recreating their instances",
				vj_event_chain_entry_swap,
				3,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Source Chain Index",
				0,
				"Destination Chain Index",
				0,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_SET_PRESET]			=	_new_event(
				"%d %d %d %d %s",
				VIMS_CHAIN_ENTRY_SET_PRESET,
				"Set effect on chain entry with optional parameter values",
				vj_event_chain_entry_preset,
				5,
				VIMS_LONG_PARAMS | VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				"Effect ID",
				0,
				"Effect enabled (1) or disabled (0)",
				1,
				"space separated value string" ,
				NULL,
				NULL );	
	

	index_map_[VIMS_CHAIN_ENTRY_SET_NARG_VAL]		=	_new_event(
				"%d %d %d %s",
				VIMS_CHAIN_ENTRY_SET_ARG_VAL,
				"Set a normalized parameter value ( 0.0 - 1.0 )",
				vj_event_chain_entry_set_narg_val,
				4,
				VIMS_LONG_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				"Parameter number",
				0,
				"Value",
				0,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_SET_ARG_VAL]		=	_new_event(
				"%d %d %d %d",
				VIMS_CHAIN_ENTRY_SET_ARG_VAL,
				"Set a parameter value",
				vj_event_chain_entry_set_arg_val,
				4,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				"Parameter number",
				0,
				"Value",
				0,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_SET_VIDEO_ON]		=	_new_event(
				"%d %d",
				VIMS_CHAIN_ENTRY_SET_VIDEO_ON,
				"Enable effect on chain index",
				vj_event_chain_entry_enable_video,
				2,	
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_SET_VIDEO_OFF]		=	_new_event(
				"%d %d",
				VIMS_CHAIN_ENTRY_SET_VIDEO_OFF,
				"Disable effect on chain index",
				vj_event_chain_entry_disable_video,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_SET_DEFAULTS]		=	_new_event(
				"%d %d",
				VIMS_CHAIN_ENTRY_SET_DEFAULTS,
				"Reset effect to default",
				vj_event_chain_entry_set_defaults,
				2,
				VIMS_REQUIRE_ALL_PARAMS,	
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				NULL );
	index_map_[VIMS_CHAIN_ENTRY_SET_CHANNEL]		=	_new_event(
				"%d %d %d",
				VIMS_CHAIN_ENTRY_SET_CHANNEL,
				"Set mixing channel",
				vj_event_chain_entry_channel,
				3,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				"Sample ID",
				1,
				NULL );
	index_map_[VIMS_CHAIN_ENTRY_SET_SOURCE]			=	_new_event(
				"%d %d %d",
				VIMS_CHAIN_ENTRY_SET_SOURCE,
				"Set mixing source type",		
				vj_event_chain_entry_source,
				3,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				"Source Type (0=sample,1=stream)",
				0,
				NULL );

	index_map_[VIMS_CHAIN_ENTRY_SET_SOURCE_CHANNEL]		=	_new_event(
				"%d %d %d %d",
				VIMS_CHAIN_ENTRY_SET_SOURCE_CHANNEL,
				"Set mixing channel and source type",
				vj_event_chain_entry_srccha,
				4,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				"Source Type (0=sample,1=stream)",
				0,
				"Sample or Stream ID",
				0,
				NULL );
	index_map_[VIMS_CHAIN_ENTRY_CLEAR]			=	_new_event(
				"%d %d",
				VIMS_CHAIN_ENTRY_CLEAR,
				"Reset chain index",
				vj_event_chain_entry_del,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index (-1=current)",
				-1,
				NULL );
	index_map_[VIMS_CHAIN_ENABLE]				=	_new_event(
				NULL,
				VIMS_CHAIN_ENABLE,
				"Enable Effect Chain",
				vj_event_chain_enable,
				0,	
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_CHAIN_DISABLE]				=	_new_event(
				NULL,
				VIMS_CHAIN_DISABLE,
				"Disable Effect Chain",
				vj_event_chain_disable,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_CHAIN_CLEAR]				=	_new_event(
				"%d",	
				VIMS_CHAIN_CLEAR,
				"Reset Effect Chain",
				vj_event_chain_clear,
				1,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				NULL );
	index_map_[VIMS_CHAIN_FADE_IN]				=	_new_event(
				"%d %d",
				VIMS_CHAIN_FADE_IN,
				"Fade in effect chain",
				vj_event_chain_fade_in,
				2,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Duration in frames",
				100,
				NULL );
	index_map_[VIMS_CHAIN_FADE_OUT]				=	_new_event(
				"%d %d",
				VIMS_CHAIN_FADE_OUT,
				"Fade out effet chain",
				vj_event_chain_fade_out,
				2,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Duration in frames",
				100,
				NULL );

	index_map_[VIMS_CHAIN_FOLLOW_FADE]			=	_new_event(
				"%d",
				VIMS_CHAIN_FOLLOW_FADE,
				"Follow to sample #B after finishing fade from sample #A",
				vj_event_chain_fade_follow,
				1,
				VIMS_ALLOW_ANY,
				"On = 1, Off = 0",
				0,
				NULL );

	index_map_[VIMS_CHAIN_FADE_ENTRY]			=	_new_event(
				"%d %d",
				VIMS_CHAIN_FADE_ENTRY,
				"Chain mixer source selection (-1=original frame)",
				vj_event_chain_fade_entry,
				2,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Entry",
				-1,
				NULL );

	index_map_[VIMS_CHAIN_FADE_METHOD]			=	_new_event(
				"%d %d",
				VIMS_CHAIN_FADE_METHOD,
				"Chain mixer method",
				vj_event_chain_fade_method,
				2,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Fade method",
				-1,
				NULL );

	index_map_[VIMS_CHAIN_FADE_ALPHA]			=	_new_event(
				"%d %d",
				VIMS_CHAIN_FADE_ALPHA,
				"Chain alpha toggle",
				vj_event_chain_fade_alpha,
				2,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Alpha enabled (1) or disabled (0)",
				0,
				NULL );

	index_map_[VIMS_CHAIN_MANUAL_FADE]			=	_new_event(
				"%d %d",
				VIMS_CHAIN_MANUAL_FADE,
				"Set opacity of Effect Chain",
				vj_event_manual_chain_fade,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Opacity value [0-255]",
				0,
				NULL);

	index_map_[VIMS_CHAIN_FADE_KF_STATUS]		=	_new_event(
				"%d %d %d",
				VIMS_CHAIN_FADE_KF_STATUS,
				"Enable chain opacity curve",
				vj_event_chain_fade_kf_status,
				3,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Status (On = 1, Off = 0)",
				1,
				"Curve type",
				0,
				NULL);

	index_map_[VIMS_CHAIN_FADE_KF_CLEAR]		=	_new_event(
				"%d",
				VIMS_CHAIN_FADE_KF_CLEAR,
				"Clear chain opacity curve",
				vj_event_chain_fade_kf_clear,
				1,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				NULL);

	index_map_[VIMS_CHAIN_FADE_KF_AUDIO]		=	_new_event(
				"%d %d %d %d",
				VIMS_CHAIN_FADE_KF_AUDIO,
				"Set chain opacity curve audio response",
				vj_event_chain_fade_kf_audio,
				4,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Audio mode (0=off,1=add,2=duck,3=multiply,4=gate)",
				0,
				"Audio source (0=level,1=envelope,2=transient,3=flux,4=pulse,5=gate)",
				0,
				"Amount [0-255]",
				0,
				NULL);

	index_map_[VIMS_FX_TRANSPORT]		=	_new_event(
				"%d %d %d",
				VIMS_FX_TRANSPORT,
				"Set FX timeline transport property",
				vj_event_fx_transport,
				3,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Property (0=mode,1=loop type,2=speed %,3=direction,4=frame repeat,5=loop in,6=loop out,7=random step N,8=beat nudge,9=cursor,10=reset,11=stiffness,12=damping,13=lag)",
				0,
				"Value (mode: 0=locked,1=free run,2=ping pong,3=random step,4=drift,5=beat nudged,6=elastic; loop type: 0=once,1=loop,2=bounce; loop in/out: -1=sample range)",
				0,
				NULL);

	index_map_[VIMS_GEOMETRY_CONFIG]	=	_new_event(
				"%d %d %d",
				VIMS_GEOMETRY_CONFIG,
				"Configure group geometry analysis",
				vj_event_geometry_config,
				3,
				0,
				"Source (0=off,1=motion blobs in the output,2=external points,3=both)",
				0,
				"Motion threshold (1..255)",
				24,
				"Minimum blob size in grid cells (1..100)",
				3,
				NULL);

	index_map_[VIMS_GEOMETRY_POINTS]	=	_new_event(
				"%s",
				VIMS_GEOMETRY_POINTS,
				"Set external geometry points",
				vj_event_geometry_points,
				1,
				VIMS_LONG_PARAMS,
				"Points as 'x y x y ...', 0..1000 across the frame, at most 64; empty clears; points expire after 1 second",
				NULL,
				NULL);

	index_map_[VIMS_CHAIN_SET_ENTRY]			=	_new_event(
				"%d",
				VIMS_CHAIN_SET_ENTRY,
				"Set Chain Index",
				vj_event_chain_entry_select,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Index value",
				0,
				NULL );

	index_map_[VIMS_OUTPUT_Y4M_START]			=	_new_event(
				"%s",
				VIMS_OUTPUT_Y4M_START,
				"(OUT) Write video output to (special) file in yuv4mpeg format", 
				vj_event_output_y4m_start,
				1,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS ,
				"Filename",
				NULL,
				NULL );
	index_map_[VIMS_OUTPUT_Y4M_STOP]			=	_new_event(
				NULL,
				VIMS_OUTPUT_Y4M_STOP,
				"(OUT) Stop writing video output to yuv4mpeg file",
				vj_event_output_y4m_stop,
				0,
				VIMS_ALLOW_ANY,
				NULL );
    index_map_[VIMS_TOGGLE_TRANSITIONS]         =   _new_event(
                "%d",
                VIMS_TOGGLE_TRANSITIONS,
                "Toggle global sample/stream transitioning",
                vj_event_toggle_transitions,
                1,
                VIMS_ALLOW_ANY,
                SAMPLE_STREAM_ID_HELP,
				0,
				NULL );
#ifdef HAVE_SDL
	index_map_[VIMS_RESIZE_SDL_SCREEN]			=	_new_event(
				"%d %d %d %d",
				VIMS_RESIZE_SDL_SCREEN,
				"(OUT) Resize/show SDL video window, or hide it with 0 0",
				vj_event_set_screen_size,
				4,
				VIMS_REQUIRE_ALL_PARAMS,
				"Width (0 with height 0 hides window)",
				0,
				"Height (0 with width 0 hides window)",
				0,
				"X position (-1 keeps current)",
				-1,
				"Y position (-1 keeps current)",
				-1,
				NULL );
#endif
	index_map_[VIMS_SET_PLAY_MODE]				=	_new_event(
				"%d",
				VIMS_SET_PLAY_MODE,
				"Change playback mode",
				vj_event_set_play_mode,
				1,
				VIMS_ALLOW_ANY,
				"Playback mode (0=sample,1=stream,2=plain)",
				0 );
	index_map_[VIMS_SET_MODE_AND_GO]			=	_new_event(
				"%d %d",
				VIMS_SET_MODE_AND_GO,
				"Play sample / stream",
				vj_event_set_play_mode_go,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Source type (0=sample,1=stream)",
				0,
				NULL );
	index_map_[VIMS_SWITCH_SAMPLE_STREAM]			=	_new_event(
				NULL,
				VIMS_SWITCH_SAMPLE_STREAM,
				"Switch between sample and stream playback",
				vj_event_switch_sample_tag,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_AUDIO_DISABLE]				=	_new_event(
				NULL,
				VIMS_AUDIO_DISABLE,
				"Disable audio playback",
				vj_event_disable_audio,
				0,
				VIMS_ALLOW_ANY ,
				NULL );

	index_map_[VIMS_AUDIO_TOGGLE_MUTE]				=	_new_event(
				"%d",
				VIMS_AUDIO_TOGGLE_MUTE,
				"Mute/Unmute Audio",
				vj_event_toggle_audio_mute,
				1,
				VIMS_ALLOW_ANY,
				"0=off,1=on",
				0,
				NULL );

	index_map_[VIMS_AUDIO_ENABLE]				=	_new_event(
				NULL,
				VIMS_AUDIO_ENABLE,
				"Enable audio playback",
				vj_event_enable_audio,
				0,
				VIMS_ALLOW_ANY ,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_TOGGLE]		=	_new_event(
				NULL,
				VIMS_AUDIO_BEAT_TOGGLE,
				"Toggle JACK audio beat detector",
				vj_event_audio_beat_toggle,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_STATUS]		=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_STATUS,
				"Enable or disable JACK audio beat detector",
				vj_event_audio_beat_enable,
				1,
				VIMS_ALLOW_ANY,
				"Enabled state, 0 or 1",
				1,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_CONFIG]		=	_new_event(
				"%d %d %d %d",
				VIMS_AUDIO_BEAT_CONFIG,
				"Configure JACK audio beat detector",
				vj_event_audio_beat_config,
				4,
				VIMS_REQUIRE_ALL_PARAMS,
				"Hold duration in milliseconds",
				90,
				"Cooldown duration in milliseconds",
				240,
				"Beat detection threshold",
				145,
				"Input channel count",
				2,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_FREEZE]		=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_FREEZE,
				"Set JACK audio beat hold duration",
				vj_event_audio_beat_freeze,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Hold duration in milliseconds",
				90,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_COOLDOWN]		=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_COOLDOWN,
				"Set JACK audio beat cooldown duration",
				vj_event_audio_beat_cooldown,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Cooldown duration in milliseconds",
				240,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_THRESHOLD]	=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_THRESHOLD,
				"Set JACK audio beat detection threshold",
				vj_event_audio_beat_threshold,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Beat detection threshold",
				145,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_CHANNELS]		=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_CHANNELS,
				"Set JACK audio beat input channels",
				vj_event_audio_beat_channels,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Input channel count",
				2,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_ACTION]		=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_ACTION,
				"Set JACK audio beat action mode",
				vj_event_audio_beat_action,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Action: 0=none, 2=auto-fx, 3=break-beat+auto-fx, 4=break-beat",
				2,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_PULSE]		=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_PULSE,
				"Set JACK audio beat pulse duration",
				vj_event_audio_beat_pulse,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Pulse duration in milliseconds",
				180,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_GATE]		=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_GATE,
				"Set JACK audio beat gate duration",
				vj_event_audio_beat_gate,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Gate duration in milliseconds",
				90,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_AUTO_MODE]	=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_AUTO_MODE,
				"Set JACK audio beat auto-fx mode",
				vj_event_audio_beat_auto_mode,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Auto-fx mode: 0=off, 1=primary, 2=primary+motion, 3=primary+motion+memory, 4=chaos",
				2,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_AUTO_AMOUNT]	=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_AUTO_AMOUNT,
				"Set JACK audio beat auto-fx amount",
				vj_event_audio_beat_auto_amount,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Auto-fx amount, 0-100 normal UI range, 101-300 VIMS performance overdrive",
				75,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_AUTO_RESET]	=	_new_event(
				NULL,
				VIMS_AUDIO_BEAT_AUTO_RESET,
				"Reset JACK audio beat auto-fx mapping",
				vj_event_audio_beat_auto_reset,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_UI_CONFIG]	=	_new_event(
				"%d %d %d %d %d %d %d %d %d %d %d %d %d",
				VIMS_AUDIO_BEAT_UI_CONFIG,
				"Configure JACK audio beat detector for UI",
				vj_event_audio_beat_ui_config,
				13,
				VIMS_ALLOW_ANY,
				"Enabled state, 0 or 1",
				1,
				"Action: 0=none, 2=auto-fx, 3=break-beat+auto-fx, 4=break-beat",
				2,
				"Hold duration in milliseconds",
				90,
				"Cooldown duration in milliseconds",
				240,
				"Beat detection threshold",
				145,
				"Input channel count",
				2,
				"Pulse duration in milliseconds",
				180,
				"Gate duration in milliseconds",
				90,
				"Auto-fx mode: 0=off, 1=primary, 2=primary+motion, 3=primary+motion+memory, 4=chaos",
				2,
				"Auto-fx amount, 0-100",
				75,
				"Scratch sensitivity, 0-100",
				50,
				"Source-loss pause, 0 or 1",
				1,
				"Monitor latency in milliseconds (-1=auto, 0-64=manual)",
				-1,
				NULL );

index_map_[VIMS_AUDIO_SYNC_STATUS] = _new_event(
                "%d",
                VIMS_AUDIO_SYNC_STATUS,
                "Enable or disable audio sync/control",
                vj_event_audio_sync_status,
                1,
                VIMS_ALLOW_ANY,
                "Enabled state, 0 or 1",
                1,
                NULL );

    index_map_[VIMS_AUDIO_SYNC_MODE] = _new_event(
                "%d",
                VIMS_AUDIO_SYNC_MODE,
                "Set audio sync/controller mode",
                vj_event_audio_sync_mode,
                1,
                VIMS_ALLOW_ANY,
                "Mode: 0=off,1=external analysis,2=tempo bridge/master tempo audio,3=track align,4=monitor external passthrough,5=tempo follow controller",
                1,
                NULL );

    index_map_[VIMS_AUDIO_SYNC_JACK] = _new_event(
                "%d %d",
                VIMS_AUDIO_SYNC_JACK,
                "Use JACK input as audio sync/control source",
                vj_event_audio_sync_jack,
                2,
                VIMS_ALLOW_ANY,
                "Mode: 1=external analysis,2=tempo bridge/master tempo audio,3=track align,4=monitor external passthrough,5=tempo follow controller",
                1,
                "Input channel count",
                2,
                NULL );

    index_map_[VIMS_AUDIO_SYNC_WAV] = _new_event(
                "%d %d %s",
                VIMS_AUDIO_SYNC_WAV,
                "Use WAV file as audio sync/control source",
                vj_event_audio_sync_wav,
                3,
                VIMS_LONG_PARAMS,
                "Mode: 1=external analysis,2=tempo bridge/master tempo audio,3=track align,4=monitor external passthrough,5=tempo follow controller",
                2,
                "Loop WAV source, 0 or 1",
                0,
                "Path to WAV file (PCM 8/16/24/32-bit or 32/64-bit float, mono or stereo)",
                NULL,
                NULL );


    index_map_[VIMS_AUDIO_SYNC_WAV_PROFILE_SET] = _new_event(
                "%d %d %s",
                VIMS_AUDIO_SYNC_WAV_PROFILE_SET,
                "Store a reusable global WAV sync profile",
                vj_event_audio_sync_wav_profile_set,
                3,
                VIMS_LONG_PARAMS,
                "WAV profile slot, 1-4",
                1,
                "Loop WAV source, 0 or 1",
                0,
                "Path to WAV file (PCM 8/16/24/32-bit or 32/64-bit float, mono or stereo)",
                NULL,
                NULL );

    index_map_[VIMS_AUDIO_SYNC_WAV_PROFILE_CLEAR] = _new_event(
                "%d",
                VIMS_AUDIO_SYNC_WAV_PROFILE_CLEAR,
                "Clear a global WAV sync profile",
                vj_event_audio_sync_wav_profile_clear,
                1,
                VIMS_ALLOW_ANY,
                "WAV profile slot, 1-4",
                1,
                NULL );

    index_map_[VIMS_SAMPLE_AUDIO_SYNC_SET] = _new_event(
                "%d %d %d %d %d %d",
                VIMS_SAMPLE_AUDIO_SYNC_SET,
                "Bind a sample to an audio sync source",
                vj_event_sample_audio_sync_set,
                6,
                VIMS_ALLOW_ANY,
                SAMPLE_ID_HELP,
                0,
                "Sample audio source: 0=original/video audio, 1=JACK external, 2=WAV profile, 3=silence",
                0,
                "WAV profile slot: 0=off/not used, 1-4=global WAV profile",
                0,
                "Sample audio sync mode: 0=off, 1=queue/monitor, 2=track-align, 3=analyze, 4=clean monitor, 5=monitor+trickplay, 6=tempo follow, 7=tempo bridge",
                0,
                "Video/sample frame anchor",
                0,
                "WAV anchor position in milliseconds",
                0,
                NULL );

    index_map_[VIMS_SAMPLE_AUDIO_SYNC_CLEAR] = _new_event(
                "%d",
                VIMS_SAMPLE_AUDIO_SYNC_CLEAR,
                "Clear sample audio sync binding",
                vj_event_sample_audio_sync_clear,
                1,
                VIMS_ALLOW_ANY,
                SAMPLE_ID_HELP,
                0,
                NULL );

    index_map_[VIMS_SAMPLE_AUDIO_SYNC_REARM] = _new_event(
                "%d",
                VIMS_SAMPLE_AUDIO_SYNC_REARM,
                "Re-arm the current sample audio sync binding from the current frame",
                vj_event_sample_audio_sync_rearm,
                1,
                VIMS_ALLOW_ANY,
                SAMPLE_ID_HELP,
                0,
                NULL );

    index_map_[VIMS_SAMPLE_AUDIO_SYNC_APPLY_LOCK] = _new_event(
                "%d",
                VIMS_SAMPLE_AUDIO_SYNC_APPLY_LOCK,
                "Track Align with a confident correction: fold the stored correction of the WAV route into its anchors, clear it and re-arm once; otherwise nothing changes",
                vj_event_sample_audio_sync_apply_lock,
                1,
                VIMS_ALLOW_ANY,
                SAMPLE_ID_HELP,
                0,
                NULL );

    index_map_[VIMS_AUDIO_SYNC_WAV_SLOT_INFO] = _new_event(
                NULL,
                VIMS_AUDIO_SYNC_WAV_SLOT_INFO,
                "GUI: Get the WAV profile slots; one line per slot: slot used length_ms rate channels bits playable path_len path",
                vj_event_audio_sync_wav_slot_info,
                0,
                VIMS_ALLOW_ANY,
                NULL );

    index_map_[VIMS_AUDIO_SYNC_WAV_PEAKS] = _new_event(
                "%d %d %d %d",
                VIMS_AUDIO_SYNC_WAV_PEAKS,
                "GUI: Get waveform peaks of a WAV profile slot; reply: status generation from_ms to_ms buckets hex(min,max int8+128 per bucket); status 1 = pending, ask again",
                vj_event_audio_sync_wav_peaks,
                4,
                VIMS_ALLOW_ANY,
                "WAV profile slot, 1-4",
                1,
                "From position in milliseconds",
                0,
                "To position in milliseconds (exclusive)",
                0,
                "Number of buckets, 1-4096",
                1024,
                NULL );

    index_map_[VIMS_SAMPLE_AUDIO_PEAKS] = _new_event(
                "%d %d %d %d",
                VIMS_SAMPLE_AUDIO_PEAKS,
                "GUI: Get waveform peaks of the sample's original audio; frames as in the sample start/end and playback position, clamped to the sample range; reply as WAV peaks with from/to in frames",
                vj_event_sample_audio_peaks,
                4,
                VIMS_ALLOW_ANY,
                SAMPLE_ID_HELP,
                0,
                "Start frame (inclusive)",
                0,
                "End frame (inclusive)",
                0,
                "Number of buckets, 1-4096",
                1024,
                NULL );

    index_map_[VIMS_AUDIO_MUX_WAV] = _new_event(
                "%d %d %d %d",
                VIMS_AUDIO_MUX_WAV,
                "Mux a WAV slot into a new copy of the sample's clip, in the background; the copy is added as a new sample",
                vj_event_audio_mux_wav,
                4,
                VIMS_ALLOW_ANY,
                SAMPLE_ID_HELP,
                0,
                "WAV profile slot 1-4, 0 = the slot the sample is bound to",
                0,
                "WAV time in milliseconds at the first frame, -1 = from the sample's anchor pair",
                -1,
                "Mode: 0 = replace the audio, 1 = mix with the original audio",
                0,
                NULL );

    index_map_[VIMS_AUDIO_MUX_AUTO] = _new_event(
                "%d",
                VIMS_AUDIO_MUX_AUTO,
                "Mux finished recordings of a sample with an audible WAV route with that WAV",
                vj_event_audio_mux_auto,
                1,
                VIMS_ALLOW_ANY,
                "0 = off, 1 = on",
                0,
                NULL );

    index_map_[VIMS_AUDIO_SYNC_TARGET] = _new_event(
                "%d %d %d",
                VIMS_AUDIO_SYNC_TARGET,
                "Set target clock for tempo bridge/master-tempo audio or tempo follow",
                vj_event_audio_sync_target,
                3,
                VIMS_ALLOW_ANY,
                "Target BPM x10, e.g. 1280 = 128.0 BPM",
                1200,
                "Target beat phase percent, 0..100",
                0,
                "Target clock confidence percent, 0..100",
                100,
                NULL );

    index_map_[VIMS_AUDIO_SYNC_CORRECTION] = _new_event(
                "%d",
                VIMS_AUDIO_SYNC_CORRECTION,
                "Set tempo bridge/follow controller correction limit",
                vj_event_audio_sync_correction,
                1,
                VIMS_ALLOW_ANY,
                "Maximum tempo-follow correction percent, 0..25",
                4,
                NULL );

    index_map_[VIMS_AUDIO_SYNC_PRINT] = _new_event(
                NULL,
                VIMS_AUDIO_SYNC_PRINT,
                "Print audio sync/control state",
                vj_event_audio_sync_print,
                0,
                VIMS_ALLOW_ANY,
                NULL );


	index_map_[VIMS_AUDIO_BEAT_SCRATCH_SENSITIVITY]	=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_SCRATCH_SENSITIVITY,
				"Set JACK audio beat scratch sensitivity",
				vj_event_audio_beat_scratch_sensitivity,
				1,
				VIMS_ALLOW_ANY,
				"Scratch sensitivity, 0-100",
				50,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_SOURCE_LOSS_PAUSE]	=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_SOURCE_LOSS_PAUSE,
				"Set JACK audio beat source-loss pause",
				vj_event_audio_beat_source_loss_pause,
				1,
				VIMS_ALLOW_ANY,
				"Source-loss pause, 0 or 1",
				1,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_MONITOR_LATENCY]	=	_new_event(
				"%d",
				VIMS_AUDIO_BEAT_MONITOR_LATENCY,
				"Set JACK monitor heard latency for audio beat (-1=auto)",
				vj_event_audio_beat_monitor_latency,
				1,
				VIMS_ALLOW_ANY,
				"Monitor latency in milliseconds (-1=auto, 0-64=manual)",
				-1,
				NULL );


	index_map_[VIMS_AUDIO_MIX_MODE]		=	_new_event(
				"%d",
				VIMS_AUDIO_MIX_MODE,
				"Set audio mixer mode",
				vj_event_audio_mix_mode,
				1,
				VIMS_ALLOW_ANY,
				"Mode: 0=follow route, 1=original only, 2=external provider only, 3=original + external provider",
				0,
				NULL );

	index_map_[VIMS_AUDIO_MIX_CROSSFADE]	=	_new_event(
				"%d",
				VIMS_AUDIO_MIX_CROSSFADE,
				"Set original/external-provider audio crossfade",
				vj_event_audio_mix_crossfade,
				1,
				VIMS_ALLOW_ANY,
				"Crossfade 0=original, 50=equal-power blend, 100=external provider",
				0,
				NULL );

	index_map_[VIMS_AUDIO_MASTER_DYNAMICS]	=	_new_event(
				"%d %d %d",
				VIMS_AUDIO_MASTER_DYNAMICS,
				"Set the master dynamics of the audio output (after the master volume)",
				vj_event_audio_master_dynamics,
				3,
				VIMS_ALLOW_ANY,
				"Mode: 0=hard clip at full scale, 1=soft clip, 2=soft clip and look-ahead limiter (3 ms latency)",
				1,
				"Ceiling in 0.1 dBFS (-120..0)",
				-10,
				"Limiter release in ms (10..2000)",
				120,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_STATE]		=	_new_event(
				NULL,
				VIMS_AUDIO_BEAT_STATE,
				"Send JACK audio beat detector state",
				vj_event_audio_beat_state,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_AUDIO_BEAT_PRINT]		=	_new_event(
				NULL,
				VIMS_AUDIO_BEAT_PRINT,
				"Print JACK audio beat detector status",
				vj_event_audio_beat_status,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	
	index_map_[VIMS_EDITLIST_PASTE_AT]			=	_new_event(
				"%d",
				VIMS_EDITLIST_PASTE_AT,
				"Paste clipboard before an EDL frame; position equal to frame count appends",
				vj_event_el_paste_at,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"EDL insertion position (0..frame count)",
				0,
				NULL );
	index_map_[VIMS_EDITLIST_MOVE_RANGE]			=	_new_event(
				"%d %d %d",
				VIMS_EDITLIST_MOVE_RANGE,
				"Move an inclusive EDL frame range to an insertion boundary",
				vj_event_el_move_range,
				3,
				VIMS_REQUIRE_ALL_PARAMS,
				"Inclusive EDL start position",
				0,
				"Inclusive EDL end position",
				0,
				"EDL insertion boundary (0..frame count)",
				0,
				NULL );
	index_map_[VIMS_EDITLIST_CUT]				=	_new_event(
				"%d %d",
				VIMS_EDITLIST_CUT,
				"Cut an inclusive EDL frame range to the clipboard",
				vj_event_el_cut,
				2,
				VIMS_REQUIRE_ALL_PARAMS,	
				"EDL start position",
				0,
				"EDL end position",
				0,
				NULL );
	index_map_[VIMS_EDITLIST_COPY]				=	_new_event(
				"%d %d",
				VIMS_EDITLIST_COPY,
				"Copy an inclusive EDL frame range to the clipboard",
				vj_event_el_copy,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"EDL start position",
				0,
				"EDL end position",
				0,
				NULL );
	index_map_[VIMS_EDITLIST_CROP]				=	_new_event(
				"%d %d",
				VIMS_EDITLIST_CROP,
				"Keep only an inclusive EDL frame range",
				vj_event_el_crop,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"EDL start position",
				0,
				"EDL end position",
				0,
				NULL );
	index_map_[VIMS_EDITLIST_DEL]				=	_new_event(
				"%d %d",
				VIMS_EDITLIST_DEL,
				"Delete an inclusive EDL frame range (no undo!)",
				vj_event_el_del,
				2,	
				VIMS_REQUIRE_ALL_PARAMS,
				"EDL start position",
				0,
				"EDL end position",
				0,
				NULL );
	index_map_[VIMS_EDITLIST_SAVE]				=	_new_event(
				"%d %d %s",
				VIMS_EDITLIST_SAVE,
				"Save (selection of) edit descision list to new file",
				vj_event_el_save_editlist,
				3,
				VIMS_LONG_PARAMS | VIMS_ALLOW_ANY,
				"Inclusive EDL start position",
				0,
				"Inclusive EDL end position (-1=final frame)",
				0,
				"Filename",
				NULL,
				NULL );
	index_map_[VIMS_EDITLIST_LOAD]				=	_new_event(
				"%s",
				VIMS_EDITLIST_LOAD,
				"Load edit descision list from file",
				vj_event_el_load_editlist,
				1,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				"Filename",
				NULL,
				NULL );
	index_map_[VIMS_EDITLIST_ADD]				=	_new_event(
				"%s",
				VIMS_EDITLIST_ADD,
				"Add video file to edit descision list",
				vj_event_el_add_video,
				1,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				"Filename",
				NULL,
				NULL );
	index_map_[VIMS_EDITLIST_ADD_SAMPLE]			=	_new_event(
				"%d %s",
				VIMS_EDITLIST_ADD_SAMPLE,
				"GUI: Append a file to the plain EDL and create a new sample",
				vj_event_el_add_video_sample,
				2,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				"existing or new ID",
				0,
				"Filename",
				NULL,
				NULL );
	index_map_[VIMS_STREAM_LIST]				=	_new_event(
				"%d",
				VIMS_STREAM_LIST,
				"GUI: Get a list of all streams",
				vj_event_send_tag_list,
				1,
				VIMS_ALLOW_ANY,
				"stream offset",
				0,
				NULL );

	index_map_[VIMS_TRACK_LIST]				=	_new_event(
				NULL,
				VIMS_TRACK_LIST,
				"GUI: Get a list of all tracks",
				vj_event_send_track_list,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_WORKINGDIR]				=	_new_event(
				"%d",
				VIMS_WORKINGDIR,
				"GUI: Get all video files starting in cwd",
				vj_event_send_working_dir,
				1,
				VIMS_ALLOW_ANY,
				"(unused)",
				0,
				NULL );


	index_map_[VIMS_SAMPLE_LIST]				=	_new_event(
				"%d",
				VIMS_SAMPLE_LIST,
				"GUI: Get a list of all samples",
				vj_event_send_sample_list,
				1,
				VIMS_ALLOW_ANY,
				"sample offset",
				0,
				NULL );
#ifdef HAVE_XML2
	index_map_[VIMS_GET_SAMPLELIST]			=	_new_event(
				NULL,
				VIMS_GET_SAMPLELIST,
				"GUI: Get current samplelist as base64 encoded XML",
				vj_event_send_samplelist_blob,
				0,
				VIMS_ALLOW_ANY,
				NULL );
#endif
	index_map_[VIMS_SAMPLE_INFO]				=	_new_event(
				"%d %d",
				VIMS_SAMPLE_INFO,
				"GUI: Get sample or stream information (unadivsed!)",
				vj_event_send_sample_info,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Source Type (0=sample,1=stream)",
				0,
				NULL );
	index_map_[VIMS_SAMPLE_OPTIONS]				=	_new_event(
				"%d %d",
				VIMS_SAMPLE_OPTIONS,
				"GUI: Get sample options",
				vj_event_send_sample_options,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Source Type (0=sample,1=stream)",
				0,
				NULL );
	index_map_[VIMS_EDITLIST_LIST]				=	_new_event(
				NULL,
				VIMS_EDITLIST_LIST,
				"GUI: Get EDL",
				vj_event_send_editlist,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_BUNDLE]					=	_new_event(
				"%d",
				VIMS_BUNDLE,
				"Execute VIMS bundle", 
				vj_event_do_bundled_msg,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Bundle ID",
				0,
				NULL );
#ifdef HAVE_XML2
	index_map_[VIMS_BUNDLE_FILE]				=	_new_event(	
				"%s",
				VIMS_BUNDLE_FILE,
				"Veejay load action file",
				vj_event_read_file,
				1,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				"Filename",
				NULL ,
				NULL );
	index_map_[VIMS_BUNDLE_SAVE]				=	_new_event(
				"%d %s",
				VIMS_BUNDLE_SAVE,
				"Veejay save action file",
				vj_event_write_actionfile,
				2,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				"Mode (0=only Bundles,1=save edl/sample list)",
				0,
				"Filename",
				NULL,
				NULL );	
#endif
	index_map_[VIMS_BUNDLE_DEL]				=	_new_event(
				"%d",
				VIMS_BUNDLE_DEL,
				"Delete a VIMS bundle",
				vj_event_bundled_msg_del,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Bundle ID",
				0,
				NULL );
	index_map_[VIMS_BUNDLE_LIST]				=	_new_event(
				NULL,
				VIMS_BUNDLE_LIST,
				"GUI: Get all bundles",
				vj_event_send_bundles,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[ VIMS_KEYLIST ]				=	_new_event(
				NULL,
				VIMS_KEYLIST,
				"GUI: Get all keys",
				vj_event_send_keylist,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_DEVICE_LIST]				=	_new_event(
				NULL,
				VIMS_DEVICE_LIST,
				"GUI: Get all devices and their locations",	
				vj_event_send_devicelist,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_VIMS_LIST]				=	_new_event(
				NULL,
				VIMS_VIMS_LIST,
				"GUI: Get all VIMS events",	
				vj_event_send_vimslist,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_BUNDLE_ADD]				=	_new_event(
				"%d %s",	
				VIMS_BUNDLE_ADD,
				"Add a new bundle to the event list",
				vj_event_bundled_msg_add,
				2,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				"Bundle ID (0=new, 1=overwrite existing)",
				0,
				"VIMS text",
				0,
				NULL );

	index_map_[VIMS_CALI_IMAGE]				=	_new_event(
				"%d %d",	
				VIMS_CALI_IMAGE,
				"GUI: Get Calibrated image (raw)",
				vj_event_get_cali_image,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"ID",
				0,
				"Type",
				0,
				NULL );

	index_map_[VIMS_BUNDLE_CAPTURE]				=	_new_event(
				NULL,
				VIMS_BUNDLE_CAPTURE,
				"Capture Effect Chain to a new Bundle",
				vj_event_quick_bundle,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	
	index_map_[VIMS_CHAIN_LIST]				=	_new_event(
				"%d",
				VIMS_CHAIN_LIST,
				"GUI: Get effect chain",
				vj_event_send_chain_list,
				1,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				NULL );

	index_map_[VIMS_SAMPLE_STACK]				=	_new_event(
				"%d",
				VIMS_SAMPLE_STACK,
				"Get sample stack details",
				vj_event_send_sample_stack,
				1,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				NULL );

	index_map_[VIMS_GET_FEEDBACK]				=	_new_event(
				NULL,
				VIMS_GET_FEEDBACK,
				"GUI: Get feedback enabled",
				vj_event_get_feedback,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_GET_STREAM_ARGS]			=	_new_event(
				"%d",
				VIMS_GET_STREAM_ARGS,
				"GUI: Get generator or calibration source parameters",
				vj_event_send_stream_args,
				1,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				NULL );

	index_map_[VIMS_GET_GENERATORS]				=	_new_event(
				NULL,
				VIMS_GET_GENERATORS,
				"Get all generator plugins",
				vj_event_send_generator_list,
				0,
				VIMS_ALLOW_ANY,
				NULL );
				

	index_map_[VIMS_CHAIN_GET_ENTRY]			=	_new_event(
				"%d %d",
				VIMS_CHAIN_GET_ENTRY,
				"GUI: Get effect chain index details",
				vj_event_send_chain_entry,
				2,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index",
				-1,
				NULL );

	index_map_[VIMS_CHAIN_GET_PARAMETERS]			=	_new_event(
				"%d %d",
				VIMS_CHAIN_GET_PARAMETERS,
				"GUI: Get effect chain index details (incl. min/max/default)",
				vj_event_send_chain_entry_parameters,
				2,
				VIMS_ALLOW_ANY,
				SAMPLE_STREAM_ID_HELP,
				0,
				"Chain Index",
				-1,
				NULL );


	index_map_[VIMS_EFFECT_LIST]				=	_new_event(
				NULL,
				VIMS_EFFECT_LIST,
				"GUI: Get all effects",
				vj_event_send_effect_list,
				0,
				VIMS_ALLOW_ANY );

	index_map_[VIMS_PROMOTION]				=	_new_event(
				NULL,
				VIMS_PROMOTION,
				"Tell client of new samples immediately after creation (reloaded)",
				vj_event_promote_me,
				0,
				VIMS_ALLOW_ANY );

	index_map_[VIMS_VIDEO_INFORMATION]			=	_new_event(
				NULL,
				VIMS_VIDEO_INFORMATION,
				"GUI: Get video information details",
				vj_event_send_video_information,
				0,
				VIMS_ALLOW_ANY );
#ifdef HAVE_SDL
	index_map_[VIMS_BUNDLE_ATTACH_KEY]			=	_new_event(
				"%d %d %d %s",
				VIMS_BUNDLE_ATTACH_KEY,
				"Attach/Detach a Key to VIMS Event",
				vj_event_attach_detach_key,
				4,
				VIMS_ALLOW_ANY,
				"VIMS ID",
				0,
				"SDL Key symbol",
				0,
				"SDL Key modifier (0=none,1=alt,2=ctrl,3=shift)",
				0,
				"VIMS message",
				NULL,
				NULL );

#endif
#ifdef USE_SWSCALER
	index_map_[VIMS_RGB24_IMAGE]				=	_new_event(
				"%d %d %d",	
				VIMS_RGB24_IMAGE,
				"GUI: Get scaled preview image (program, alpha, or current video before projection)",
				vj_event_get_scaled_image,
				3,
				VIMS_ALLOW_ANY,
				"Width",
				0,
				"Height",
				0,
				"View mode (0=program legacy, 1=alpha legacy, 2=current video before projection)",
				0,
				NULL );
#else
#ifdef USE_GDK_PIXBUF
		index_map_[VIMS_RGB24_IMAGE]				=	_new_event(
				"%d %d %d",	
				VIMS_RGB24_IMAGE,
				"GUI: Get scaled preview image (program, alpha, or current video before projection)",
				vj_event_get_scaled_image,
				3,
				VIMS_ALLOW_ANY,
				"Width",
				0,
				"Height",
				0,
				"View mode (0=program legacy, 1=alpha legacy, 2=current video before projection)",
				0,
				NULL );
#endif
#endif
#ifdef USE_GDK_PIXBUF
	index_map_[VIMS_SCREENSHOT]				=	_new_event(
				"%d %d %s",
				VIMS_SCREENSHOT,
				"Save output frame to file",
				vj_event_screenshot,
				3,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				"Width",
				0,
				"Height",
				0,
				"Filename",
				NULL,
				NULL );
#else
#ifdef HAVE_JPEG
	index_map_[VIMS_SCREENSHOT]				=	_new_event(
				"%d %d %s",
				VIMS_SCREENSHOT,
				"Save output frame to file",
				vj_event_screenshot,
				3,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				"Width",
				0,
				"Height",
				0,
				"Filename",
				NULL,
				NULL );
#endif
#endif
	index_map_[VIMS_GET_SAMPLE_IMAGE]				=	_new_event(
				"%d %d %d %d",	
				VIMS_GET_SAMPLE_IMAGE,
				"GUI: Get preview image from sample (raw RGB24)",
				vj_event_get_sample_image,
				4,
				VIMS_ALLOW_ANY,
				"ID",
				0,
				"Type",
				0,
				"Width",
				0,
				"Height",
				0,
				NULL );

	index_map_[VIMS_CHAIN_TOGGLE_ALL]			=	_new_event(
				"%d",
				VIMS_CHAIN_TOGGLE_ALL,
				"Enable or disable Effect Chain for ALL samples or streams",
				vj_event_all_samples_chain_toggle,
				1,	
				VIMS_REQUIRE_ALL_PARAMS,
				"On = 1, Off = 0",
				0,
				NULL );
	index_map_[VIMS_SAMPLE_UPDATE]				=	_new_event(
				"%d %d %d",
				VIMS_SAMPLE_UPDATE,
				"Set sample's starting and ending position",
				vj_event_sample_rel_start,
				3,
				VIMS_REQUIRE_ALL_PARAMS,
				SAMPLE_ID_HELP,
				0,
				"Starting position",
				0,
				"Ending position",
				0,
				NULL );
	index_map_[VIMS_STREAM_SET_LENGTH]			=	_new_event(
				"%d",
				VIMS_STREAM_SET_LENGTH,
				"Set ficticious stream length",
				vj_event_stream_set_length,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Number of frames",
				0,
				NULL);
	index_map_[VIMS_STREAM_SET_BUFFER_LENGTH]	=	_new_event(
				"%d %d",
				VIMS_STREAM_SET_BUFFER_LENGTH,
				"Set raw-frame trickplay buffer length for stream",
				vj_event_stream_set_buffer_length,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Number of buffered frames (0 disables)",
				0,
				NULL);

	index_map_[VIMS_STREAM_BUFFER_FORWARD]	=	_new_event(
				"%d",
				VIMS_STREAM_BUFFER_FORWARD,
				"Play buffered stream forward",
				vj_event_stream_buffer_forward,
				1,
				VIMS_ALLOW_ANY,
				STREAM_ID_HELP,
				0,
				NULL);

	index_map_[VIMS_STREAM_BUFFER_BACKWARD]	=	_new_event(
				"%d",
				VIMS_STREAM_BUFFER_BACKWARD,
				"Play buffered stream backward",
				vj_event_stream_buffer_backward,
				1,
				VIMS_ALLOW_ANY,
				STREAM_ID_HELP,
				0,
				NULL);

	index_map_[VIMS_STREAM_BUFFER_STOP]	=	_new_event(
				"%d",
				VIMS_STREAM_BUFFER_STOP,
				"Pause buffered stream",
				vj_event_stream_buffer_stop,
				1,
				VIMS_ALLOW_ANY,
				STREAM_ID_HELP,
				0,
				NULL);

	index_map_[VIMS_STREAM_BUFFER_SET_SPEED]	=	_new_event(
				"%d %d",
				VIMS_STREAM_BUFFER_SET_SPEED,
				"Set buffered stream trickplay speed",
				vj_event_stream_buffer_set_speed,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Signed frame step",
				1,
				NULL);

	index_map_[VIMS_STREAM_BUFFER_SET_SLOW]	=	_new_event(
				"%d %d",
				VIMS_STREAM_BUFFER_SET_SLOW,
				"Set buffered stream frame repeat",
				vj_event_stream_buffer_set_slow,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Frame repeat",
				1,
				NULL);

	index_map_[VIMS_STREAM_BUFFER_SET_FRAME]	=	_new_event(
				"%d %d",
				VIMS_STREAM_BUFFER_SET_FRAME,
				"Goto buffered stream frame",
				vj_event_stream_buffer_set_frame,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Buffered frame index",
				0,
				NULL);

	index_map_[VIMS_STREAM_BUFFER_SKIP_FRAME]	=	_new_event(
				"%d %d",
				VIMS_STREAM_BUFFER_SKIP_FRAME,
				"Skip buffered stream frames",
				vj_event_stream_buffer_skip_frame,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Signed frame increment",
				1,
				NULL);

	index_map_[VIMS_STREAM_BUFFER_SKIP_SECOND]	=	_new_event(
				"%d %d",
				VIMS_STREAM_BUFFER_SKIP_SECOND,
				"Skip buffered stream seconds forward",
				vj_event_stream_buffer_skip_second,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Number of seconds",
				1,
				NULL);

	index_map_[VIMS_STREAM_BUFFER_PREV_SECOND]	=	_new_event(
				"%d %d",
				VIMS_STREAM_BUFFER_PREV_SECOND,
				"Skip buffered stream seconds backward",
				vj_event_stream_buffer_prev_second,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Number of seconds",
				1,
				NULL);

	index_map_[VIMS_STREAM_SET_BRIGHTNESS]			=	_new_event(
				"%d %d",
				VIMS_STREAM_SET_BRIGHTNESS,
				"Set brightness value for Video4linux stream",
				vj_event_v4l_set_brightness,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Value 0-65535",	
				0,
				NULL );
	index_map_[VIMS_STREAM_SET_CONTRAST]			=	_new_event(
				"%d %d",
				VIMS_STREAM_SET_CONTRAST,
				"Set constrast value for Video4linux stream",
				vj_event_v4l_set_contrast,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Value 0-65535",	
				0,
				NULL );

	index_map_[VIMS_STREAM_SET_V4LCTRL]		=	_new_event(
				"%d %d %s",
				VIMS_STREAM_SET_V4LCTRL,
				"Set v4l property [brightness,contrast,saturation,hue,gain,gamma,red_balance,blue_balance,auto_white,sharpness,bl_compensate,auto_gain,auto_hue,temperature,fliph,flipv,exposure,black_level,whiteness]",
				vj_event_v4l_set_property,
				3,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Value",
				0,
				"Name",
				NULL,
				NULL );

	index_map_[VIMS_STREAM_SET_HUE]			=	_new_event(
				"%d %d",
				VIMS_STREAM_SET_HUE,
				"Set hue value for Video4linux stream",
				vj_event_v4l_set_hue,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Value 0-65535",	
				0,
				NULL );

	index_map_[VIMS_STREAM_SET_COLOR]			=	_new_event(
				"%d %d",
				VIMS_STREAM_SET_COLOR,
				"Set color value for Video4linux stream",
				vj_event_v4l_set_color,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Value 0-65535",	
				0,
				NULL );
	index_map_[VIMS_STREAM_SET_SATURATION]			=	_new_event(
				"%d %d",
				VIMS_STREAM_SET_SATURATION,
				"Set saturation value for Video4linux stream",
				vj_event_v4l_set_saturation,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Value 0-65535",	
				0,
				NULL );
	index_map_[VIMS_STREAM_SET_WHITE]			=	_new_event(
				"%d %d",
				VIMS_STREAM_SET_WHITE,
				"Set white balance value for Video4linux stream",
				vj_event_v4l_set_white,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				"Value 0-65535",	
				0,
				NULL );
	index_map_[VIMS_STREAM_GET_V4L]			=	_new_event(
				"%d",
				VIMS_STREAM_GET_V4L,
				"GUI: Get video4linux properties",
				vj_event_v4l_get_info,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				STREAM_ID_HELP,
				0,
				NULL );
	index_map_[VIMS_VLOOPBACK_START]		=	_new_event(
				"%d %d %d %d",
				VIMS_VLOOPBACK_START,
				"OUT: Start writing video output to a vloopback device",
				vj_event_vloopback_start,
				4,
				VIMS_ALLOW_ANY,
				"Vloopback pipe number",
				0,
				"Output width (-1 = same as source, 0 = current width setting)",
				-1,
				"Output height (-1 = same as source, 0 = current height setting)",
				-1,
				"Pixel format (0=YUV420P,1=YUV422P,2=YUV444P,3=YUVJ420P,4=YUVJ422P,5=YUVJ444P,6=RGB24,7=BGR24,8=RGB32,9=BGR32,10=ARGB,11=ABGR)",
				-1,
				NULL );

	index_map_[VIMS_VLOOPBACK_STOP]			=	_new_event(
				NULL,
				VIMS_VLOOPBACK_STOP,
				"OUT: Stop writing to vloopback device",
				vj_event_vloopback_stop,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_EFFECT_SET_BG]			=	_new_event(
				NULL,
				VIMS_EFFECT_SET_BG,
				"Take current frame as Mask for this Effect",
				vj_event_effect_set_bg,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_QUIT]				=	_new_event(
				NULL,
				VIMS_QUIT,
				"Quit Veejay (caution!)",
				vj_event_quit,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_CLOSE]				=	_new_event(
				NULL,
				VIMS_QUIT,
				"End sessions with veejay",
				vj_event_linkclose,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_SET_VOLUME]			=	_new_event(
				"%d",
				VIMS_SET_VOLUME,
				"Set master output volume (gain of the JACK output, all audio sources)",
				vj_event_set_volume,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Volume 0-100",
				0,
				NULL );
	index_map_[VIMS_SUSPEND]			=	_new_event(
				NULL,
				VIMS_SUSPEND,
				"Suspend Veejay (caution!)",
				vj_event_suspend,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_DEBUG_LEVEL]			=	_new_event(
				NULL,
				VIMS_DEBUG_LEVEL,
				"More/Less verbosive console output",
				vj_event_debug_level,
				0,
				VIMS_ALLOW_ANY,	
				NULL );
	index_map_[VIMS_SYNC_CORRECTION]		=	_new_event(
				"%d",
				VIMS_SYNC_CORRECTION,
				"Enable/Disable sync correction",
				vj_event_sync_correction,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"On = 1, Off = 0",
				0,
				NULL );
	index_map_[VIMS_FRAMERATE]			=	_new_event(
				"%d",
				VIMS_FRAMERATE,
				"Change playback engine framerate",
				vj_event_set_framerate,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Multiple by 100 (ie. for 25fps, use 2500)",
				0,
				NULL );
	index_map_[VIMS_BEZERK]				=	_new_event(
				NULL,
				VIMS_BEZERK,	
				"Bezerk mode toggle ",
				vj_event_bezerk,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_SAMPLE_MODE]			=	_new_event(
				NULL,
				VIMS_SAMPLE_MODE,
				"Change between box or triangle filter for sampling purposes",
				vj_event_sample_mode,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	index_map_[VIMS_VIDEO_MCAST_START]		=	_new_event(
				"%d",	
				VIMS_VIDEO_MCAST_START,
				"Start built-in UDP multicast server (YUV planar)",
				vj_event_mcast_start,
				1,
				VIMS_ALLOW_ANY,
				"(unused)",
				0,
				NULL );
	index_map_[VIMS_VIDEO_MCAST_STOP]		=	_new_event(
				NULL,
				VIMS_VIDEO_MCAST_STOP,
				"Stop built-in UDP multicast server",
				vj_event_mcast_stop,
				0,
				VIMS_ALLOW_ANY ,
				NULL );
	index_map_[VIMS_GET_FRAME]			=	_new_event(
				"%d",
				VIMS_GET_FRAME,
				"TCP: Send a frame to a connected veejay client",
				vj_event_send_frame,
				1,
				VIMS_ALLOW_ANY,
				"Screen ID",
				-1,
				NULL );

	index_map_[ VIMS_SUB_RENDER ] 		=	_new_event(
				"%d %d",
				VIMS_SUB_RENDER,
				"Render FX chains on mixing sources",
				vj_event_sub_render,
				2,
				VIMS_ALLOW_ANY,
				SAMPLE_ID_HELP,
				0,
                "Render (-1=toggle, 0=off, 1=on)",
                -1,
				NULL );

    index_map_[ VIMS_SUB_RENDER_ENTRY ] 		=	_new_event(
				"%d %d %d",
				VIMS_SUB_RENDER_ENTRY,
				"Render FX chain of mixing source on chain entry",
				vj_event_sub_render_entry,
				3,
				VIMS_ALLOW_ANY,
				SAMPLE_ID_HELP,
				0,
                "Chain entry (-1=current)",
                -1,
                "Render (-1=toggle, 0=off, 1=on)",
                -1,
				NULL );

	index_map_[VIMS_ALPHA_COMPOSITE]				=	_new_event(
				"%d %d",
				VIMS_ALPHA_COMPOSITE,
				"Configure alpha channel initialization for each frame",
				vj_event_alpha_composite,
				2,
				VIMS_ALLOW_ANY,
				"On = 1, Off = 0",
				0,
				"Default value",
				0,
				NULL );

	index_map_[ VIMS_VIEWPORT ]				=	_new_event(
				NULL,
				VIMS_VIEWPORT,
				"Legacy alias: get viewport mesh editor state and control points",
				vj_event_vp_get_points,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[ VIMS_PROJECTION ]			=	_new_event(
				NULL,
				VIMS_PROJECTION,
				"Get viewport mesh editor state and all control points",
				vj_event_vp_get_points,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[ VIMS_PROJ_INC ] 			=	_new_event(
				"%d %d",
				VIMS_PROJ_INC,
				"Move selected viewport mesh point",
				vj_event_projection_inc,
				2,
				VIMS_ALLOW_ANY,
				"X increment",
				0,
				"Y increment",
				0,
				NULL );

	index_map_[ VIMS_PROJ_DEC ] 			=	_new_event(
				"%d %d",
				VIMS_PROJ_DEC,
				"Legacy alias: move selected viewport mesh point",
				vj_event_projection_dec,
				2,
				VIMS_ALLOW_ANY,
				"X increment",
				0,
				"Y increment",
				0,
				NULL );

    index_map_[ VIMS_OUTPUT_GRAPH_STATUS ] = _new_event(
                NULL, VIMS_OUTPUT_GRAPH_STATUS,
                "Get output graph, slice, blend, and test-pattern state",
                vj_event_output_graph_status, 0, VIMS_ALLOW_ANY, NULL );

    index_map_[ VIMS_OUTPUT_PATTERN ] = _new_event(
                "%d %d %d %d", VIMS_OUTPUT_PATTERN,
                "Select local output test or structured-light pattern",
                vj_event_output_pattern, 4, VIMS_ALLOW_ANY,
                "Pattern (0=program,1=black,2=white,3=gray,4=bars,5=grid,6=checker,7=slices,8=blend,9=structured-light)",
                0,
                "Structured-light axis (0=X,1=Y)", 0,
                "Structured-light Gray-code bit (0=LSB)", 0,
                "Structured-light invert (0=normal,1=inverse)", 0,
                NULL );

    index_map_[ VIMS_OUTPUT_SLICE ] = _new_event(
                "%d %d %d %d %d %d %d %d %d %d %d %d %d %d",
                VIMS_OUTPUT_SLICE,
                "Configure output slice crop, destination, and edge blend",
                vj_event_output_slice, 14, VIMS_REQUIRE_ALL_PARAMS,
                "Slice",0, "Source X (0-10000)",0, "Source Y (0-10000)",0,
                "Source width (0-10000)",10000, "Source height (0-10000)",10000,
                "Destination X",0, "Destination Y",0, "Destination width",0,
                "Destination height",0, "Blend left",0, "Blend right",0,
                "Blend top",0, "Blend bottom",0, "Blend gamma percent",100,
                NULL );

    index_map_[ VIMS_OUTPUT_SLICE_ENABLE ] = _new_event(
                "%d %d", VIMS_OUTPUT_SLICE_ENABLE,
                "Enable or disable an output slice",
                vj_event_output_slice_enable, 2, VIMS_REQUIRE_ALL_PARAMS,
                "Slice",0, "Enabled",1, NULL );

    index_map_[ VIMS_OUTPUT_GRAPH_RESET ] = _new_event(
                NULL, VIMS_OUTPUT_GRAPH_RESET,
                "Reset output graph to one identity slice",
                vj_event_output_graph_reset, 0, VIMS_ALLOW_ANY, NULL );

    index_map_[ VIMS_INSTANCE_STATUS ] = _new_event(
                NULL, VIMS_INSTANCE_STATUS,
                "Get backend instance role and identity",
                vj_event_instance_status, 0, VIMS_ALLOW_ANY, NULL );

    index_map_[ VIMS_PERF_STATUS ] = _new_event(
                NULL,
                VIMS_PERF_STATUS,
                "Get per-stage backend performance telemetry",
                vj_event_perf_status,
                0,
                VIMS_ALLOW_ANY,
                NULL );

    index_map_[ VIMS_PERF_RESET ] = _new_event(
                NULL,
                VIMS_PERF_RESET,
                "Reset per-stage backend performance telemetry",
                vj_event_perf_reset,
                0,
                VIMS_ALLOW_ANY,
                NULL );

    index_map_[ VIMS_NDI_STATUS ] = _new_event(
                NULL,
                VIMS_NDI_STATUS,
                "Get NDI receiver, sender, audio, clock, and connection telemetry",
                vj_event_ndi_status,
                0,
                VIMS_ALLOW_ANY,
                NULL );

    index_map_[ VIMS_NDI_SOURCES ] = _new_event(
                NULL,
                VIMS_NDI_SOURCES,
                "Discover NDI sources visible to this VeeJay server",
                vj_event_ndi_sources,
                0,
                VIMS_ALLOW_ANY,
                NULL );

    index_map_[ VIMS_NDI_INPUT_SET ] = _new_event(
                "%s",
                VIMS_NDI_INPUT_SET,
                "Switch NDI input at runtime; use '-' to disconnect",
                vj_event_ndi_input_set,
                1,
                VIMS_REQUIRE_ALL_PARAMS | VIMS_LONG_PARAMS,
                "NDI source name or '-'",
                NULL,
                NULL );

    index_map_[ VIMS_NDI_OUTPUT_SET ] = _new_event(
                "%d %s",
                VIMS_NDI_OUTPUT_SET,
                "Enable, rename, or disable NDI output at runtime",
                vj_event_ndi_output_set,
                2,
                VIMS_REQUIRE_ALL_PARAMS | VIMS_LONG_PARAMS,
                "Enabled",
                0,
                "NDI sender name or '-'",
                NULL,
                NULL );

    index_map_[ VIMS_INPUT_ROUTE_REMOVE ] = _new_event(
                "%d %d %s",
                VIMS_INPUT_ROUTE_REMOVE,
                "Remove an input route (0=exact stream id, 1=SHM, 2=TCP, 3=NDI)",
                vj_event_input_route_remove,
                3,
                VIMS_REQUIRE_ALL_PARAMS | VIMS_LONG_PARAMS,
                "Transport",
                0,
                "Key or port",
                0,
                "Host, NDI source, or '-'",
                NULL,
                NULL );

    index_map_[ VIMS_INPUT_ROUTE_SELECT ] = _new_event(
                "%d",
                VIMS_INPUT_ROUTE_SELECT,
                "Select an existing SHM, TCP, or NDI input route locally",
                vj_event_input_route_select,
                1,
                VIMS_REQUIRE_ALL_PARAMS,
                "Input route stream ID",
                0,
                NULL );

    index_map_[ VIMS_ROUTING_STATUS ] = _new_event(
                NULL,
                VIMS_ROUTING_STATUS,
                "Get live input routes and independent output sink state",
                vj_event_routing_status,
                0,
                VIMS_ALLOW_ANY,
                NULL );

    index_map_[ VIMS_SDL_IDENTIFY ] = _new_event(
                "%d",
                VIMS_SDL_IDENTIFY,
                "Show a local physical-display identify overlay on SDL output (0=off, -1=SDL number, >0=explicit number)",
                vj_event_sdl_identify,
                1,
                VIMS_REQUIRE_ALL_PARAMS,
                "Display number",
                0,
                NULL );

    index_map_[ VIMS_SDL_DISPLAY_SET ] = _new_event(
                "%d %d",
                VIMS_SDL_DISPLAY_SET,
                "Set the physical SDL display target by desktop coordinate (-1 -1=automatic)",
                vj_event_sdl_display_set,
                2,
                VIMS_REQUIRE_ALL_PARAMS,
                "Desktop X",
                -1,
                "Desktop Y",
                -1,
                NULL );

	index_map_[ VIMS_FRONTBACK ]				=	_new_event(
				"%d",
				VIMS_FRONTBACK,
				"Open, save, or reset the port-scoped viewport mesh setup",
				vj_event_viewport_frontback,
				1,
				VIMS_ALLOW_ANY,
				"Operation (-1=toggle, 0=close/save, 1=open, 2=save only, 3=reset current port)",
				-1,
				NULL );

	index_map_[ VIMS_FEEDBACK ]				=	_new_event(
				"%d",
				VIMS_FEEDBACK,
				"Toggle feedback loop",
				vj_event_feedback,
				1,
				VIMS_ALLOW_ANY,
				"Enable/disable",
				"0",
				NULL 
				);

	index_map_[ VIMS_RENDER_DEPTH ]				=	_new_event(
				"%d",
				VIMS_RENDER_DEPTH,
				"Set render depth, use 1 to render chain entries 0,1 and 2 of underlying sample, use 2 to toggle on/off",
				vj_event_render_depth,
				1,
				VIMS_ALLOW_ANY,
				"Depth switch",
				"2",
				NULL );

	index_map_[ VIMS_COMPOSITE ] 				=	_new_event(
				NULL,
				VIMS_COMPOSITE,
				"Reserved legacy viewport composition event (currently no action)",
				vj_event_viewport_composition,
				0,
				VIMS_ALLOW_ANY,	
				NULL );

	index_map_[ VIMS_PROJ_TOGGLE ] 				=	_new_event(
				"%d",
				VIMS_PROJ_TOGGLE,
				"Set or toggle viewport transform startup state",
				vj_event_vp_proj_toggle,
				1,
				VIMS_ALLOW_ANY,
				"State (-1=toggle, 0=inactive, 1=active)",
				-1,
				NULL );

	index_map_[ VIMS_PROJ_STACK ] 				=	_new_event(
				"%d %d",
				VIMS_PROJ_STACK,
				"Set or toggle live viewport projection",
				vj_event_vp_stack,
				2,
				VIMS_ALLOW_ANY,
				"Projection state (0=off, 1=on)",
				1,
				"Operation (0=set, 1=toggle)",
				0,
				NULL );

	index_map_[ VIMS_PROJ_SET_POINT ]				=	_new_event(
				"%d %d %d %d",
				VIMS_PROJ_SET_POINT,
				"Set viewport mesh point in signed output coordinates, or configure grid with point 0",
				vj_event_vp_set_points,
				4,
				VIMS_REQUIRE_ALL_PARAMS,
				"Point number (0=configures grid)",
				0,
				"Scale factor (0=select only; ignored for point 0)",
				100,
				"Signed X coordinate (may be outside 0-100%), or mesh columns for point 0",
				0,
				"Signed Y coordinate (may be outside 0-100%), or mesh rows for point 0",
				0,
				NULL );


#ifdef HAVE_SDL
	index_map_[VIMS_FULLSCREEN]			=	_new_event(
				"%d",
				VIMS_FULLSCREEN,
				"Enable / Disable Fullscreen video output",
				vj_event_fullscreen,
				1,
				VIMS_ALLOW_ANY,
				"On = 1, Off = 0",
				1,
				NULL );
#endif

#ifdef HAVE_FREETYPE

	index_map_[ VIMS_FONT_COL ]			=	_new_event(
				"%d %d %d %d %d",
				VIMS_FONT_COL,
				"Set font color",
				vj_event_font_set_color,
				5,
				VIMS_REQUIRE_ALL_PARAMS,
				"Red",
				0,
				"Green",
				0,
				"Blue",
				0,
				"Alpha",
				0,
				"0=Transparent 1=BG 2=FG",
				0,
				NULL );

	index_map_[ VIMS_FONT_POS ]			=	_new_event(
				"%d %d",
				VIMS_FONT_POS,
				"Set font position",
				vj_event_font_set_position,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"X position",
				0,
				"Y position",
				0,
				NULL );

	index_map_[ VIMS_FONT_SIZE_FONT ] 		=	_new_event(
				"%d %d",
				VIMS_FONT_SIZE_FONT,
				"Set font type and font size",
				vj_event_font_set_size_and_font,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"Font type",
				0,
				"Font size",
				0,
				NULL );

	index_map_[ VIMS_OSL ]				=	_new_event(
				NULL,
				VIMS_OSL,
				"On screen logging (if enabled)",
				vj_event_toggle_osl,
				0,
				VIMS_ALLOW_ANY,
				NULL 
				);
	
	index_map_[ VIMS_OSD_EXTRA ]			=	_new_event(
				NULL,
				VIMS_OSD_EXTRA,
				"Print help in OSD (if available)",
				vj_event_toggle_osd_extra,
				0,
				VIMS_ALLOW_ANY,
				NULL
				);

	index_map_[ VIMS_COPYRIGHT ] 			= _new_event(
				NULL,
				VIMS_OSD,
				"Print copyright",
				vj_event_toggle_copyright,
				0,
				VIMS_ALLOW_ANY,
				NULL
				);

	index_map_[ VIMS_OSD ] 			= _new_event(
				NULL,
				VIMS_OSD,
				"Toggle OSD status",
				vj_event_toggle_osd,
				0,
				VIMS_ALLOW_ANY,
				NULL
				);

	index_map_[ VIMS_SRT_ADD ]			= 	_new_event(
				"%d %d %d %d %d %s",
				VIMS_SRT_ADD,
				"Add a subtitle sequence",
				vj_event_add_subtitle,
				6,
				VIMS_LONG_PARAMS | VIMS_REQUIRE_ALL_PARAMS,
				"Subtitle sequence (0=new)",
				0,
				"Start position",
				0,
				"End position",
				0,
				"X position",
				0,
				"Y position",
				0,
				"Text",
				NULL,
				NULL );

	index_map_[ VIMS_SRT_SELECT ]			=	_new_event(
				"%d",
				VIMS_SRT_SELECT,
				"Select a subtitle sequence",
				vj_event_select_subtitle,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Subtitle sequence",
				0,
				NULL );
	
	index_map_[ VIMS_SRT_DEL ]			=	_new_event(
				"%d",
				VIMS_SRT_DEL,
				"Delete a subtitle sequence",
				vj_event_del_subtitle,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Subtitle sequence",
				0,
				NULL );

	index_map_[ VIMS_SRT_UPDATE ]			=	_new_event(
				"%d %d %d %s",
				VIMS_SRT_UPDATE,
				"Update a subtitle sequence",
				vj_event_upd_subtitle,
				4,
				VIMS_REQUIRE_ALL_PARAMS | VIMS_LONG_PARAMS,
				"Subtitle sequence",
				0,
				"Start position",
				0,
				"End position",
				0,
				"Text",
				NULL,
				NULL );

	index_map_[ VIMS_SRT_SAVE ]			=	_new_event(
				"%s",
				VIMS_SRT_SAVE,
				"Export subtitles to SRT",
				vj_event_save_srt,
				1,
				VIMS_REQUIRE_ALL_PARAMS | VIMS_LONG_PARAMS,
				"Filename",	
				NULL,
				NULL );			
	index_map_[ VIMS_SRT_LOAD ]			=	_new_event(
				"%s",
				VIMS_SRT_LOAD,
				"Import subtitles from SRT",
				vj_event_load_srt,
				1,
				VIMS_REQUIRE_ALL_PARAMS | VIMS_LONG_PARAMS,
				"Filename",	
				NULL,
				NULL );

	index_map_[VIMS_FONT_LIST]			=	_new_event(
				NULL,
				VIMS_FONT_LIST,
				"GUI: Get list of loaded fonts",
				vj_event_get_font_list,
				0,
				VIMS_ALLOW_ANY,
				NULL );
	
	index_map_[VIMS_SRT_LIST]			=	_new_event(
				NULL,
				VIMS_SRT_LIST,
				"GUI: Get list of loaded subtitle sequences",
				vj_event_get_srt_list,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[VIMS_SRT_INFO]			=	_new_event(
				"%d",
				VIMS_SRT_INFO,
				"GUI: Get subtitle sequence",
				vj_event_get_srt_info,
				1,
				VIMS_ALLOW_ANY,
				"Subtitle sequence",
				1,
				NULL );


	index_map_[ VIMS_SEQUENCE_LIST ]		=	_new_event(
				NULL,
				VIMS_SEQUENCE_LIST,
				"GUI: Get list of sample sequences",
				vj_event_get_sample_sequences,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[ VIMS_SEQUENCE_STATUS ]		=	_new_event(
				"%d",
				VIMS_SEQUENCE_STATUS,
				"Set sequence play on or off",
				vj_event_sample_sequencer_active,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Status (On = 1, Off = 0)",
				0,
				NULL );

	index_map_[ VIMS_SEQUENCE_ADD ]			=	_new_event(
				"%d %d %d %d",
				VIMS_SEQUENCE_ADD,
				"Add a sample to a sequence bank",
				vj_event_sequencer_add_sample,
				4,
				VIMS_ALLOW_ANY,
				"Seq ID",
				0,
				"Sample ID",
				0,
				"Type",
				0,
				"Sequence bank (-1=current, 0..3)",
				-1,
				NULL );

	index_map_[ VIMS_SEQUENCE_DEL ]			=	_new_event(
				"%d %d",
				VIMS_SEQUENCE_DEL,
				"Delete a sample from a sequence bank",
				vj_event_sequencer_del_sample,
				2,
				VIMS_ALLOW_ANY,
				"Seq ID",
				0,
				"Sequence bank (-1=current, 0..3)",
				-1,
				NULL );

	index_map_[ VIMS_SEQUENCE_SELECT ]			=	_new_event(
				"%d %d",
				VIMS_SEQUENCE_SELECT,
				"Select sample sequence bank and optional selected-bank mask",
				vj_event_sequence_select,
				2,
				VIMS_ALLOW_ANY,
				"Sequence bank (0..3)",
				0,
				"Selected bank bitmask (optional, 1..15)",
				1,
				NULL );

	index_map_[ VIMS_SEQUENCE_QUEUE ]			=	_new_event(
				"%d",
				VIMS_SEQUENCE_QUEUE,
				"Queue a sequence bank for the next active-bank boundary",
				vj_event_sequence_queue,
				1,
				VIMS_REQUIRE_ALL_PARAMS,
				"Sequence bank (-1=cancel, 0..3=queue)",
				-1,
				NULL );

	index_map_[ VIMS_SEQUENCE_COPY ]			=	_new_event(
				"%d %d",
				VIMS_SEQUENCE_COPY,
				"Copy one sample sequence bank to another",
				vj_event_sequence_copy,
				2,
				VIMS_REQUIRE_ALL_PARAMS,
				"Source bank",
				0,
				"Destination bank",
				1,
				NULL );

	index_map_[ VIMS_SEQUENCE_CLEAR_ALL ]		=	_new_event(
				NULL,
				VIMS_SEQUENCE_CLEAR_ALL,
				"Clear all sample sequence banks",
				vj_event_sequence_clear_all,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[ VIMS_SEQUENCE_LIST_ALL ]		=	_new_event(
				NULL,
				VIMS_SEQUENCE_LIST_ALL,
				"GUI: Get all sample sequence banks",
				vj_event_get_sample_sequences_all,
				0,
				VIMS_ALLOW_ANY,
				NULL );


	index_map_[ VIMS_SEQUENCE_TIMELINE ]		=	_new_event(
				"%d",
				VIMS_SEQUENCE_TIMELINE,
				"GUI: Get effective sequence-bank timeline layout",
				vj_event_sequence_timeline,
				1,
				VIMS_ALLOW_ANY,
				"Sequence bank (-1=current, 0..3)",
				-1,
				NULL );

	index_map_[ VIMS_SEQUENCE_PATTERN_GET ]	=	_new_event(
				NULL,
				VIMS_SEQUENCE_PATTERN_GET,
				"GUI: Get persisted VIMS pattern document",
				vj_event_sequence_pattern_get,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[ VIMS_SEQUENCE_PATTERN_SET ]	=	_new_event(
				"%d %s",
				VIMS_SEQUENCE_PATTERN_SET,
				"Store complete Base64 VIMS pattern document",
				vj_event_sequence_pattern_set,
				2,
				VIMS_REQUIRE_ALL_PARAMS | VIMS_LONG_PARAMS,
				"Pattern document format version",
				1,
				"Base64 serialized VIMS pattern document",
				NULL,
				NULL );

	index_map_[ VIMS_SEQUENCE_PATTERN_CLEAR ]	=	_new_event(
				NULL,
				VIMS_SEQUENCE_PATTERN_CLEAR,
				"Clear persisted VIMS pattern document",
				vj_event_sequence_pattern_clear,
				0,
				VIMS_ALLOW_ANY,
				NULL );

	index_map_[ VIMS_GET_IMAGE ]			=	_new_event(
				"%d %d %d %d %d",
				VIMS_GET_IMAGE,
				"Get image region (x,y,w,h,g)",
				vj_event_get_image_part,
				5,
				VIMS_ALLOW_ANY,
				"start X",
				0,
				"start Y",
				0,
				"width",
				0,
				"height",
				0,
				"greyscale",
				0,
				NULL );

	index_map_[ VIMS_SHM_WRITER ]			=	_new_event(
				"%d",
				VIMS_SHM_WRITER,
				"Start/Stop writing frames to a shared memory segment",
				vj_event_set_shm_status,
				1,
				VIMS_ALLOW_ANY,
				"Status (On = 1, Off = 0)",
				0,
				NULL );

	index_map_[ VIMS_GET_SHM ] 				= _new_event(
				"%d",
				VIMS_GET_SHM,
				"Write back veejay's SHM ID",
				vj_event_get_shm,
				1,
				VIMS_ALLOW_ANY,
				"Not used yet",
				0,
				NULL );
	index_map_[ VIMS_GET_SHM_EXT ] 				= _new_event(
				"%d",
				VIMS_GET_SHM_EXT,
				"Write back veejay shared resource info",
				vj_event_send_shm_info,
				1,
				VIMS_ALLOW_ANY,
				"Screen ID",
				0,
				NULL );

	index_map_[ VIMS_SPLIT_CONNECT_SHM ] 				= _new_event(
				"%d",
				VIMS_SPLIT_CONNECT_SHM,
				"Display splitted screen resource",
				vj_event_connect_split_shm,
				1,
				VIMS_ALLOW_ANY,
				"Key",
				0,
				NULL );

	index_map_[VIMS_MESSAGE_FORWARDING]			=	_new_event(
				"%d",
				VIMS_MESSAGE_FORWARDING,
				"Forward trickplay / sample switching to master veejay",
				vj_event_vims_message_forwarding,
				1,
				VIMS_ALLOW_ANY,
				"On = 1, Off = 0",
				0,
				NULL );	

#endif
}
