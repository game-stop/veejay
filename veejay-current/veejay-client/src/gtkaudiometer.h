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
#ifndef GVR_AUDIO_METER_H
#define GVR_AUDIO_METER_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/*
 * Output level meter.
 *
 * A horizontal peak meter on a dBFS scale with a peak-hold marker, a clip
 * latch and an xrun counter.  The bar rises at once and falls back
 * smoothly; the hold marker stays for a moment before it falls.  The clip
 * latch lights when the clip counter grows or a full-scale peak arrives and
 * stays lit until the meter is clicked; a click also restarts the xrun
 * count shown next to it.
 *
 * The meter holds no connection; the caller pushes engine values at status
 * rate.
 */

#define GVR_TYPE_AUDIO_METER            (gvr_audio_meter_get_type())
#define GVR_AUDIO_METER(obj)            (G_TYPE_CHECK_INSTANCE_CAST((obj), GVR_TYPE_AUDIO_METER, GvrAudioMeter))
#define GVR_IS_AUDIO_METER(obj)         (G_TYPE_CHECK_INSTANCE_TYPE((obj), GVR_TYPE_AUDIO_METER))

typedef struct _GvrAudioMeter GvrAudioMeter;
typedef struct _GvrAudioMeterClass GvrAudioMeterClass;

GType      gvr_audio_meter_get_type(void);
GtkWidget *gvr_audio_meter_new(void);

/* peak of the final mix since the previous update, 0..1000 (full scale) */
void gvr_audio_meter_set_peak(GvrAudioMeter *meter, gint permille);
/* cumulative engine counters: periods with clipping, xruns/underruns */
void gvr_audio_meter_set_counters(GvrAudioMeter *meter, guint clips, guint xruns);
/* no engine connected: dim the meter and drop the level */
void gvr_audio_meter_set_idle(GvrAudioMeter *meter);
/* clear the clip latch and restart the xrun count, as a click does */
void gvr_audio_meter_reset(GvrAudioMeter *meter);

G_END_DECLS

#endif
