/*
 * Copyright (C) 2002-2010 Niels Elburg <nwelburg@gmail.com>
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

/*
 * OSC receiver.
 *
 * UDP port: VIMS port + 4 (usually 3494).
 *
 * Address space:
 *   /vims/NNN          every VIMS trigger event by selector number (3 digits)
 *   /vims/<name>       the same events by name: the VIMS_* symbol lowercased,
 *                      without the VIMS_ prefix and with '_' replaced by '.'
 *                      (the names used by sendVIMS, e.g. /vims/fx.transport)
 *   /vims/5NN          VIMS bundles
 *   /<legacy>/<alias>  descriptive aliases (/sample/play, /video/speed, ...)
 *   /osc/list          reply with every address (to the sender, optional port/host)
 *   /osc/help          reply with arguments, defaults and help for one event
 *   /osc/vims          execute a VIMS text message ("080:1;")
 *   /osc/sender        periodically send /status to host:port (liblo)
 *
 * Selectors that answer over the TCP command connection (most of 400..499,
 * and a few others) are not part of the OSC address space.
 *
 * OSC handlers run on the thread that calls vj_osc_get_packet(), which is the
 * same thread that handles the TCP VIMS connections; events are fired with
 * vj_event_fire_net_event() / vj_event_parse_msg() exactly as for VIMS.
 */

#include <config.h>
#include <veejaycore/vims.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <stdlib.h>
#include <limits.h>
#include <ctype.h>
#include <errno.h>
#include <libOSC/libosc.h>
#include <veejaycore/defs.h>
#include <libvje/vje.h>
#include <libsubsample/subsample.h>
#include <libveejay/vj-lib.h>
#include <veejaycore/vj-msg.h>
#include <veejaycore/vjmem.h>
#include <veejaycore/atomic.h>
#include <libveejay/vj-OSC.h>
#include <libveejay/vj-macro.h>
#include <string.h>
#include <stdio.h>
#include <netinet/in.h>
#include <libveejay/vj-event.h>
#include <veejaycore/libvevo.h>
#include <veejaycore/vevo.h>
#include <sys/types.h>
#include <libstream/vj-tag.h>
#include <libsample/sampleadm.h>

#ifdef HAVE_LIBLO
#include <lo/lo.h>
#define VJ_OSC_MAX_SENDERS 32
static vevo_port_t **osc_clients = NULL;
static int osc_client_errors[VJ_OSC_MAX_SENDERS];
#endif

#ifndef VIMS_EDITLIST_MOVE_RANGE
#define VIMS_EDITLIST_MOVE_RANGE 454
#endif

/* event flags, as registered in vj-eventman.c */
#ifndef VIMS_REQUIRE_ALL_PARAMS
#define VIMS_REQUIRE_ALL_PARAMS (1<<0)
#endif
#ifndef VIMS_LONG_PARAMS
#define VIMS_LONG_PARAMS (1<<3)
#endif
#ifndef VIMS_ALLOW_ANY
#define VIMS_ALLOW_ANY (1<<4)
#endif

#define NUM_RECEIVE_BUFFERS 4
#define VJ_OSC_MAX_DATAGRAM 65536      /* largest UDP datagram read from the socket */
#define VJ_OSC_MAX_MESSAGE 8192        /* largest single OSC message that is dispatched */
#define VJ_OSC_MAX_PACKETS_PER_CYCLE 64
#define VJ_OSC_MAX_BUNDLE_DEPTH 8
#define VJ_OSC_MAX_VALUES 64           /* OSC arguments per message */
#define VJ_OSC_MAX_VIMS_ARGS 20        /* vj_event_fire_net_event limit */
#define VJ_OSC_SHORT_STRING 255        /* same limit as the VIMS text protocol */
#define VJ_OSC_LONG_STRING 4095        /* VIMS_LONG_PARAMS strings (paths, lists) */
#define VJ_OSC_REPLY_MAX 4096

#define MAX_ADDR 2048
#define MAX_OSC_CONTAINERS 128
#define VJ_OSC_VIMS_MAX 1024

enum {
	OSC_METHOD_VIMS = 0,
	OSC_METHOD_BUNDLE,
	OSC_METHOD_SENDER,
	OSC_METHOD_LIST,
	OSC_METHOD_HELP,
	OSC_METHOD_RAW
};

typedef struct osc_method_ctx_t {
	int kind;
	int id;
} osc_method_ctx;

typedef struct osc_tokens_t {
	char **addr;
	int	 n_addr;
	char *descr; /* keep track of all pointers */
} osc_tokens;

typedef struct osc_container_ref_t {
  char *path;
  OSCcontainer container;
} osc_container_ref;

typedef struct vj_osc_t {
  struct OSCAddressSpaceMemoryTuner t;
  struct OSCReceiveMemoryTuner rt;
  struct OSCContainerQueryResponseInfoStruct cqinfo;
  struct OSCMethodQueryResponseInfoStruct ris;
  OSCcontainer container;
  OSCPacketBuffer packet;
  unsigned char *rxbuf;
  osc_tokens **addr;
  int	 n_addr;
  osc_method_ctx *methods;
  int    n_methods;
  osc_container_ref *containers;
  int    n_containers;
  int    max_containers;
  char  **names;       /* canonical /vims/<name> per selector */
} vj_osc;

typedef enum {
	OSC_VAL_INT = 0,
	OSC_VAL_FLOAT,
	OSC_VAL_STRING,
	OSC_VAL_NIL
} osc_val_type;

typedef struct osc_val_t {
	osc_val_type type;
	char tag;
	int64_t i;
	double f;
	const char *s;
	int slen;
	char c[2];
} osc_val;

typedef struct osc_dispatch_ctx_t {
	int link;
	int saved_link;
	int saved_rmode;
	int saved_remote_id;
} osc_dispatch_ctx;

typedef struct osc_alias_layout_t {
	const char *name;
	int vims_id;
} osc_alias_layout;

typedef struct osc_symbol_t {
	const char *sym;
	int id;
} osc_symbol;

static veejay_t *osc_info = NULL;
static vj_osc *osc_self = NULL;
static int osc_matched = 0;

/* VIMS does the job */
extern void vj_event_fire_net_event(veejay_t *v, int net_id, char *str_arg, int *args, int arglen, int type);
extern char *vj_event_vevo_get_event_name( int id );
extern char *vj_event_vevo_get_event_format( int id );
extern int vj_event_vevo_get_num_args( int id );
extern int vj_event_vevo_get_flags( int id );
extern int vj_event_vevo_get_default_value( int id, int p );
extern char *vj_event_vevo_help_vims( int id, int n );
extern int vj_event_exists( int id );
extern int vj_event_bundle_exists( int event_id );

void vj_osc_set_veejay_t(veejay_t *t);
void *_vj_osc_time_malloc(int num_bytes) ;
void *_vj_osc_rt_malloc(int num_bytes);
int 	vj_osc_build_cont( vj_osc *o );

/* Every VIMS symbol; the OSC name is derived from the symbol name */
#define VS(s) { #s, s }
static const osc_symbol vj_osc_symbols[] = {
	VS(VIMS_FXLIST_INC), VS(VIMS_FXLIST_DEC), VS(VIMS_FXLIST_ADD), VS(VIMS_PRINT_INFO),
	VS(VIMS_FRONTBACK), VS(VIMS_PROJECTION), VS(VIMS_PREVIEW_BW), VS(VIMS_VIEWPORT),
	VS(VIMS_VIDEO_PLAY_FORWARD), VS(VIMS_VIDEO_PLAY_BACKWARD), VS(VIMS_VIDEO_PLAY_STOP),
	VS(VIMS_VIDEO_SKIP_FRAME), VS(VIMS_VIDEO_PREV_FRAME), VS(VIMS_VIDEO_SKIP_SECOND),
	VS(VIMS_VIDEO_PREV_SECOND), VS(VIMS_VIDEO_GOTO_START), VS(VIMS_VIDEO_GOTO_END),
	VS(VIMS_VIDEO_SET_FRAME), VS(VIMS_VIDEO_SET_SPEED), VS(VIMS_VIDEO_SET_SLOW),
	VS(VIMS_VIDEO_MCAST_START), VS(VIMS_VIDEO_MCAST_STOP), VS(VIMS_VIDEO_SET_SPEEDK),
	VS(VIMS_SHM_WRITER), VS(VIMS_VIDEO_PLAY_STOP_ALL), VS(VIMS_VIDEO_SET_FRAME_PERCENTAGE),
	VS(VIMS_TOGGLE_TRANSITIONS), VS(VIMS_VIDEO_SYNC_START), VS(VIMS_VIDEO_SET_FREEZE),
	VS(VIMS_CLEAR_MACRO_BANK), VS(VIMS_PUT_MACRO), VS(VIMS_MACRO), VS(VIMS_MACRO_SELECT),
	VS(VIMS_DEL_MACRO), VS(VIMS_OUTPUT_Y4M_START), VS(VIMS_OUTPUT_Y4M_STOP),
	VS(VIMS_GEOMETRY_CONFIG), VS(VIMS_GEOMETRY_POINTS), VS(VIMS_VLOOPBACK_START),
	VS(VIMS_VLOOPBACK_STOP), VS(VIMS_COMPOSITE), VS(VIMS_RENDER_DEPTH), VS(VIMS_FEEDBACK),
	VS(VIMS_EDITLIST_PASTE_AT), VS(VIMS_EDITLIST_COPY), VS(VIMS_EDITLIST_DEL),
	VS(VIMS_EDITLIST_CROP), VS(VIMS_EDITLIST_CUT), VS(VIMS_EDITLIST_ADD),
	VS(VIMS_EDITLIST_ADD_SAMPLE), VS(VIMS_EDITLIST_SAVE), VS(VIMS_EDITLIST_LOAD),
	VS(VIMS_SPLIT_CONNECT_SHM), VS(VIMS_MESSAGE_FORWARDING), VS(VIMS_BUNDLE), VS(VIMS_BUNDLE_DEL),
	VS(VIMS_BUNDLE_ADD), VS(VIMS_BUNDLE_ATTACH_KEY), VS(VIMS_BUNDLE_FILE), VS(VIMS_BUNDLE_SAVE),
	VS(VIMS_BUNDLE_CAPTURE), VS(VIMS_OSL), VS(VIMS_OSD_EXTRA), VS(VIMS_COPYRIGHT), VS(VIMS_OSD),
	VS(VIMS_COLOR_VIBRANCE), VS(VIMS_SAMPLE_NEW), VS(VIMS_SAMPLE_SELECT),
	VS(VIMS_SAMPLE_SET_LOOPTYPE), VS(VIMS_SAMPLE_SET_DESCRIPTION), VS(VIMS_SAMPLE_SET_SPEED),
	VS(VIMS_SAMPLE_SET_START), VS(VIMS_SAMPLE_SET_END), VS(VIMS_SAMPLE_SET_DUP),
	VS(VIMS_SAMPLE_SET_MARKER_START), VS(VIMS_SAMPLE_SET_MARKER_END), VS(VIMS_SAMPLE_SET_MARKER),
	VS(VIMS_SAMPLE_CLEAR_MARKER), VS(VIMS_SAMPLE_CHAIN_ENABLE), VS(VIMS_SAMPLE_CHAIN_DISABLE),
	VS(VIMS_SAMPLE_SKIP_FRAME), VS(VIMS_SAMPLE_MOVE_MARKER), VS(VIMS_SAMPLE_GROW_MARKER),
	VS(VIMS_SAMPLE_SHRINK_MARKER), VS(VIMS_SAMPLE_SET_VOLUME), VS(VIMS_SAMPLE_DEL),
	VS(VIMS_SAMPLE_DEL_ALL), VS(VIMS_SAMPLE_SYNC_SAMPLELIST), VS(VIMS_SAMPLE_LOAD_SAMPLELIST_B64),
	VS(VIMS_SAMPLE_LOAD_SAMPLELIST), VS(VIMS_SAMPLE_SAVE_SAMPLELIST), VS(VIMS_SAMPLE_COPY),
	VS(VIMS_SAMPLE_SET_POSITION), VS(VIMS_SAMPLE_REC_START), VS(VIMS_SAMPLE_REC_STOP),
	VS(VIMS_SAMPLE_KF_STATUS_PARAM), VS(VIMS_SAMPLE_UPDATE), VS(VIMS_SAMPLE_TOGGLE_LOOP),
	VS(VIMS_SAMPLE_KF_STATUS), VS(VIMS_SAMPLE_KF_RESET), VS(VIMS_SAMPLE_HOLD_FRAME),
	VS(VIMS_SAMPLE_NEXT), VS(VIMS_SET_SAMPLE_START), VS(VIMS_SET_SAMPLE_END),
	VS(VIMS_SAMPLE_KF_CLEAR), VS(VIMS_SAMPLE_MIX_SET_SPEED), VS(VIMS_SAMPLE_TOGGLE_RAND_LOOP),
	VS(VIMS_SAMPLE_MIX_TRANSITION), VS(VIMS_SAMPLE_MIX_SET_DUP), VS(VIMS_SAMPLE_SET_LOOPS),
	VS(VIMS_PROJ_INC), VS(VIMS_PROJ_DEC), VS(VIMS_PROJ_SET_POINT), VS(VIMS_PROJ_STACK),
	VS(VIMS_PROJ_TOGGLE), VS(VIMS_STREAM_SELECT), VS(VIMS_STREAM_COLOR),
	VS(VIMS_STREAM_SET_DESCRIPTION), VS(VIMS_STREAM_ACTIVATE), VS(VIMS_STREAM_DEACTIVATE),
	VS(VIMS_STREAM_SET_BRIGHTNESS), VS(VIMS_STREAM_SET_CONTRAST), VS(VIMS_STREAM_SET_HUE),
	VS(VIMS_STREAM_SET_COLOR), VS(VIMS_STREAM_SET_WHITE), VS(VIMS_STREAM_CHAIN_ENABLE),
	VS(VIMS_STREAM_CHAIN_DISABLE), VS(VIMS_STREAM_SET_SATURATION), VS(VIMS_STREAM_SET_LENGTH),
	VS(VIMS_STREAM_SET_V4LCTRL), VS(VIMS_STREAM_SET_ARG), VS(VIMS_STREAM_DELETE),
	VS(VIMS_STREAM_SET_BUFFER_LENGTH), VS(VIMS_STREAM_BUFFER_FORWARD),
	VS(VIMS_STREAM_BUFFER_BACKWARD), VS(VIMS_STREAM_BUFFER_STOP),
	VS(VIMS_STREAM_BUFFER_SET_SPEED), VS(VIMS_STREAM_BUFFER_SET_SLOW),
	VS(VIMS_STREAM_BUFFER_SET_FRAME), VS(VIMS_STREAM_OFFLINE_REC_START),
	VS(VIMS_STREAM_OFFLINE_REC_STOP), VS(VIMS_STREAM_REC_START), VS(VIMS_STREAM_REC_STOP),
	VS(VIMS_STREAM_BUFFER_SKIP_FRAME), VS(VIMS_STREAM_BUFFER_SKIP_SECOND),
	VS(VIMS_STREAM_BUFFER_PREV_SECOND), VS(VIMS_STREAM_NEW_AVFORMAT), VS(VIMS_STREAM_NEW_V4L),
	VS(VIMS_STREAM_NEW_DV1394), VS(VIMS_STREAM_NEW_COLOR), VS(VIMS_STREAM_NEW_Y4M),
	VS(VIMS_STREAM_NEW_CALI), VS(VIMS_STREAM_NEW_UNICAST), VS(VIMS_STREAM_NEW_MCAST),
	VS(VIMS_STREAM_NEW_PICTURE), VS(VIMS_V4L_BLACKFRAME), VS(VIMS_V4L_CALI),
	VS(VIMS_STREAM_NEW_GENERATOR), VS(VIMS_STREAM_NEW_SHARED), VS(VIMS_STREAM_NEW_CLONE),
	VS(VIMS_AUDIO_BEAT_ACTION), VS(VIMS_AUDIO_BEAT_PULSE), VS(VIMS_AUDIO_BEAT_GATE),
	VS(VIMS_AUDIO_BEAT_AUTO_MODE), VS(VIMS_AUDIO_BEAT_AUTO_AMOUNT),
	VS(VIMS_AUDIO_BEAT_AUTO_RESET), VS(VIMS_AUDIO_BEAT_STATE), VS(VIMS_AUDIO_BEAT_UI_CONFIG),
	VS(VIMS_AUDIO_SYNC_STATUS), VS(VIMS_AUDIO_SYNC_MODE), VS(VIMS_AUDIO_SYNC_JACK),
	VS(VIMS_AUDIO_SYNC_WAV), VS(VIMS_AUDIO_SYNC_TARGET), VS(VIMS_AUDIO_SYNC_CORRECTION),
	VS(VIMS_AUDIO_SYNC_PRINT), VS(VIMS_AUDIO_BEAT_SCRATCH_SENSITIVITY),
	VS(VIMS_AUDIO_BEAT_SOURCE_LOSS_PAUSE), VS(VIMS_AUDIO_BEAT_MONITOR_LATENCY),
	VS(VIMS_AUDIO_MIX_MODE), VS(VIMS_AUDIO_MIX_CROSSFADE), VS(VIMS_AUDIO_SYNC_WAV_PROFILE_SET),
	VS(VIMS_AUDIO_SYNC_WAV_PROFILE_CLEAR), VS(VIMS_SAMPLE_AUDIO_SYNC_SET),
	VS(VIMS_SAMPLE_AUDIO_SYNC_CLEAR), VS(VIMS_SAMPLE_AUDIO_SYNC_REARM),
	VS(VIMS_SEQUENCE_PATTERN_SET), VS(VIMS_SEQUENCE_PATTERN_CLEAR),
	VS(VIMS_VIDEO_TRANSITION_TAKE), VS(VIMS_VIDEO_SYNC_ADJUST), VS(VIMS_PERF_RESET),
	VS(VIMS_OUTPUT_PATTERN), VS(VIMS_OUTPUT_SLICE), VS(VIMS_OUTPUT_SLICE_ENABLE),
	VS(VIMS_OUTPUT_GRAPH_RESET), VS(VIMS_NDI_INPUT_SET), VS(VIMS_NDI_OUTPUT_SET),
	VS(VIMS_INPUT_ROUTE_REMOVE), VS(VIMS_SDL_IDENTIFY), VS(VIMS_SDL_DISPLAY_SET),
	VS(VIMS_INPUT_ROUTE_SELECT), VS(VIMS_SET_VOLUME), VS(VIMS_FULLSCREEN),
	VS(VIMS_RECORD_DATAFORMAT), VS(VIMS_SET_PLAIN_MODE), VS(VIMS_RECORD_AUDIO_SOURCE),
	VS(VIMS_SWITCH_SAMPLE_STREAM), VS(VIMS_AUDIO_ENABLE), VS(VIMS_AUDIO_DISABLE),
	VS(VIMS_SELECT_BANK), VS(VIMS_SELECT_ID), VS(VIMS_AUDIO_BEAT_TOGGLE),
	VS(VIMS_AUDIO_BEAT_STATUS), VS(VIMS_AUDIO_TOGGLE_MUTE), VS(VIMS_AUDIO_BEAT_CONFIG),
	VS(VIMS_SAMPLE_RAND_START), VS(VIMS_SAMPLE_RAND_STOP), VS(VIMS_AUDIO_BEAT_FREEZE),
	VS(VIMS_AUDIO_BEAT_COOLDOWN), VS(VIMS_SUB_RENDER_ENTRY), VS(VIMS_REC_AUTO_START),
	VS(VIMS_REC_STOP), VS(VIMS_REC_START), VS(VIMS_SAMPLE_MODE), VS(VIMS_BEZERK),
	VS(VIMS_DEBUG_LEVEL), VS(VIMS_RESIZE_SDL_SCREEN), VS(VIMS_SET_PLAY_MODE),
	VS(VIMS_SET_MODE_AND_GO), VS(VIMS_RGB_PARAMETER_TYPE), VS(VIMS_SCREENSHOT),
	VS(VIMS_AUDIO_BEAT_THRESHOLD), VS(VIMS_AUDIO_BEAT_CHANNELS), VS(VIMS_AUDIO_BEAT_PRINT),
	VS(VIMS_SYNC_CORRECTION), VS(VIMS_FRAMERATE), VS(VIMS_SUB_RENDER), VS(VIMS_ALPHA_COMPOSITE),
	VS(VIMS_RESUME_ID), VS(VIMS_EFFECT_SET_BG), VS(VIMS_SEQUENCE_STATUS), VS(VIMS_SEQUENCE_ADD),
	VS(VIMS_SEQUENCE_DEL), VS(VIMS_GLOBAL_CHAIN), VS(VIMS_GLOBAL_CHAIN_COPY),
	VS(VIMS_SEQUENCE_SELECT), VS(VIMS_SEQUENCE_COPY), VS(VIMS_SEQUENCE_CLEAR_ALL),
	VS(VIMS_SET_TRANSITION), VS(VIMS_CHAIN_ENTRY_SET_NARG_VAL), VS(VIMS_CHAIN_ENTRY_CHANNEL_INC),
	VS(VIMS_CHAIN_ENTRY_CHANNEL_DEC), VS(VIMS_CHAIN_TOGGLE_ALL), VS(VIMS_CHAIN_ENABLE),
	VS(VIMS_CHAIN_DISABLE), VS(VIMS_CHAIN_CLEAR), VS(VIMS_CHAIN_FADE_IN), VS(VIMS_CHAIN_FADE_OUT),
	VS(VIMS_CHAIN_ENTRY_SWAP), VS(VIMS_CHAIN_SET_ENTRY), VS(VIMS_CHAIN_ENTRY_SET_EFFECT),
	VS(VIMS_CHAIN_ENTRY_SET_PRESET), VS(VIMS_CHAIN_ENTRY_SET_ARG_VAL),
	VS(VIMS_CHAIN_ENTRY_SET_VIDEO_ON), VS(VIMS_CHAIN_ENTRY_SET_VIDEO_OFF),
	VS(VIMS_CHAIN_ENTRY_SET_DEFAULTS), VS(VIMS_CHAIN_ENTRY_SET_CHANNEL),
	VS(VIMS_CHAIN_ENTRY_SET_SOURCE), VS(VIMS_CHAIN_ENTRY_SET_SOURCE_CHANNEL),
	VS(VIMS_CHAIN_ENTRY_CLEAR), VS(VIMS_CHAIN_MANUAL_FADE), VS(VIMS_CHAIN_ENTRY_DOWN),
	VS(VIMS_CHAIN_ENTRY_UP), VS(VIMS_CHAIN_ENTRY_SOURCE_TOGGLE), VS(VIMS_CHAIN_ENTRY_INC_ARG),
	VS(VIMS_CHAIN_ENTRY_DEC_ARG), VS(VIMS_CHAIN_TOGGLE), VS(VIMS_CHAIN_ENTRY_SET_STATE),
	VS(VIMS_ENTRY_CHANNEL_UP), VS(VIMS_ENTRY_CHANNEL_DOWN), VS(VIMS_CHAIN_ENTRY_BEAT_PARAM),
	VS(VIMS_ENTRY_SOURCE_TOGGLE), VS(VIMS_CHAIN_FOLLOW_FADE), VS(VIMS_CHAIN_FADE_ENTRY),
	VS(VIMS_CHAIN_FADE_METHOD), VS(VIMS_CHAIN_FADE_ALPHA), VS(VIMS_CHAIN_ENTRY_BEAT_TOGGLE),
	VS(VIMS_CHAIN_FADE_KF_STATUS), VS(VIMS_CHAIN_FADE_KF_CLEAR), VS(VIMS_CHAIN_FADE_KF_AUDIO),
	VS(VIMS_FONT_POS), VS(VIMS_FONT_COL), VS(VIMS_FONT_SIZE_FONT), VS(VIMS_SRT_ADD),
	VS(VIMS_SRT_DEL), VS(VIMS_SRT_UPDATE), VS(VIMS_SRT_SAVE), VS(VIMS_SRT_LOAD),
	VS(VIMS_SRT_SELECT), VS(VIMS_FX_TRANSPORT), VS(VIMS_VIDEO_INFORMATION), VS(VIMS_EFFECT_LIST),
	VS(VIMS_EDITLIST_LIST), VS(VIMS_BUNDLE_LIST), VS(VIMS_STREAM_LIST), VS(VIMS_STREAM_DEVICES),
	VS(VIMS_SAMPLE_HISTORY_LIST), VS(VIMS_SAMPLE_LIST), VS(VIMS_STREAM_GET_V4L),
	VS(VIMS_CHAIN_GET_ENTRY), VS(VIMS_VIMS_LIST), VS(VIMS_SAMPLE_INFO), VS(VIMS_SAMPLE_OPTIONS),
	VS(VIMS_DEVICE_LIST), VS(VIMS_FONT_LIST), VS(VIMS_SRT_LIST), VS(VIMS_SRT_INFO),
	VS(VIMS_SEQUENCE_LIST), VS(VIMS_KEYLIST), VS(VIMS_WORKINGDIR), VS(VIMS_SAMPLE_STACK),
	VS(VIMS_GET_IMAGE), VS(VIMS_GET_SHM_EXT), VS(VIMS_GET_SHM), VS(VIMS_GET_SPLIT_IMAGE),
	VS(VIMS_GET_SAMPLE_IMAGE), VS(VIMS_GET_STREAM_ARGS), VS(VIMS_CALI_IMAGE),
	VS(VIMS_RGB24_IMAGE), VS(VIMS_CHAIN_GET_PARAMETERS), VS(VIMS_GET_GENERATORS),
	VS(VIMS_GET_FEEDBACK), VS(VIMS_GET_MACRO), VS(VIMS_GET_ALL_MACRO), VS(VIMS_GET_FRAME),
	VS(VIMS_GET_SAMPLELIST_BLOB), VS(VIMS_PROMOTION), VS(VIMS_TRACK_LIST), VS(VIMS_SAMPLE_KF_GET),
	VS(VIMS_PROJ_GET_POINT), VS(VIMS_CHAIN_LIST), VS(VIMS_SEQUENCE_LIST_ALL),
	VS(VIMS_GET_SAMPLELIST), VS(VIMS_SEQUENCE_QUEUE), VS(VIMS_SEQUENCE_TIMELINE),
	VS(VIMS_SEQUENCE_PATTERN_GET), VS(VIMS_PERF_STATUS), VS(VIMS_OUTPUT_GRAPH_STATUS),
	VS(VIMS_INSTANCE_STATUS), VS(VIMS_NDI_STATUS), VS(VIMS_ROUTING_STATUS), VS(VIMS_NDI_SOURCES),
	VS(VIMS_SUSPEND), VS(VIMS_QUIT), VS(VIMS_CLOSE), VS(VIMS_EDITLIST_MOVE_RANGE),
	{ NULL, 0 }
};
#undef VS

/* Descriptive aliases, kept for compatibility with existing OSC setups */
static const osc_alias_layout osc_alias_layouts[] = {
	{ "fxlist/inc"                     , VIMS_FXLIST_INC },
	{ "fxlist/dec"                     , VIMS_FXLIST_DEC },
	{ "fxlist/enter"                   , VIMS_FXLIST_ADD },
	{ "fxlist/setbg"                   , VIMS_EFFECT_SET_BG },
	{ "ui/preview"                     , VIMS_PREVIEW_BW },
	{ "macro/macro"                    , VIMS_MACRO },
	{ "macro/select"                   , VIMS_MACRO_SELECT },
	{ "composite/select"               , VIMS_COMPOSITE },
#ifdef USE_GDK_PIXBUF
	{ "console/screenshot"             , VIMS_SCREENSHOT },
#else
#ifdef HAVE_JPEG
	{ "console/screenshot"             , VIMS_SCREENSHOT },
#endif
#endif
	{ "console/framerate"              , VIMS_FRAMERATE },
	{ "console/bezerk"                 , VIMS_BEZERK },
#ifdef HAVE_SDL
	{ "console/resize"                 , VIMS_RESIZE_SDL_SCREEN },
#endif
	{ "console/renderdepth"            , VIMS_RENDER_DEPTH },
	{ "console/volume"                 , VIMS_SET_VOLUME },
	{ "console/fullscreen"             , VIMS_FULLSCREEN },
	{ "console/suspsend"               , VIMS_SUSPEND },
	{ "console/suspend"                , VIMS_SUSPEND },
	{ "console/quit"                   , VIMS_QUIT },
	{ "console/close"                  , VIMS_CLOSE },
	{ "console/dataformat"             , VIMS_RECORD_DATAFORMAT },
	{ "console/playmode"               , VIMS_SET_PLAIN_MODE },
	{ "console/load"                   , VIMS_SAMPLE_LOAD_SAMPLELIST },
	{ "console/save"                   , VIMS_SAMPLE_SAVE_SAMPLELIST },
	{ "console/switch"                 , VIMS_SWITCH_SAMPLE_STREAM },
	{ "audio/enable"                   , VIMS_AUDIO_ENABLE },
	{ "audio/disable"                  , VIMS_AUDIO_DISABLE },
	{ "bank/select"                    , VIMS_SELECT_BANK },
	{ "bank/slot"                      , VIMS_SELECT_ID },
	{ "record/autostart"               , VIMS_REC_AUTO_START },
	{ "record/stop"                    , VIMS_REC_STOP },
	{ "record/start"                   , VIMS_REC_START },
	{ "sample/mode"                    , VIMS_SAMPLE_MODE },
	{ "sample/play"                    , VIMS_SET_MODE_AND_GO },
	{ "sample/rand/start"              , VIMS_SAMPLE_RAND_START },
	{ "sample/rand/stop"               , VIMS_SAMPLE_RAND_STOP },
	{ "sample/rec/start"               , VIMS_SAMPLE_REC_START },
	{ "sample/start"                   , VIMS_SET_SAMPLE_START },
	{ "sample/end"                     , VIMS_SET_SAMPLE_END },
	{ "sample/new"                     , VIMS_SAMPLE_NEW },
	{ "sample/select"                  , VIMS_SAMPLE_SELECT },
	{ "sample/delete"                  , VIMS_SAMPLE_DEL },
	{ "sample/looptype"                , VIMS_SAMPLE_SET_LOOPTYPE },
	{ "sample/description"             , VIMS_SAMPLE_SET_DESCRIPTION },
	{ "sample/speed"                   , VIMS_SAMPLE_SET_SPEED },
	{ "sample/startposition"           , VIMS_SAMPLE_SET_START },
	{ "sample/endposition"             , VIMS_SAMPLE_SET_END },
	{ "sample/slow"                    , VIMS_SAMPLE_SET_DUP },
	{ "sample/inpoint"                 , VIMS_SAMPLE_SET_MARKER_START },
	{ "sample/outpoint"                , VIMS_SAMPLE_SET_MARKER_END },
	{ "sample/clearpoints"             , VIMS_SAMPLE_CLEAR_MARKER },
	{ "sample/edladd"                  , VIMS_EDITLIST_ADD_SAMPLE },
	{ "sample/killall"                 , VIMS_SAMPLE_DEL_ALL },
	{ "sample/copy"                    , VIMS_SAMPLE_COPY },
	{ "sample/recstart"                , VIMS_SAMPLE_REC_START },
	{ "sample/recstop"                 , VIMS_SAMPLE_REC_STOP },
	{ "sample/fx/on"                   , VIMS_SAMPLE_CHAIN_ENABLE },
	{ "sample/fx/off"                  , VIMS_SAMPLE_CHAIN_DISABLE },
	{ "sample/looptoggle"              , VIMS_SAMPLE_TOGGLE_LOOP },
	{ "stream/play"                    , VIMS_SET_MODE_AND_GO },
	{ "stream/delete"                  , VIMS_STREAM_DELETE },
	{ "stream/new/v4l"                 , VIMS_STREAM_NEW_V4L },
#ifdef SUPPORT_READ_DV2
	{ "stream/new/dv1394"              , VIMS_STREAM_NEW_DV1394 },
#endif
	{ "stream/new/solid"               , VIMS_STREAM_NEW_COLOR },
	{ "stream/new/y4m"                 , VIMS_STREAM_NEW_Y4M },
	{ "stream/new/cali"                , VIMS_STREAM_NEW_CALI },
	{ "stream/startcali"               , VIMS_V4L_BLACKFRAME },
	{ "stream/savecali"                , VIMS_V4L_CALI },
	{ "stream/unicast"                 , VIMS_STREAM_NEW_UNICAST },
	{ "stream/mcast"                   , VIMS_STREAM_NEW_MCAST },
	{ "stream/new/picture"             , VIMS_STREAM_NEW_PICTURE },
	{ "stream/offline/recstart"        , VIMS_STREAM_OFFLINE_REC_START },
	{ "stream/offline/recstop"         , VIMS_STREAM_OFFLINE_REC_STOP },
	{ "stream/fx/on"                   , VIMS_STREAM_CHAIN_ENABLE },
	{ "stream/fx/off"                  , VIMS_STREAM_CHAIN_DISABLE },
	{ "stream/rec/start"               , VIMS_STREAM_REC_START },
	{ "stream/rec/stop"                , VIMS_STREAM_REC_STOP },
	{ "stream/v4l/brightness"          , VIMS_STREAM_SET_BRIGHTNESS },
	{ "stream/v4l/contrast"            , VIMS_STREAM_SET_CONTRAST },
	{ "stream/v4l/hue"                 , VIMS_STREAM_SET_HUE },
	{ "stream/v4l/color"               , VIMS_STREAM_SET_COLOR },
	{ "stream/v4l/whitebalance"        , VIMS_STREAM_SET_WHITE },
	{ "stream/v4l/saturation"          , VIMS_STREAM_SET_SATURATION },
	{ "stream/length"                  , VIMS_STREAM_SET_LENGTH },
	{ "stream/color"                   , VIMS_STREAM_COLOR },
	{ "video/forward"                  , VIMS_VIDEO_PLAY_FORWARD },
	{ "video/play"                     , VIMS_VIDEO_PLAY_FORWARD },
	{ "video/pause"                    , VIMS_VIDEO_PLAY_STOP },
	{ "video/nextframe"                , VIMS_VIDEO_SKIP_FRAME },
	{ "video/prevframe"                , VIMS_VIDEO_PREV_FRAME },
	{ "video/nextsecond"               , VIMS_VIDEO_SKIP_SECOND },
	{ "video/prevsecond"               , VIMS_VIDEO_PREV_SECOND },
	{ "video/gotostart"                , VIMS_VIDEO_GOTO_START },
	{ "video/gotoend"                  , VIMS_VIDEO_GOTO_END },
	{ "video/frame"                    , VIMS_VIDEO_SET_FRAME },
	{ "video/speed"                    , VIMS_VIDEO_SET_SPEED },
	{ "video/slow"                     , VIMS_VIDEO_SET_SLOW },
	{ "mcast/start"                    , VIMS_VIDEO_MCAST_START },
	{ "mcast/end"                      , VIMS_VIDEO_MCAST_STOP },
	{ "video/speedk"                   , VIMS_VIDEO_SET_SPEEDK },
	{ "editlist/paste"                 , VIMS_EDITLIST_PASTE_AT },
	{ "editlist/copy"                  , VIMS_EDITLIST_COPY },
	{ "editlist/cut"                   , VIMS_EDITLIST_CUT },
	{ "editlist/crop"                  , VIMS_EDITLIST_CROP },
	{ "editlist/add"                   , VIMS_EDITLIST_ADD },
	{ "editlist/save"                  , VIMS_EDITLIST_SAVE },
	{ "editlist/load"                  , VIMS_EDITLIST_LOAD },
	{ "sequence/status"                , VIMS_SEQUENCE_STATUS },
	{ "sequence/set"                   , VIMS_SEQUENCE_ADD },
	{ "sequence/del"                   , VIMS_SEQUENCE_DEL },
	{ "projection/inc"                 , VIMS_PROJ_INC },
	{ "projection/dec"                 , VIMS_PROJ_DEC },
	{ "projection/set"                 , VIMS_PROJ_SET_POINT },
	{ "projection/stack"               , VIMS_PROJ_STACK },
	{ "projection/toggle"              , VIMS_PROJ_TOGGLE },
	{ "chain/enable"                   , VIMS_CHAIN_ENABLE },
	{ "chain/disable"                  , VIMS_CHAIN_DISABLE },
	{ "chain/fadein"                   , VIMS_CHAIN_FADE_IN },
	{ "chain/fadeout"                  , VIMS_CHAIN_FADE_OUT },
	{ "chain/clear"                    , VIMS_CHAIN_CLEAR },
	{ "chain/opacity"                  , VIMS_CHAIN_MANUAL_FADE },
	{ "chain/entry/setarg"             , VIMS_CHAIN_ENTRY_SET_ARG_VAL },
	{ "chain/entry/defaults"           , VIMS_CHAIN_ENTRY_SET_DEFAULTS },
	{ "chain/entry/channel"            , VIMS_CHAIN_ENTRY_SET_CHANNEL },
	{ "chain/entry/source"             , VIMS_CHAIN_ENTRY_SET_SOURCE },
	{ "chain/entry/srccha"             , VIMS_CHAIN_ENTRY_SET_SOURCE_CHANNEL },
	{ "chain/entry/clear"              , VIMS_CHAIN_ENTRY_CLEAR },
	{ "chain/entry/up"                 , VIMS_CHAIN_ENTRY_UP },
	{ "chain/entry/down"               , VIMS_CHAIN_ENTRY_DOWN },
	{ "chain/entry/srctoggle"          , VIMS_CHAIN_ENTRY_SOURCE_TOGGLE },
	{ "chain/entry/incarg"             , VIMS_CHAIN_ENTRY_INC_ARG },
	{ "chain/entry/decarg"             , VIMS_CHAIN_ENTRY_DEC_ARG },
	{ "chain/entry/state"              , VIMS_CHAIN_ENTRY_SET_STATE },
	{ "chain/channel/inc"              , VIMS_CHAIN_ENTRY_CHANNEL_INC },
	{ "chain/channel/dec"              , VIMS_CHAIN_ENTRY_CHANNEL_DEC },
#ifdef HAVE_FREETYPE
	{ "display/copyright"              , VIMS_COPYRIGHT },
#endif
	{ "vloopback/start"                , VIMS_VLOOPBACK_START },
	{ "vloopback/stop"                 , VIMS_VLOOPBACK_STOP },
	{ "y4m/start"                      , VIMS_OUTPUT_Y4M_START },
	{ "y4m/stop"                       , VIMS_OUTPUT_Y4M_STOP },
	{ NULL                              , -1 }
};

/*
 * Selectors that answer over the TCP command connection. Their replies have
 * no destination for an OSC sender, so they are not part of the address space.
 */
static int vj_osc_is_reply_event(int id)
{
	if(id >= 400 && id < 500)
		return !(id == VIMS_SEQUENCE_QUEUE || id == VIMS_EDITLIST_MOVE_RANGE);

	switch(id) {
		case VIMS_PROJECTION:
		case VIMS_VIEWPORT:
		case VIMS_AUDIO_BEAT_STATE:
			return 1;
		default:
			break;
	}
	return 0;
}

static int vj_osc_event_exposed(int id)
{
	if(id <= 0 || id >= VJ_OSC_VIMS_MAX)
		return 0;
	if(!vj_event_exists(id))
		return 0;
	return !vj_osc_is_reply_event(id);
}

static int vj_osc_is_bundle_slot(int id)
{
	return (id >= VIMS_BUNDLE_START && id < VIMS_BUNDLE_END && !vj_event_exists(id));
}

/* ----------------------------------------------------------------------
 * wire helpers (OSC is big-endian on every architecture)
 * ---------------------------------------------------------------------- */

static uint32_t vj_osc_be32(const unsigned char *b)
{
	return ((uint32_t) b[0] << 24) | ((uint32_t) b[1] << 16) |
	       ((uint32_t) b[2] << 8) | (uint32_t) b[3];
}

static uint64_t vj_osc_be64(const unsigned char *b)
{
	return ((uint64_t) vj_osc_be32(b) << 32) | (uint64_t) vj_osc_be32(b + 4);
}

static void vj_osc_put_be32(unsigned char *b, uint32_t v)
{
	b[0] = (unsigned char) ((v >> 24) & 0xff);
	b[1] = (unsigned char) ((v >> 16) & 0xff);
	b[2] = (unsigned char) ((v >> 8) & 0xff);
	b[3] = (unsigned char) (v & 0xff);
}

static int vj_osc_pad4(int n)
{
	return (n + 3) & ~3;
}

static int vj_osc_strnlen0(const char *s, int max)
{
	int i;
	for(i = 0; i < max; i++) {
		if(s[i] == 0)
			return i;
	}
	return max;
}

/* ----------------------------------------------------------------------
 * argument decoding
 * ---------------------------------------------------------------------- */

static int vj_osc_decode_args(int arglen, const void *vargs, osc_val *vals, int max_vals, int *n_vals)
{
	const unsigned char *a = (const unsigned char*) vargs;
	int tag_len, offset, t, n = 0;

	*n_vals = 0;
	if(arglen <= 0 || a == NULL)
		return 1;

	if(a[0] != ',') {
		/* message without a type tag string: a list of int32 */
		int k;
		if((arglen % 4) != 0) {
			veejay_msg(VEEJAY_MSG_ERROR, "OSC: untyped argument data is not a multiple of 4 bytes");
			return 0;
		}
		if(arglen / 4 > max_vals) {
			veejay_msg(VEEJAY_MSG_ERROR, "OSC: too many arguments (max %d)", max_vals);
			return 0;
		}
		for(k = 0; k < arglen / 4; k++) {
			memset(&vals[k], 0, sizeof(osc_val));
			vals[k].type = OSC_VAL_INT;
			vals[k].tag = 'i';
			vals[k].i = (int32_t) vj_osc_be32(a + k * 4);
		}
		*n_vals = arglen / 4;
		return 1;
	}

	tag_len = vj_osc_strnlen0((const char*) a, arglen);
	if(tag_len >= arglen) {
		veejay_msg(VEEJAY_MSG_ERROR, "OSC: type tag string is not terminated");
		return 0;
	}
	offset = vj_osc_pad4(tag_len + 1);

	for(t = 1; t < tag_len; t++) {
		char tag = (char) a[t];
		osc_val *v;
		int need = 0;

		if(n >= max_vals) {
			veejay_msg(VEEJAY_MSG_ERROR, "OSC: too many arguments (max %d)", max_vals);
			return 0;
		}

		v = &vals[n];
		memset(v, 0, sizeof(osc_val));
		v->tag = tag;

		switch(tag) {
			case 'i': case 'f': case 'c':
				need = 4; break;
			case 'h': case 'd':
				need = 8; break;
			default:
				break;
		}

		if(need > 0 && (offset + need) > arglen) {
			veejay_msg(VEEJAY_MSG_ERROR, "OSC: argument %d ('%c') is truncated", n, tag);
			return 0;
		}

		switch(tag) {
			case 'i':
				v->type = OSC_VAL_INT;
				v->i = (int32_t) vj_osc_be32(a + offset);
				break;
			case 'h':
				v->type = OSC_VAL_INT;
				v->i = (int64_t) vj_osc_be64(a + offset);
				break;
			case 'f':
			{
				union { uint32_t u; float f; } cv;
				cv.u = vj_osc_be32(a + offset);
				v->type = OSC_VAL_FLOAT;
				v->f = (double) cv.f;
				break;
			}
			case 'd':
			{
				union { uint64_t u; double d; } cv;
				cv.u = vj_osc_be64(a + offset);
				v->type = OSC_VAL_FLOAT;
				v->f = cv.d;
				break;
			}
			case 'c':
				v->type = OSC_VAL_STRING;
				v->c[0] = (char) (vj_osc_be32(a + offset) & 0xff);
				v->c[1] = '\0';
				v->s = v->c;
				v->slen = (v->c[0] != '\0') ? 1 : 0;
				break;
			case 's':
			case 'S':
			{
				int avail = arglen - offset;
				int slen;
				if(avail <= 0) {
					veejay_msg(VEEJAY_MSG_ERROR, "OSC: argument %d (string) is truncated", n);
					return 0;
				}
				slen = vj_osc_strnlen0((const char*) a + offset, avail);
				if(slen >= avail) {
					veejay_msg(VEEJAY_MSG_ERROR, "OSC: argument %d (string) is not terminated", n);
					return 0;
				}
				v->type = OSC_VAL_STRING;
				v->s = (const char*) a + offset;
				v->slen = slen;
				need = vj_osc_pad4(slen + 1);
				break;
			}
			case 'T':
				v->type = OSC_VAL_INT;
				v->i = 1;
				break;
			case 'F':
				v->type = OSC_VAL_INT;
				v->i = 0;
				break;
			case 'N':
			case 'I':
				v->type = OSC_VAL_NIL;
				break;
			default:
				veejay_msg(VEEJAY_MSG_ERROR,
					"OSC: argument type '%c' is not supported (use i, f, h, d, s, S, c, T, F, N or I)", tag);
				return 0;
		}

		offset += need;
		n++;
	}

	*n_vals = n;
	return 1;
}

static int vj_osc_double_to_int(double d, int *out)
{
	if(d != d)
		return 0; /* NaN */
	if(d >= (double) INT_MAX)
		*out = INT_MAX;
	else if(d <= (double) INT_MIN)
		*out = INT_MIN;
	else if(d >= 0.0)
		*out = (int) (d + 0.5);
	else
		*out = -((int) (-d + 0.5));
	return 1;
}

/* returns 1 on success, -1 for nil (use the default), 0 if not a number */
static int vj_osc_val_to_int(const osc_val *v, int *out)
{
	switch(v->type) {
		case OSC_VAL_INT:
			if(v->i > INT_MAX)
				*out = INT_MAX;
			else if(v->i < INT_MIN)
				*out = INT_MIN;
			else
				*out = (int) v->i;
			return 1;
		case OSC_VAL_FLOAT:
			return vj_osc_double_to_int(v->f, out);
		case OSC_VAL_STRING:
		{
			char tmp[64];
			char *end = NULL;
			double d;
			if(v->slen <= 0 || v->slen >= (int) sizeof(tmp))
				return 0;
			memcpy(tmp, v->s, v->slen);
			tmp[v->slen] = '\0';
			errno = 0;
			d = strtod(tmp, &end);
			if(end == tmp || errno == ERANGE)
				return 0;
			while(*end && isspace((unsigned char) *end))
				end++;
			if(*end != '\0')
				return 0;
			return vj_osc_double_to_int(d, out);
		}
		case OSC_VAL_NIL:
		default:
			break;
	}
	return -1;
}

static int vj_osc_val_is_true(const osc_val *v)
{
	int iv = 0;
	switch(v->type) {
		case OSC_VAL_NIL:
			return 1;
		case OSC_VAL_FLOAT:
			return (v->f != 0.0);
		case OSC_VAL_INT:
			return (v->i != 0);
		case OSC_VAL_STRING:
			if(v->slen <= 0)
				return 0;
			if(vj_osc_val_to_int(v, &iv) == 1)
				return iv != 0;
			return 1;
	}
	return 1;
}

/* append the text form of an argument; numbers are written as integers */
static int vj_osc_append_val(char *dst, int cap, int *len, const osc_val *v, int separate)
{
	char num[32];
	const char *src = NULL;
	int slen = 0;

	if(v->type == OSC_VAL_NIL)
		return 1;

	if(v->type == OSC_VAL_STRING) {
		src = v->s;
		slen = v->slen;
	} else {
		int iv = 0;
		if(vj_osc_val_to_int(v, &iv) != 1)
			return 0;
		slen = snprintf(num, sizeof(num), "%d", iv);
		src = num;
	}

	if(separate && *len > 0) {
		if(*len + 1 > cap)
			return 0;
		dst[(*len)++] = ' ';
	}
	if(*len + slen > cap)
		return 0;
	memcpy(dst + *len, src, slen);
	*len += slen;
	dst[*len] = '\0';
	return 1;
}

/* ----------------------------------------------------------------------
 * dispatch context
 *
 * OSC senders are not TCP clients. While an OSC message is executed the
 * current link points to a connection slot that is not in use: replies from
 * handlers are dropped instead of being written to whichever TCP client was
 * handled last, and that client's remote playback mode is not inherited.
 * ---------------------------------------------------------------------- */

static int vj_osc_link_in_use(veejay_t *v, int port, int link)
{
	if(v->vjs[port] == NULL)
		return 0;
	return vj_server_link_used(v->vjs[port], link);
}

static void vj_osc_dispatch_begin(osc_dispatch_ctx *ctx)
{
	veejay_t *v = osc_info;
	int i;

	ctx->link = -1;
	ctx->saved_link = v->uc->current_link;
	ctx->saved_remote_id = v->remote_id;
	ctx->saved_rmode = -1;

	for(i = VJ_MAX_CONNECTIONS - 1; i >= 0; i--) {
		if(vj_osc_link_in_use(v, VEEJAY_PORT_CMD, i) ||
		   vj_osc_link_in_use(v, VEEJAY_PORT_STA, i) ||
		   vj_osc_link_in_use(v, VEEJAY_PORT_DAT, i))
			continue;
		ctx->link = i;
		break;
	}

	if(ctx->link >= 0) {
		v->uc->current_link = ctx->link;
		if(v->rmodes) {
			ctx->saved_rmode = v->rmodes[ctx->link];
			v->rmodes[ctx->link] = -1;
		}
	}
	v->remote_id = 0;
}

static void vj_osc_dispatch_end(osc_dispatch_ctx *ctx)
{
	veejay_t *v = osc_info;

	if(ctx->link >= 0 && v->rmodes)
		v->rmodes[ctx->link] = ctx->saved_rmode;
	v->uc->current_link = ctx->saved_link;
	v->remote_id = ctx->saved_remote_id;
}

static const char *vj_osc_event_name(int id)
{
	if(osc_self && osc_self->names && id > 0 && id < VJ_OSC_VIMS_MAX && osc_self->names[id])
		return osc_self->names[id];
	return NULL;
}

static void vj_osc_print_usage(int id, const char *reason)
{
	char *descr = vj_event_vevo_get_event_name(id);
	char *fmt = vj_event_vevo_get_event_format(id);
	const char *name = vj_osc_event_name(id);
	int np = vj_event_vevo_get_num_args(id);
	int k;

	veejay_msg(VEEJAY_MSG_ERROR, "OSC /vims/%03d%s%s (%s): %s",
		id, name ? " /vims/" : "", name ? name : "", descr ? descr : "?", reason);
	veejay_msg(VEEJAY_MSG_ERROR, "\tArguments: %s", (np > 0 && fmt) ? fmt : "none");
	for(k = 0; k < np; k++) {
		char *help = vj_event_vevo_help_vims(id, k);
		veejay_msg(VEEJAY_MSG_ERROR, "\t\tArgument %d: %s (default %d)",
			k, help ? help : "", vj_event_vevo_get_default_value(id, k));
		if(help)
			free(help);
	}

	if(descr) free(descr);
	if(fmt) free(fmt);
}

static int vj_osc_format_slots(const char *fmt, int np, char *slots)
{
	const char *p = fmt;
	int k = 0;

	while(p && *p && k < np) {
		if(p[0] == '%' && p[1] != '\0') {
			slots[k++] = (p[1] == 's') ? 's' : 'd';
			p += 2;
		}
		else
			p++;
	}
	while(k < np)
		slots[k++] = 'd';
	return np;
}

static void vj_osc_fire_vims(int id, const osc_val *vals, int n)
{
	int np = vj_event_vevo_get_num_args(id);
	int flags = vj_event_vevo_get_flags(id);
	char *fmt = vj_event_vevo_get_event_format(id);
	char slots[VJ_OSC_MAX_VIMS_ARGS];
	int iargs[VJ_OSC_MAX_VIMS_ARGS + 1];
	char *str = NULL;
	int str_slot = -1;
	int n_str = 0;
	int long_tail = 0;
	int k;
	osc_dispatch_ctx ctx;

	memset(iargs, 0, sizeof(iargs));

	if(np < 0 || np > VJ_OSC_MAX_VIMS_ARGS) {
		veejay_msg(VEEJAY_MSG_ERROR, "OSC: VIMS %03d has %d arguments, cannot dispatch", id, np);
		goto done;
	}

	if(np == 0) {
		/* a trigger value of 0 / false (button release) does not fire */
		if(n > 0 && !vj_osc_val_is_true(&vals[0]))
			goto done;
		vj_osc_dispatch_begin(&ctx);
		vj_event_fire_net_event(osc_info, id, NULL, iargs, 0, 0);
		vj_osc_dispatch_end(&ctx);
		goto done;
	}

	vj_osc_format_slots(fmt, np, slots);
	for(k = 0; k < np; k++) {
		if(slots[k] == 's') {
			if(str_slot < 0)
				str_slot = k;
			n_str++;
		}
	}

	if(n_str > 1) {
		vj_osc_print_usage(id, "events with more than one string argument cannot be sent over OSC");
		goto done;
	}

	long_tail = (str_slot == np - 1 && (flags & VIMS_LONG_PARAMS));

	if(n > np && !long_tail) {
		vj_osc_print_usage(id, "too many arguments");
		goto done;
	}

	if(n < np && (flags & VIMS_REQUIRE_ALL_PARAMS)) {
		vj_osc_print_usage(id, "all arguments are required");
		goto done;
	}

	for(k = 0; k < np; k++)
		iargs[k] = (slots[k] == 'd') ? vj_event_vevo_get_default_value(id, k) : 0;

	for(k = 0; k < np && k < n; k++) {
		if(slots[k] == 'd') {
			if(vj_osc_val_to_int(&vals[k], &iargs[k]) == 0) {
				char reason[64];
				snprintf(reason, sizeof(reason), "argument %d is not a number", k);
				vj_osc_print_usage(id, reason);
				goto done;
			}
		}
		else {
			int cap = (flags & VIMS_LONG_PARAMS) ? VJ_OSC_LONG_STRING : VJ_OSC_SHORT_STRING;
			int last = long_tail ? n : k + 1;
			int len = 0;
			int j;

			str = (char*) vj_calloc(cap + 1);
			if(!str)
				goto done;
			for(j = k; j < last; j++) {
				if(!vj_osc_append_val(str, cap, &len, &vals[j], j > k)) {
					char reason[96];
					snprintf(reason, sizeof(reason),
						"string argument %d is invalid or longer than %d bytes", k, cap);
					vj_osc_print_usage(id, reason);
					goto done;
				}
			}
		}
	}

	if(str_slot >= 0 && str == NULL) {
		str = vj_strdup("");
		if(!str)
			goto done;
	}

	vj_osc_dispatch_begin(&ctx);
	vj_event_fire_net_event(osc_info, id, str, iargs, np, 0);
	vj_osc_dispatch_end(&ctx);

done:
	if(fmt)
		free(fmt);
	if(str)
		free(str);
}

static void vj_osc_fire_bundle(int id, const osc_val *vals, int n)
{
	char msg[16];
	osc_dispatch_ctx ctx;

	if(n > 0 && !vj_osc_val_is_true(&vals[0]))
		return;

	if(!vj_event_bundle_exists(id)) {
		veejay_msg(VEEJAY_MSG_ERROR, "OSC /vims/%03d: bundle %d does not exist", id, id);
		return;
	}

	snprintf(msg, sizeof(msg), "%03d:;", id);
	vj_osc_dispatch_begin(&ctx);
	vj_event_parse_msg(osc_info, msg, (int) strlen(msg));
	vj_osc_dispatch_end(&ctx);
}

/* /osc/vims "NNN:args;" executes a VIMS text message */
static void vj_osc_fire_raw(const osc_val *vals, int n)
{
	char *msg;
	int len = 0;
	int k;
	osc_dispatch_ctx ctx;

	if(n < 1 || vals[0].type != OSC_VAL_STRING || vals[0].slen < 4) {
		veejay_msg(VEEJAY_MSG_ERROR, "OSC /osc/vims expects a VIMS message string, for example \"080:1;\"");
		return;
	}

	msg = (char*) vj_calloc(VJ_OSC_LONG_STRING + 1);
	if(!msg)
		return;

	for(k = 0; k < n; k++) {
		if(!vj_osc_append_val(msg, VJ_OSC_LONG_STRING, &len, &vals[k], k > 0)) {
			veejay_msg(VEEJAY_MSG_ERROR, "OSC /osc/vims: message is invalid or longer than %d bytes", VJ_OSC_LONG_STRING);
			free(msg);
			return;
		}
	}

	if(isdigit((unsigned char) msg[0]) && isdigit((unsigned char) msg[1]) && isdigit((unsigned char) msg[2])) {
		int id = (msg[0] - '0') * 100 + (msg[1] - '0') * 10 + (msg[2] - '0');
		if(!vj_osc_event_exposed(id) && !vj_osc_is_bundle_slot(id)) {
			veejay_msg(VEEJAY_MSG_ERROR, "OSC /osc/vims: VIMS %03d is %s", id,
				vj_event_exists(id) ? "answered over the TCP command connection and not available over OSC" : "unknown");
			free(msg);
			return;
		}
	}
	else if(strncasecmp(msg, "BUN", 3) == 0) {
		/* a bundle may only carry events that are available over OSC */
		const char *b = strchr(msg, '{');
		const char *e = b ? strchr(b, '}') : NULL;
		if(!b || !e) {
			veejay_msg(VEEJAY_MSG_ERROR, "OSC /osc/vims: malformed bundle");
			free(msg);
			return;
		}
		for(const char *q = b + 1; q < e; ) {
			while(q < e && (*q == ' ' || *q == ';'))
				q++;
			if(q >= e)
				break;
			if(e - q < 3 || !isdigit((unsigned char) q[0]) || !isdigit((unsigned char) q[1]) ||
			   !isdigit((unsigned char) q[2])) {
				veejay_msg(VEEJAY_MSG_ERROR, "OSC /osc/vims: bundle contains a non-VIMS message");
				free(msg);
				return;
			}
			int bid = (q[0] - '0') * 100 + (q[1] - '0') * 10 + (q[2] - '0');
			if(!vj_osc_event_exposed(bid) && !vj_osc_is_bundle_slot(bid)) {
				veejay_msg(VEEJAY_MSG_ERROR, "OSC /osc/vims: bundle contains VIMS %03d, which is not available over OSC", bid);
				free(msg);
				return;
			}
			const char *semi = memchr(q, ';', (size_t)(e - q));
			q = semi ? semi + 1 : e;
		}
	}
	else if(strncasecmp(msg, "KEY", 3) != 0) {
		veejay_msg(VEEJAY_MSG_ERROR, "OSC /osc/vims: '%s' is not a VIMS message", msg);
		free(msg);
		return;
	}

	vj_osc_dispatch_begin(&ctx);
	vj_event_parse_msg(osc_info, msg, len);
	vj_osc_dispatch_end(&ctx);
	free(msg);
}

/* ----------------------------------------------------------------------
 * replies (/osc/list, /osc/help)
 * ---------------------------------------------------------------------- */

typedef struct osc_reply_t {
	char tags[64];
	int ntags;
	unsigned char data[VJ_OSC_REPLY_MAX];
	int dlen;
} osc_reply;

static void vj_osc_reply_init(osc_reply *r)
{
	r->ntags = 0;
	r->dlen = 0;
	r->tags[0] = '\0';
}

static void vj_osc_reply_int(osc_reply *r, int v)
{
	if(r->ntags >= (int) sizeof(r->tags) - 2 || r->dlen + 4 > VJ_OSC_REPLY_MAX)
		return;
	r->tags[r->ntags++] = 'i';
	r->tags[r->ntags] = '\0';
	vj_osc_put_be32(r->data + r->dlen, (uint32_t) v);
	r->dlen += 4;
}

static void vj_osc_reply_str(osc_reply *r, const char *s)
{
	int slen, room, padded;

	if(s == NULL)
		s = "";
	if(r->ntags >= (int) sizeof(r->tags) - 2)
		return;

	slen = (int) strlen(s);
	room = VJ_OSC_REPLY_MAX - r->dlen - 4;
	if(room <= 0)
		return;
	if(slen >= room)
		slen = room - 1;
	padded = vj_osc_pad4(slen + 1);

	memset(r->data + r->dlen, 0, padded);
	memcpy(r->data + r->dlen, s, slen);
	r->dlen += padded;
	r->tags[r->ntags++] = 's';
	r->tags[r->ntags] = '\0';
}

static int vj_osc_reply_send(NetworkReturnAddressPtr ra, const struct sockaddr_in *dest,
			     const char *address, const osc_reply *r)
{
	unsigned char out[VJ_OSC_REPLY_MAX + 256];
	int alen = (int) strlen(address);
	int apad = vj_osc_pad4(alen + 1);
	int tpad = vj_osc_pad4(r->ntags + 2);
	int len = 0;

	if(apad + tpad + r->dlen > (int) sizeof(out))
		return 0;

	memset(out, 0, apad + tpad);
	memcpy(out, address, alen);
	len = apad;
	out[len] = ',';
	memcpy(out + len + 1, r->tags, r->ntags);
	len += tpad;
	memcpy(out + len, r->data, r->dlen);
	len += r->dlen;

	return sendto(ra->sockfd, out, len, 0, (const struct sockaddr*) dest, sizeof(*dest)) == len;
}

/* reply destination: the sender, or the port / host given in the arguments */
static int vj_osc_reply_dest(NetworkReturnAddressPtr ra, const osc_val *vals, int n, int first,
			     struct sockaddr_in *dest)
{
	int k;

	if(ra == NULL)
		return 0;

	memcpy(dest, &(ra->cl_addr), sizeof(*dest));
	dest->sin_family = AF_INET;

	for(k = first; k < n; k++) {
		if(vals[k].type == OSC_VAL_STRING) {
			char host[64];
			if(vals[k].slen <= 0 || vals[k].slen >= (int) sizeof(host))
				return 0;
			memcpy(host, vals[k].s, vals[k].slen);
			host[vals[k].slen] = '\0';
			if(strcasecmp(host, "localhost") == 0)
				snprintf(host, sizeof(host), "127.0.0.1");
			if(inet_pton(AF_INET, host, &(dest->sin_addr)) != 1) {
				veejay_msg(VEEJAY_MSG_ERROR, "OSC: reply host must be a numeric IPv4 address, not '%s'", host);
				return 0;
			}
			/* replies go to the sender or to this machine only, so a forged
			   request cannot direct the (large) reply at a third party */
			if(dest->sin_addr.s_addr != ra->cl_addr.sin_addr.s_addr &&
			   (ntohl(dest->sin_addr.s_addr) >> 24) != 127) {
				veejay_msg(VEEJAY_MSG_ERROR, "OSC: reply host %s is neither the sender nor this machine", host);
				return 0;
			}
		}
		else {
			int port = 0;
			if(vj_osc_val_to_int(&vals[k], &port) != 1 || port <= 0 || port > 65535) {
				veejay_msg(VEEJAY_MSG_ERROR, "OSC: invalid reply port");
				return 0;
			}
			dest->sin_port = htons((uint16_t) port);
		}
	}

	if(dest->sin_port == 0)
		return 0;
	return 1;
}

static void vj_osc_send_list(NetworkReturnAddressPtr ra, const osc_val *vals, int n)
{
	struct sockaddr_in dest;
	osc_reply r;
	char numeric[32];
	char named[128];
	int id, i;
	int n_events = 0, n_aliases = 0, n_bundles = 0;

	if(!vj_osc_reply_dest(ra, vals, n, 0, &dest)) {
		veejay_msg(VEEJAY_MSG_ERROR, "OSC /osc/list: no reply destination");
		return;
	}

	for(id = 1; id < VJ_OSC_VIMS_MAX; id++) {
		if(vj_osc_event_exposed(id)) {
			char *descr = vj_event_vevo_get_event_name(id);
			char *fmt = vj_event_vevo_get_event_format(id);
			const char *name = vj_osc_event_name(id);
			int np = vj_event_vevo_get_num_args(id);

			snprintf(numeric, sizeof(numeric), "/vims/%03d", id);
			if(name)
				snprintf(named, sizeof(named), "/vims/%s", name);
			else
				named[0] = '\0';

			vj_osc_reply_init(&r);
			vj_osc_reply_int(&r, id);
			vj_osc_reply_str(&r, numeric);
			vj_osc_reply_str(&r, named);
			vj_osc_reply_str(&r, (np > 0 && fmt) ? fmt : "");
			vj_osc_reply_int(&r, np);
			vj_osc_reply_str(&r, descr);
			if(vj_osc_reply_send(ra, &dest, "/osc/list/event", &r))
				n_events++;

			if(descr) free(descr);
			if(fmt) free(fmt);
		}
		else if(vj_osc_is_bundle_slot(id) && vj_event_bundle_exists(id)) {
			snprintf(numeric, sizeof(numeric), "/vims/%03d", id);
			vj_osc_reply_init(&r);
			vj_osc_reply_int(&r, id);
			vj_osc_reply_str(&r, numeric);
			if(vj_osc_reply_send(ra, &dest, "/osc/list/bundle", &r))
				n_bundles++;
		}
	}

	for(i = 0; osc_alias_layouts[i].name != NULL; i++) {
		if(!vj_osc_event_exposed(osc_alias_layouts[i].vims_id))
			continue;
		snprintf(named, sizeof(named), "/%s", osc_alias_layouts[i].name);
		snprintf(numeric, sizeof(numeric), "/vims/%03d", osc_alias_layouts[i].vims_id);
		vj_osc_reply_init(&r);
		vj_osc_reply_str(&r, named);
		vj_osc_reply_str(&r, numeric);
		vj_osc_reply_int(&r, osc_alias_layouts[i].vims_id);
		if(vj_osc_reply_send(ra, &dest, "/osc/list/alias", &r))
			n_aliases++;
	}

	vj_osc_reply_init(&r);
	vj_osc_reply_int(&r, n_events);
	vj_osc_reply_int(&r, n_aliases);
	vj_osc_reply_int(&r, n_bundles);
	vj_osc_reply_send(ra, &dest, "/osc/list/end", &r);

	veejay_msg(VEEJAY_MSG_INFO, "OSC: sent %d events, %d aliases and %d bundles to %s:%d",
		n_events, n_aliases, n_bundles, inet_ntoa(dest.sin_addr), ntohs(dest.sin_port));
}

/* resolve "399", "/vims/399", "fx.transport", "/vims/fx.transport" or "/sample/play" */
static int vj_osc_resolve_target(const osc_val *v)
{
	char tmp[256];
	const char *p;
	int id, i;

	if(v->type == OSC_VAL_INT || v->type == OSC_VAL_FLOAT) {
		if(vj_osc_val_to_int(v, &id) != 1)
			return -1;
		return id;
	}
	if(v->type != OSC_VAL_STRING || v->slen <= 0 || v->slen >= (int) sizeof(tmp))
		return -1;

	memcpy(tmp, v->s, v->slen);
	tmp[v->slen] = '\0';
	p = tmp;

	for(i = 0; osc_alias_layouts[i].name != NULL; i++) {
		const char *a = osc_alias_layouts[i].name;
		if(strcmp(p, a) == 0 || (p[0] == '/' && strcmp(p + 1, a) == 0))
			return osc_alias_layouts[i].vims_id;
	}

	if(strncmp(p, "/vims/", 6) == 0)
		p += 6;
	else if(p[0] == '/')
		p++;

	if(isdigit((unsigned char) p[0])) {
		char *end = NULL;
		long l = strtol(p, &end, 10);
		if(end && *end == '\0' && l > 0 && l < VJ_OSC_VIMS_MAX)
			return (int) l;
		return -1;
	}

	for(id = 1; id < VJ_OSC_VIMS_MAX; id++) {
		const char *name = vj_osc_event_name(id);
		if(name && strcasecmp(name, p) == 0)
			return id;
	}
	return -1;
}

static void vj_osc_send_help(NetworkReturnAddressPtr ra, const osc_val *vals, int n)
{
	static const char *usage =
		"/vims/NNN or /vims/<name> [args]; /osc/list [port] [host]; "
		"/osc/help <selector|name|address> [port] [host]; /osc/vims \"NNN:args;\"";
	struct sockaddr_in dest;
	osc_reply r;
	int have_dest;
	int id, np, flags, k;
	char numeric[32];
	char named[128];
	char *descr, *fmt;
	char slots[VJ_OSC_MAX_VIMS_ARGS];
	const char *name;

	have_dest = vj_osc_reply_dest(ra, vals, n, n > 0 ? 1 : 0, &dest);

	if(n < 1) {
		veejay_msg(VEEJAY_MSG_INFO, "OSC usage: %s", usage);
		if(have_dest) {
			vj_osc_reply_init(&r);
			vj_osc_reply_str(&r, usage);
			vj_osc_reply_send(ra, &dest, "/osc/help", &r);
		}
		return;
	}

	id = vj_osc_resolve_target(&vals[0]);
	if(id <= 0 || !vj_osc_event_exposed(id)) {
		veejay_msg(VEEJAY_MSG_ERROR, "OSC /osc/help: unknown OSC address or selector");
		if(have_dest) {
			vj_osc_reply_init(&r);
			vj_osc_reply_str(&r, "unknown OSC address or selector");
			vj_osc_reply_send(ra, &dest, "/osc/help/error", &r);
		}
		return;
	}

	descr = vj_event_vevo_get_event_name(id);
	fmt = vj_event_vevo_get_event_format(id);
	np = vj_event_vevo_get_num_args(id);
	flags = vj_event_vevo_get_flags(id);
	name = vj_osc_event_name(id);

	if(np < 0) np = 0;
	if(np > VJ_OSC_MAX_VIMS_ARGS) np = VJ_OSC_MAX_VIMS_ARGS;
	vj_osc_format_slots(fmt, np, slots);

	snprintf(numeric, sizeof(numeric), "/vims/%03d", id);
	if(name)
		snprintf(named, sizeof(named), "/vims/%s", name);
	else
		named[0] = '\0';

	veejay_msg(VEEJAY_MSG_INFO, "OSC %s%s%s: %s", numeric, name ? " " : "", named, descr ? descr : "");
	veejay_msg(VEEJAY_MSG_INFO, "\tArguments: %s (%s)", (np > 0 && fmt) ? fmt : "none",
		(flags & VIMS_REQUIRE_ALL_PARAMS) ? "all required" : "omitted arguments use defaults");

	vj_osc_reply_init(&r);
	vj_osc_reply_int(&r, id);
	vj_osc_reply_str(&r, numeric);
	vj_osc_reply_str(&r, named);
	vj_osc_reply_str(&r, descr);
	vj_osc_reply_str(&r, (np > 0 && fmt) ? fmt : "");
	vj_osc_reply_int(&r, np);
	vj_osc_reply_str(&r, (flags & VIMS_REQUIRE_ALL_PARAMS) ? "required" : "optional");

	for(k = 0; k < np; k++) {
		char *help = vj_event_vevo_help_vims(id, k);
		if(slots[k] == 'd') {
			int def = vj_event_vevo_get_default_value(id, k);
			veejay_msg(VEEJAY_MSG_INFO, "\t\tArgument %d: %s (default %d)", k, help ? help : "", def);
			vj_osc_reply_str(&r, help);
			vj_osc_reply_int(&r, def);
		}
		else {
			veejay_msg(VEEJAY_MSG_INFO, "\t\tArgument %d: %s (string)", k, help ? help : "");
			vj_osc_reply_str(&r, help);
			vj_osc_reply_str(&r, "");
		}
		if(help)
			free(help);
	}

	if(have_dest)
		vj_osc_reply_send(ra, &dest, "/osc/help", &r);

	if(descr) free(descr);
	if(fmt) free(fmt);
}

/* ----------------------------------------------------------------------
 * status sender (liblo)
 * ---------------------------------------------------------------------- */

#ifdef HAVE_LIBLO
static int osc_has_connection(const char *name)
{
	int i;
	for(i = 0; i < VJ_OSC_MAX_SENDERS; i++) {
		vevo_port_t *port = osc_clients[i];
		size_t len;
		char *con;
		int found = 0;

		if(port == NULL)
			continue;

		len = vevo_property_element_size(port, "connection", 0);
		if(len <= 0)
			continue;
		con = (char*) vj_calloc(len + 1);
		if(!con)
			continue;
		if(vevo_property_get(port, "connection", 0, &con) == VEVO_NO_ERROR)
			found = (strcasecmp(con, name) == 0);
		free(con);
		if(found)
			return 1;
	}
	return 0;
}

static void osc_add_client(const osc_val *vals, int n)
{
	char host[256];
	char port[8];
	char name[300];
	char *cmd = "/status";
	char *nptr = name;
	int port_num = -1;
	int have_host = 0;
	int free_id = -1;
	int i;
	lo_address t;

	for(i = 0; i < n; i++) {
		if(vals[i].type == OSC_VAL_STRING && !have_host) {
			if(vals[i].slen <= 0 || vals[i].slen >= (int) sizeof(host))
				break;
			memcpy(host, vals[i].s, vals[i].slen);
			host[vals[i].slen] = '\0';
			have_host = 1;
		}
		else if(port_num < 0) {
			if(vj_osc_val_to_int(&vals[i], &port_num) != 1)
				port_num = -1;
		}
	}

	if(!have_host || port_num <= 0 || port_num > 65535) {
		veejay_msg(VEEJAY_MSG_ERROR, "OSC /osc/sender: invalid arguments, use HOSTNAME PORT");
		return;
	}

	for(i = 0; i < VJ_OSC_MAX_SENDERS; i++) {
		if(osc_clients[i] == NULL) {
			free_id = i;
			break;
		}
	}

	if(free_id == -1) {
		veejay_msg(VEEJAY_MSG_ERROR, "Unable to add more OSC senders");
		return;
	}

	snprintf(port, sizeof(port), "%d", port_num);
	snprintf(name, sizeof(name), "%s:%s", host, port);

	if(osc_has_connection(name)) {
		veejay_msg(VEEJAY_MSG_ERROR, "There already exists a status sender for %s", name);
		return;
	}

	t = lo_address_new(host, port);
	if(t == NULL) {
		veejay_msg(VEEJAY_MSG_ERROR, "Unable to resolve OSC sender address %s", name);
		return;
	}

	osc_clients[free_id] = vpn(VEVO_ANONYMOUS_PORT);
	osc_client_errors[free_id] = 0;

	if(vevo_property_set(osc_clients[free_id], "lo", VEVO_ATOM_TYPE_VOIDPTR, 1, &t) != VEVO_NO_ERROR ||
	   vevo_property_set(osc_clients[free_id], "cmd", VEVO_ATOM_TYPE_STRING, 1, &cmd) != VEVO_NO_ERROR ||
	   vevo_property_set(osc_clients[free_id], "connection", VEVO_ATOM_TYPE_STRING, 1, &nptr) != VEVO_NO_ERROR) {
		veejay_msg(VEEJAY_MSG_ERROR, "Unable to store OSC sender %s", name);
		lo_address_free(t);
		vpf(osc_clients[free_id]);
		osc_clients[free_id] = NULL;
		return;
	}

	veejay_msg(VEEJAY_MSG_INFO, "Configured OSC sender to %s, send /status [ArgList] every cycle", name);
}

static int osc_client_status_send(lo_address t, char *cmd)
{
	sample_info *s;
	vj_tag *tag;
	int err = 0;

	switch( osc_info->uc->playback_mode ) {
		case VJ_PLAYBACK_MODE_SAMPLE:
			s = sample_get( osc_info->uc->sample_id );
			if(s == NULL)
				return 1;
			err = lo_send( t,
				 cmd,
				 "iiiiiiiiiiiiiiiii",
				 osc_info->uc->playback_mode,
				 osc_info->real_fps,
				 (int) osc_info->settings->current_frame_num,
				 osc_info->uc->sample_id,
				 s->effect_toggle,
				 s->first_frame,
				 s->last_frame,
				 s->speed,
				 s->dup,
				 s->looptype,
				 s->marker_start,
				 s->marker_end,
				 sample_size(),
				 (int)( 100.0f/osc_info->settings->spvf ),
				 osc_info->settings->cycle_count[0],
				 osc_info->settings->cycle_count[1],
				 vj_macro_get_status(sample_get_macro(osc_info->uc->sample_id)) );
		break;
		case VJ_PLAYBACK_MODE_TAG:
			tag = vj_tag_get( osc_info->uc->sample_id );
			if(tag == NULL)
				return 1;
			err = lo_send( t,
				 cmd,
				 "iiiiiiiiiiiiiiiii",
				 osc_info->uc->playback_mode,
				 osc_info->real_fps,
				 (int) osc_info->settings->current_frame_num,
				 osc_info->uc->sample_id,
				 tag->effect_toggle,
				 0,
				 tag->n_frames,
				 1,1,1,0,0,
				 vj_tag_size(),
				 (int) ( 100.0f/osc_info->settings->spvf ),
				 osc_info->settings->cycle_count[0],
				 osc_info->settings->cycle_count[1],
				 vj_macro_get_status(vj_tag_get_macro(osc_info->uc->sample_id)));
		break;
		case VJ_PLAYBACK_MODE_PLAIN:
			err = lo_send( t,
				 cmd,
				 "iiiiiiiiiiiiiiiii",
				 osc_info->uc->playback_mode,
				 osc_info->real_fps,
				 (int) osc_info->settings->current_frame_num,
				 0,
				 0,
				 (int) osc_info->settings->min_frame_num,
				 (int) osc_info->settings->max_frame_num,
				 atomic_load_int(&osc_info->settings->current_playback_speed),
				 0,0,0,0,
				 (sample_size() + vj_tag_size()),
				 (int) ( 100.0f / osc_info->settings->spvf ),
				 osc_info->settings->cycle_count[0],
				 osc_info->settings->cycle_count[1],
				 0
				 );
		break;
	}

	return (err == -1) ? 0 : 1;
}

static void osc_iterate_clients(void)
{
	int i;

	if(osc_clients == NULL || osc_info == NULL)
		return;

	for(i = 0; i < VJ_OSC_MAX_SENDERS; i++) {
		vevo_port_t *port = osc_clients[i];
		lo_address clnt = NULL;
		size_t len;
		char *cmd;

		if(port == NULL)
			continue;
		if(vevo_property_get(port, "lo", 0, &clnt) != VEVO_NO_ERROR || clnt == NULL)
			continue;

		len = vevo_property_element_size(port, "cmd", 0);
		if(len <= 0)
			continue;
		cmd = (char*) vj_calloc(len + 1);
		if(!cmd)
			continue;
		if(vevo_property_get(port, "cmd", 0, &cmd) == VEVO_NO_ERROR) {
			if(osc_client_status_send(clnt, cmd) == 0) {
				if(osc_client_errors[i]++ == 0)
					veejay_msg(VEEJAY_MSG_WARNING, "Failed to send OSC %s: %s", cmd, lo_address_errstr(clnt));
			}
			else
				osc_client_errors[i] = 0;
		}
		free(cmd);
	}
}

static void osc_free_clients(void)
{
	int i;
	if(osc_clients == NULL)
		return;
	for(i = 0; i < VJ_OSC_MAX_SENDERS; i++) {
		lo_address clnt = NULL;
		if(osc_clients[i] == NULL)
			continue;
		if(vevo_property_get(osc_clients[i], "lo", 0, &clnt) == VEVO_NO_ERROR && clnt)
			lo_address_free(clnt);
		vpf(osc_clients[i]);
		osc_clients[i] = NULL;
	}
	free(osc_clients);
	osc_clients = NULL;
}
#endif

/* ----------------------------------------------------------------------
 * OSC method callback
 * ---------------------------------------------------------------------- */

static void osc_method(void *context, int arglen, const void *vargs, OSCTimeTag when, NetworkReturnAddressPtr ra)
{
	const osc_method_ctx *m = (const osc_method_ctx*) context;
	osc_val vals[VJ_OSC_MAX_VALUES];
	int n = 0;

	(void) when;
	osc_matched++;

	if(m == NULL || osc_info == NULL)
		return;

	if(!vj_osc_decode_args(arglen, vargs, vals, VJ_OSC_MAX_VALUES, &n)) {
		if(m->kind == OSC_METHOD_VIMS || m->kind == OSC_METHOD_BUNDLE)
			veejay_msg(VEEJAY_MSG_ERROR, "OSC /vims/%03d: malformed arguments, message ignored", m->id);
		else
			veejay_msg(VEEJAY_MSG_ERROR, "OSC: malformed arguments, message ignored");
		return;
	}

	switch(m->kind) {
		case OSC_METHOD_VIMS:
			vj_osc_fire_vims(m->id, vals, n);
			break;
		case OSC_METHOD_BUNDLE:
			vj_osc_fire_bundle(m->id, vals, n);
			break;
		case OSC_METHOD_RAW:
			vj_osc_fire_raw(vals, n);
			break;
		case OSC_METHOD_LIST:
			vj_osc_send_list(ra, vals, n);
			break;
		case OSC_METHOD_HELP:
			vj_osc_send_help(ra, vals, n);
			break;
#ifdef HAVE_LIBLO
		case OSC_METHOD_SENDER:
			osc_add_client(vals, n);
			break;
#endif
		default:
			break;
	}
}

/* ----------------------------------------------------------------------
 * address space
 * ---------------------------------------------------------------------- */

/* memory allocation functions of libOMC_dirty (OSC) */

void *_vj_osc_time_malloc(int num_bytes) {
	return vj_malloc( num_bytes );
}

void *_vj_osc_rt_malloc(int num_bytes) {
	return vj_malloc( num_bytes );
}

/* initialize the pointer to veejay_t */

void vj_osc_set_veejay_t(veejay_t *info) {
	osc_info = info;
}

static void free_token(char **arr)
{
	int i = 0;
	if(!arr)
		return;
	for(i = 0; arr[i] != NULL; i++)
		free(arr[i]);
	free(arr);
}

void vj_osc_free(void *d)
{
	vj_osc *c = (vj_osc*) d;
	int i;

	if(!c) return;

	OSCDestroyCallbackListNodes();
	OSCDestroyDataQueues(NUM_RECEIVE_BUFFERS);
	OSCDestroyAddressSpace();

	if(c->addr) {
		for ( i = 0; i < c->n_addr; i ++ ) {
			osc_tokens *ot = c->addr[i];
			if(ot == NULL)
				continue;
			if(ot->addr)
				free_token(ot->addr);
			if(ot->descr)
				free(ot->descr);
			free(ot);
		}
		free(c->addr);
	}

	if(c->methods)
		free(c->methods);
	if(c->containers) {
		for(i = 0; i < c->n_containers; i++)
			if(c->containers[i].path) free(c->containers[i].path);
		free(c->containers);
	}
	if(c->names) {
		for(i = 0; i < VJ_OSC_VIMS_MAX; i++)
			if(c->names[i]) free(c->names[i]);
		free(c->names);
	}
	if(c->rxbuf)
		free(c->rxbuf);

#ifdef HAVE_LIBLO
	osc_free_clients();
#endif

	if(osc_self == c)
		osc_self = NULL;
	free(c);
}

static char **vj_osc_tokenize_path(const char *path, int *ntokens)
{
	char **arr;
	char *copy;
	char *p;
	char *start;
	int n = 0;
	int cap = 8;

	if(ntokens)
		*ntokens = 0;
	if(!path || path[0] == '\0')
		return NULL;

	arr = (char**) vj_calloc(sizeof(char*) * cap);
	copy = strdup(path);
	if(!arr || !copy) {
		if(arr) free(arr);
		if(copy) free(copy);
		return NULL;
	}

	p = copy;
	while(*p == '/')
		p++;

	start = p;
	while(1) {
		if(*p == '/' || *p == '\0') {
			int len = (int)(p - start);
			if(len > 0) {
				if(n + 2 > cap) {
					char **tmp;
					cap *= 2;
					tmp = (char**) realloc(arr, sizeof(char*) * cap);
					if(!tmp) {
						free(copy);
						free_token(arr);
						return NULL;
					}
					memset(tmp + n, 0, sizeof(char*) * (cap - n));
					arr = tmp;
				}
				arr[n] = strndup(start, len);
				if(!arr[n]) {
					free(copy);
					free_token(arr);
					return NULL;
				}
				n++;
			}
			if(*p == '\0')
				break;
			start = p + 1;
		}
		p++;
	}

	free(copy);
	arr[n] = NULL;
	if(ntokens)
		*ntokens = n;
	return n > 0 ? arr : NULL;
}

static char *vj_osc_describe_vims_method(int id, const char *alias_path)
{
	char *name = vj_event_vevo_get_event_name(id);
	char *fmt = vj_event_vevo_get_event_format(id);
	int n_args = vj_event_vevo_get_num_args(id);
	char *descr = NULL;
	int len;

	len = snprintf(NULL, 0, "%s%s%sVIMS %03d: %s%s%s",
		alias_path ? "alias /" : "", alias_path ? alias_path : "", alias_path ? " -> " : "",
		id, name ? name : "VIMS event", n_args > 0 ? " | format: " : "", (n_args > 0 && fmt) ? fmt : "");

	if(len > 0) {
		descr = (char*) vj_calloc(sizeof(char) * (len + 1));
		if(descr)
			snprintf(descr, len + 1, "%s%s%sVIMS %03d: %s%s%s",
				alias_path ? "alias /" : "", alias_path ? alias_path : "", alias_path ? " -> " : "",
				id, name ? name : "VIMS event", n_args > 0 ? " | format: " : "", (n_args > 0 && fmt) ? fmt : "");
	}

	if(name) free(name);
	if(fmt) free(fmt);
	return descr;
}

static OSCcontainer vj_osc_find_container(vj_osc *o, const char *path)
{
	int i;
	if(!o || !path)
		return NULL;
	for(i = 0; i < o->n_containers; i++) {
		if(o->containers[i].path && strcmp(o->containers[i].path, path) == 0)
			return o->containers[i].container;
	}
	return NULL;
}

static int vj_osc_register_container(vj_osc *o, const char *path, OSCcontainer container)
{
	if(!o || !path || !container)
		return 0;
	if(o->n_containers >= o->max_containers)
		return 0;
	o->containers[o->n_containers].path = strdup(path);
	if(!o->containers[o->n_containers].path)
		return 0;
	o->containers[o->n_containers].container = container;
	o->n_containers++;
	return 1;
}

static OSCcontainer vj_osc_get_or_create_container(vj_osc *o,
									 const char *path,
									 const char *name,
									 OSCcontainer parent)
{
	OSCcontainer c = vj_osc_find_container(o, path);
	if(c)
		return c;
	if(!parent || !name)
		return NULL;
	c = OSCNewContainer(name, parent, &(o->cqinfo));
	if(!c)
		return NULL;
	if(!vj_osc_register_container(o, path, c))
		return NULL;
	return c;
}

/* takes ownership of description */
static int vj_osc_add_path_method(vj_osc *o, const char *path, int kind, int id, char *description)
{
	char **arr;
	OSCcontainer parent;
	char prefix[512];
	int ntokens = 0;
	int i;
	int slot;

	if(!o || !path || o->n_addr >= MAX_ADDR || o->n_methods >= MAX_ADDR) {
		if(description) free(description);
		return 0;
	}

	arr = vj_osc_tokenize_path(path, &ntokens);
	if(!arr || ntokens < 2) {
		free_token(arr);
		if(description) free(description);
		return 0;
	}

	prefix[0] = '\0';
	parent = o->container;
	for(i = 0; i < ntokens - 1; i++) {
		OSCcontainer c;
		if(prefix[0] == '\0')
			snprintf(prefix, sizeof(prefix), "%s", arr[i]);
		else {
			int off = (int) strlen(prefix);
			snprintf(prefix + off, sizeof(prefix) - off, "/%s", arr[i]);
		}
		c = vj_osc_get_or_create_container(o, prefix, arr[i], parent);
		if(!c) {
			free_token(arr);
			if(description) free(description);
			return 0;
		}
		parent = c;
	}

	slot = o->n_methods;
	o->methods[slot].kind = kind;
	o->methods[slot].id = id;

	OSCInitMethodQueryResponseInfo(&(o->ris));
	o->ris.description = description ? description : strdup("OSC method");
	if(OSCNewMethod(arr[ntokens - 1], parent, osc_method, &(o->methods[slot]), &(o->ris)) == 0) {
		free_token(arr);
		free(o->ris.description);
		return 0;
	}
	o->n_methods++;

	o->addr[o->n_addr] = (osc_tokens*) vj_calloc(sizeof(osc_tokens));
	if(!o->addr[o->n_addr]) {
		/* the method is registered and keeps pointers into arr */
		return 1;
	}
	o->addr[o->n_addr]->n_addr = ntokens;
	o->addr[o->n_addr]->addr = arr;
	o->addr[o->n_addr]->descr = o->ris.description;
	o->n_addr++;
	return 1;
}

/* VIMS_FX_TRANSPORT -> fx.transport */
static char *vj_osc_symbol_to_name(const char *sym)
{
	char *name;
	int i;

	if(strncmp(sym, "VIMS_", 5) == 0)
		sym += 5;
	name = strdup(sym);
	if(!name)
		return NULL;
	for(i = 0; name[i]; i++) {
		if(name[i] == '_')
			name[i] = '.';
		else
			name[i] = (char) tolower((unsigned char) name[i]);
	}
	return name;
}

static char *vj_osc_describe_utility(const char *text)
{
	return strdup(text);
}

int 	vj_osc_build_cont(vj_osc *o)
{
	char path[160];
	int id;
	int added_vims = 0;
	int added_names = 0;
	int added_bundles = 0;
	int added_aliases = 0;
	int skipped_replies = 0;
	int unnamed = 0;
	int i;

	o->addr = (osc_tokens**) vj_calloc(sizeof(osc_tokens*) * MAX_ADDR);
	o->methods = (osc_method_ctx*) vj_calloc(sizeof(osc_method_ctx) * MAX_ADDR);
	o->containers = (osc_container_ref*) vj_calloc(sizeof(osc_container_ref) * MAX_OSC_CONTAINERS);
	o->names = (char**) vj_calloc(sizeof(char*) * VJ_OSC_VIMS_MAX);
	o->n_addr = 0;
	o->n_methods = 0;
	o->n_containers = 0;
	o->max_containers = MAX_OSC_CONTAINERS;

	if(!o->addr || !o->methods || !o->containers || !o->names)
		return 0;

	/* canonical names, from the VIMS symbols */
	for(i = 0; vj_osc_symbols[i].sym != NULL; i++) {
		id = vj_osc_symbols[i].id;
		if(id <= 0 || id >= VJ_OSC_VIMS_MAX || !vj_osc_event_exposed(id) || o->names[id] != NULL)
			continue;
		o->names[id] = vj_osc_symbol_to_name(vj_osc_symbols[i].sym);
	}

	/* /vims/NNN */
	for(id = 1; id < VJ_OSC_VIMS_MAX; id++) {
		if(vj_osc_event_exposed(id)) {
			snprintf(path, sizeof(path), "vims/%03d", id);
			if(vj_osc_add_path_method(o, path, OSC_METHOD_VIMS, id, vj_osc_describe_vims_method(id, NULL)))
				added_vims++;
			if(o->names[id] == NULL)
				unnamed++;
		}
		else if(vj_osc_is_bundle_slot(id)) {
			char *d;
			snprintf(path, sizeof(path), "vims/%03d", id);
			d = (char*) vj_calloc(48);
			if(d)
				snprintf(d, 48, "VIMS %03d: execute bundle %d", id, id);
			if(vj_osc_add_path_method(o, path, OSC_METHOD_BUNDLE, id, d))
				added_bundles++;
		}
		else if(vj_event_exists(id)) {
			skipped_replies++;
		}
	}

	/* /vims/<name> */
	for(id = 1; id < VJ_OSC_VIMS_MAX; id++) {
		if(o->names[id] == NULL)
			continue;
		snprintf(path, sizeof(path), "vims/%s", o->names[id]);
		if(vj_osc_add_path_method(o, path, OSC_METHOD_VIMS, id, vj_osc_describe_vims_method(id, path)))
			added_names++;
	}

	/* descriptive aliases */
	for(i = 0; osc_alias_layouts[i].name != NULL; i++) {
		if(!vj_osc_event_exposed(osc_alias_layouts[i].vims_id))
			continue;
		if(vj_osc_add_path_method(o, osc_alias_layouts[i].name, OSC_METHOD_VIMS, osc_alias_layouts[i].vims_id,
			vj_osc_describe_vims_method(osc_alias_layouts[i].vims_id, osc_alias_layouts[i].name)))
			added_aliases++;
	}

	/* utilities */
	vj_osc_add_path_method(o, "osc/list", OSC_METHOD_LIST, 0,
		vj_osc_describe_utility("Reply with every OSC address (arguments: [port] [host])"));
	vj_osc_add_path_method(o, "osc/help", OSC_METHOD_HELP, 0,
		vj_osc_describe_utility("Reply with the arguments of an event (arguments: selector|name|address [port] [host])"));
	vj_osc_add_path_method(o, "osc/vims", OSC_METHOD_RAW, 0,
		vj_osc_describe_utility("Execute a VIMS text message (argument: \"NNN:args;\")"));
#ifdef HAVE_LIBLO
	vj_osc_add_path_method(o, "osc/sender", OSC_METHOD_SENDER, 0,
		vj_osc_describe_utility("Setup an OSC status sender (arguments: host, port)"));
#endif

	veejay_msg(VEEJAY_MSG_INFO,
			   "OSC exposes %d VIMS events as /vims/NNN and %d as /vims/<name>, %d bundle slots and %d aliases (%d query selectors are TCP only)",
			   added_vims, added_names, added_bundles, added_aliases, skipped_replies);
	if(unnamed > 0) {
		veejay_msg(VEEJAY_MSG_DEBUG, "OSC: %d events have no /vims/<name> address", unnamed);
	}
	return added_vims > 0;
}

/* initialization, setup a UDP socket and invoke OSC magic */
void* vj_osc_allocate(int port_id) {
	char tmp[200];

	vj_osc *o = (vj_osc*)vj_calloc(sizeof(vj_osc));
	if(!o)
		return NULL;
#ifdef HAVE_LIBLO
	if(osc_clients == NULL) {
		osc_clients = (vevo_port_t**) vj_calloc(sizeof(vevo_port_t*) * VJ_OSC_MAX_SENDERS);
		memset(osc_client_errors, 0, sizeof(osc_client_errors));
	}
#endif
	o->rxbuf = (unsigned char*) vj_malloc(VJ_OSC_MAX_DATAGRAM);
	if(!o->rxbuf) {
		free(o);
		return NULL;
	}

	o->rt.InitTimeMemoryAllocator = _vj_osc_time_malloc;
	o->rt.RealTimeMemoryAllocator = _vj_osc_rt_malloc;
	o->rt.receiveBufferSize = VJ_OSC_MAX_MESSAGE;
	o->rt.numReceiveBuffers = NUM_RECEIVE_BUFFERS;
	o->rt.numQueuedObjects = 100;
	o->rt.numCallbackListNodes = MAX_ADDR + 32;
	o->t.initNumContainers = MAX_OSC_CONTAINERS;
	o->t.initNumMethods = MAX_ADDR + 32;
	o->t.InitTimeMemoryAllocator = _vj_osc_time_malloc;
	o->t.RealTimeMemoryAllocator = _vj_osc_rt_malloc;

	if(OSCInitReceive( &(o->rt))==FALSE) {
		veejay_msg(VEEJAY_MSG_ERROR, "Cannot initialize OSC receiver");
		free(o->rxbuf);
		free(o);
		return NULL;
	}
	o->packet = OSCAllocPacketBuffer();
	if(!o->packet) {
		veejay_msg(VEEJAY_MSG_ERROR, "Cannot allocate OSC packet buffer");
		free(o->rxbuf);
		free(o);
		return NULL;
	}

	if(NetworkStartUDPServer( o->packet, port_id) != TRUE) {
		veejay_msg(VEEJAY_MSG_WARNING, "Cannot start OSC/UDP server at port %d", port_id);
	}

	if( IsMultiCast( tmp ) )
	{
		veejay_msg(VEEJAY_MSG_INFO, "Multicast address %s, port %d",
			tmp, port_id );
	}

	/* Top level container / */
	o->container = OSCInitAddressSpace(&(o->t));

	OSCInitContainerQueryResponseInfo( &(o->cqinfo) );
	o->cqinfo.comment = "Video commands";

	osc_self = o;

	if( !vj_osc_build_cont( o ))
		return NULL;

	return (void*) o;
}


void vj_osc_dump(void)
{
	OSCPrintWholeAddressSpace();
	fflush(stdout);

	veejay_msg(VEEJAY_MSG_INFO, "OSC arguments are mapped to VIMS arguments in order:");
	veejay_msg(VEEJAY_MSG_INFO, "  i, h, T, F         integer (T=1, F=0)");
	veejay_msg(VEEJAY_MSG_INFO, "  f, d               rounded to the nearest integer");
	veejay_msg(VEEJAY_MSG_INFO, "  s, S, c            string, or an integer when the VIMS argument is %%d");
	veejay_msg(VEEJAY_MSG_INFO, "  N, I               use the default value of that argument");
	veejay_msg(VEEJAY_MSG_INFO, "  omitted arguments use their default unless the event requires all arguments");
	veejay_msg(VEEJAY_MSG_INFO, "  events without arguments ignore a trigger value of 0 or false");
#ifdef HAVE_LIBLO
	veejay_msg(VEEJAY_MSG_INFO, "The OSC command /osc/sender <hostname> <port> will setup an OSC client");
	veejay_msg(VEEJAY_MSG_INFO, "which periodically sends veejay's status information. Format below:");

	veejay_msg(VEEJAY_MSG_INFO,
			"/status ( [playback mode], [real fps], [frame num], [sample_id], [fx on/off], [first frame],");
	veejay_msg(VEEJAY_MSG_INFO,
			"          [last_frame],[speed],[slow],[looptype],[in point],[out point],[num samples],");
	veejay_msg(VEEJAY_MSG_INFO,
			"	      [second per video frame],[cycle count low],[cycle count high],[macro status]) ");
	veejay_msg(VEEJAY_MSG_INFO,"\n");
#endif

}

/* dump the OSC address space to screen */
int vj_osc_setup_addr_space(void *d) {
	char addr[255];
	vj_osc *o = (vj_osc*) d;

	if(OSCGetAddressString( addr, 255, o->container ) == FALSE) {
		veejay_msg(VEEJAY_MSG_ERROR, "Cannot get address space of OSC");
		return -1;
	}

	return 0;
}

/* ----------------------------------------------------------------------
 * receiving
 * ---------------------------------------------------------------------- */

static void vj_osc_handle_element(vj_osc *o, const unsigned char *buf, int len, int depth)
{
	int alen;

	if(len <= 0 || (len % 4) != 0) {
		veejay_msg(VEEJAY_MSG_ERROR, "OSC: packet size %d is not a multiple of 4, ignored", len);
		return;
	}

	if(len >= 8 && memcmp(buf, "#bundle", 8) == 0) {
		int off = 16;

		if(depth >= VJ_OSC_MAX_BUNDLE_DEPTH) {
			veejay_msg(VEEJAY_MSG_ERROR, "OSC: bundles nested too deep, ignored");
			return;
		}
		if(len < 16) {
			veejay_msg(VEEJAY_MSG_ERROR, "OSC: bundle without time tag, ignored");
			return;
		}

		/* bundle elements are executed immediately, in order */
		while(off + 4 <= len) {
			uint32_t size = vj_osc_be32(buf + off);
			off += 4;
			if(size == 0 || (size % 4) != 0 || size > (uint32_t) (len - off)) {
				veejay_msg(VEEJAY_MSG_ERROR, "OSC: bundle element with invalid size %u, rest of bundle ignored", size);
				return;
			}
			vj_osc_handle_element(o, buf + off, (int) size, depth + 1);
			off += (int) size;
		}
		return;
	}

	if(buf[0] != '/') {
		veejay_msg(VEEJAY_MSG_ERROR, "OSC: message address does not start with '/', ignored");
		return;
	}

	alen = vj_osc_strnlen0((const char*) buf, len);
	if(alen >= len) {
		veejay_msg(VEEJAY_MSG_ERROR, "OSC: message address is not terminated, ignored");
		return;
	}

	if(len > VJ_OSC_MAX_MESSAGE) {
		veejay_msg(VEEJAY_MSG_ERROR, "OSC: message %.64s is larger than %d bytes, ignored",
			(const char*) buf, VJ_OSC_MAX_MESSAGE);
		return;
	}

	memcpy(OSCPacketBufferGetBuffer(o->packet), buf, len);
	*(OSCPacketBufferGetSize(o->packet)) = len;

	osc_matched = 0;
	OSCAcceptPacket(o->packet);

	if(osc_matched == 0) {
		veejay_msg(VEEJAY_MSG_WARNING, "OSC: no method for address %.128s (send /osc/list or /osc/help)",
			(const char*) buf);
	}
}

/* get packets */
int vj_osc_get_packet(void *d) {
	vj_osc *o = (vj_osc*) d;
	int n = 0;

	if(o == NULL || o->packet == NULL)
		return 0;

#ifdef HAVE_LIBLO
	osc_iterate_clients();
#endif

	while(n < VJ_OSC_MAX_PACKETS_PER_CYCLE && NetworkPacketWaiting(o->packet) == TRUE) {
		NetworkReturnAddressPtr ra = OSCPacketBufferGetClientAddr(o->packet);
		socklen_t clilen = sizeof(ra->cl_addr);
		ssize_t r;

		r = recvfrom(ra->sockfd, o->rxbuf, VJ_OSC_MAX_DATAGRAM, 0,
			     (struct sockaddr*) &(ra->cl_addr), &clilen);
		if(r < 0) {
			if(errno == EINTR)
				continue;
			break;
		}
		ra->clilen = (unsigned int) clilen;
		n++;

		if(r == 0)
			continue;
		vj_osc_handle_element(o, o->rxbuf, (int) r, 0);
	}

	return n;
}
