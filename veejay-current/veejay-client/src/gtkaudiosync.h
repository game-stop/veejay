/* gveejay - Linux VeeJay - GVeejay GTK+-2/Glade User Interface
 *           (C) 2002-2026 Niels Elburg <nwelburg@gmail.com>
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
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307 USA.
 */
#ifndef GVR_AUDIO_SYNC_H
#define GVR_AUDIO_SYNC_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/*
 * WAV sync view for the playing sample.
 *
 * The horizontal axis is the sample's video timeline in frames.  From top to
 * bottom it shows a ruler (timecode, beat grid, beat hits), the waveform of
 * the sample's own audio, and the waveform of the WAV profile placed by the
 * anchor pair: the WAV time wav_anchor_ms is heard at video frame
 * video_anchor, the switch frame, and the WAV runs on at the sample frame
 * rate from there.  Before the switch frame the sample's own audio plays, so
 * that part of the WAV is drawn faded, and after the switch the original
 * audio is drawn faded.
 *
 * Overlays: the sample loop region, the video playhead, the playhead of the
 * WAV that is audible now, the FX transport cursor and a readout with the
 * anchor pair, the A/V drift and the stored Track Align lock.
 *
 * Interaction: drag the WAV waveform to slide it against the video, drag the
 * switch handle to move the switch frame (Shift keeps the WAV time at the
 * handle), double click the WAV to align the point under the pointer with
 * the video playhead, click or drag the ruler to seek, scroll to zoom,
 * Shift+scroll or middle drag to pan, double click the ruler to fit.  Keys:
 * Left/Right nudge the WAV by 10 ms, with Shift by one frame; Home fits;
 * plus and minus zoom.
 *
 * The widget holds no connection.  The owner pushes engine state with
 * gvr_audio_sync_set_state(), which never emits signals, answers
 * "peaks-requested" with gvr_audio_sync_set_peaks(), and sends commands on
 * the other signals.
 */

#define GVR_AUDIO_SYNC_LANE_ORIGINAL 0  /* sample audio, units: frames */
#define GVR_AUDIO_SYNC_LANE_WAV      1  /* WAV profile, units: milliseconds */
#define GVR_AUDIO_SYNC_LANES         2

#define GVR_AUDIO_SYNC_HIT_KICK  0
#define GVR_AUDIO_SYNC_HIT_SNARE 1
#define GVR_AUDIO_SYNC_HIT_HAT   2

/* what a lane shows while it has no waveform */
#define GVR_AUDIO_SYNC_PEAKS_NONE        0
#define GVR_AUDIO_SYNC_PEAKS_LOADING     1
#define GVR_AUDIO_SYNC_PEAKS_UNAVAILABLE 2

typedef struct {
    gint     sample_id;          /* playing sample, 0 = none */
    gint     range_start;        /* first frame of the sample */
    gint     range_end;          /* last frame of the sample */
    gdouble  fps;
    gint     sample_pos;         /* video playhead, absolute frame */
    gint     marker_in;          /* loop sub-range, -1 = none */
    gint     marker_out;

    gboolean wav_route;          /* the sample routes a WAV profile */
    gint     profile;            /* WAV profile slot 1..4, 0 = none */
    gint     mode;               /* SAMPLE_AUDIO_SYNC_* mode */
    gint     video_anchor;       /* switch frame, absolute */
    gint     wav_anchor_ms;      /* WAV time heard at the switch frame */
    gint     wav_length_ms;      /* 0 = unknown */
    gboolean wav_loop;

    gint     wav_pos_ms;         /* audible WAV position, -1 = none */
    gint     wav_drift_ms;       /* actual minus expected WAV position */
    gint     lock_delta_frames;  /* stored Track Align lock */
    gint     lock_confidence;    /* 0..100 */

    gint     fx_cursor;          /* FX transport cursor, -1 hides it */
    gboolean fx_free;            /* FX cursor runs apart from the sample */

    gint     bpm_x10;            /* 0 = no beat grid */
    gint     phase_pct;          /* beat phase at sample_pos, 0..99;
                                  * -1 = tempo without phase: the grid
                                  * starts at the last kick */
    gboolean grid_locked;
} GvrAudioSyncState;

#define GVR_TYPE_AUDIO_SYNC            (gvr_audio_sync_get_type())
#define GVR_AUDIO_SYNC(obj)            (G_TYPE_CHECK_INSTANCE_CAST((obj), GVR_TYPE_AUDIO_SYNC, GvrAudioSync))
#define GVR_IS_AUDIO_SYNC(obj)         (G_TYPE_CHECK_INSTANCE_TYPE((obj), GVR_TYPE_AUDIO_SYNC))

typedef struct _GvrAudioSync GvrAudioSync;
typedef struct _GvrAudioSyncClass GvrAudioSyncClass;

GType      gvr_audio_sync_get_type(void);
GtkWidget *gvr_audio_sync_new(void);

/* reflect the engine state; emits nothing */
void gvr_audio_sync_set_state(GvrAudioSync *as, const GvrAudioSyncState *state);
/* no sample playing */
void gvr_audio_sync_set_idle(GvrAudioSync *as);

/* name and health of the WAV profile shown in the WAV lane */
void gvr_audio_sync_set_slot_info(GvrAudioSync *as, const gchar *title, gboolean playable);

/*
 * Waveform data for a lane: n buckets, each a (min, max) pair of signed
 * 8-bit values (peaks[2*i], peaks[2*i+1]), spread evenly over from..to in
 * lane units (frames for the original lane, milliseconds for the WAV lane).
 * A different generation drops what the lane held before.
 */
void gvr_audio_sync_set_peaks(GvrAudioSync *as, gint lane, guint generation,
                              const gint8 *peaks, guint n, gint from, gint to);
/* forget the waveform of a lane; it is requested again when needed */
void gvr_audio_sync_clear_peaks(GvrAudioSync *as, gint lane);
/* GVR_AUDIO_SYNC_PEAKS_*: shown while a lane has no waveform */
void gvr_audio_sync_set_peaks_status(GvrAudioSync *as, gint lane, gint status);
/* finest resolution the peaks source has for a lane, in buckets per lane
 * unit; nothing finer is requested (defaults: 8 per frame, 0.2 per ms) */
void gvr_audio_sync_set_lane_resolution(GvrAudioSync *as, gint lane, gdouble buckets_per_unit);

/* a beat detector hit at a video frame; kind is GVR_AUDIO_SYNC_HIT_*,
 * strength 0..100 */
void gvr_audio_sync_add_hit(GvrAudioSync *as, gint frame, gint kind, gint strength);

/*
 * Signals:
 *
 * "anchor-changed"
 *   void cb(GtkWidget *w, gint video_anchor, gint wav_anchor_ms, gboolean final, gpointer data)
 *   final is FALSE while a drag or a run of nudges is in progress; send the
 *   anchor pair to the engine only when it is TRUE.
 *
 * "seek-requested"
 *   void cb(GtkWidget *w, gint frame, gpointer data)          absolute frame
 *
 * "peaks-requested"
 *   void cb(GtkWidget *w, gint lane, gint from, gint to, gint buckets, gpointer data)
 *   from/to in lane units; answer with gvr_audio_sync_set_peaks()
 *
 * "apply-lock-requested"
 *   void cb(GtkWidget *w, gpointer data)
 */

G_END_DECLS

#endif
