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
#ifndef GVR_FX_TRANSPORT_H
#define GVR_FX_TRANSPORT_H

#include <gtk/gtk.h>

G_BEGIN_DECLS

/*
 * FX timeline transport strip.
 *
 * A row of transport controls (mode, loop type, direction, speed, frame
 * repeat, random step, beat nudge, elastic spring, reset) above a timeline bar that shows the
 * FX loop region, the sample playhead and the FX playhead.  On the bar, a
 * click or drag seeks the FX cursor, the loop edges can be dragged, and a
 * double click resets the loop to the sample range.
 *
 * Property numbers match the server's FX transport properties.
 */

#define GVR_FX_TRANSPORT_PROP_MODE       0
#define GVR_FX_TRANSPORT_PROP_LOOPTYPE   1
#define GVR_FX_TRANSPORT_PROP_SPEED      2
#define GVR_FX_TRANSPORT_PROP_DIRECTION  3
#define GVR_FX_TRANSPORT_PROP_REPEAT     4
#define GVR_FX_TRANSPORT_PROP_LOOP_IN    5
#define GVR_FX_TRANSPORT_PROP_LOOP_OUT   6
#define GVR_FX_TRANSPORT_PROP_STEP       7
#define GVR_FX_TRANSPORT_PROP_NUDGE      8
#define GVR_FX_TRANSPORT_PROP_CURSOR     9
#define GVR_FX_TRANSPORT_PROP_RESET     10
#define GVR_FX_TRANSPORT_PROP_STIFFNESS 11
#define GVR_FX_TRANSPORT_PROP_DAMPING   12
#define GVR_FX_TRANSPORT_PROP_LAG       13

#define GVR_FX_TRANSPORT_MODE_LOCKED      0
#define GVR_FX_TRANSPORT_MODE_FREE_RUN    1
#define GVR_FX_TRANSPORT_MODE_PING_PONG   2
#define GVR_FX_TRANSPORT_MODE_RANDOM_STEP 3
#define GVR_FX_TRANSPORT_MODE_DRIFT       4
#define GVR_FX_TRANSPORT_MODE_BEAT_NUDGED 5
#define GVR_FX_TRANSPORT_MODE_ELASTIC     6
#define GVR_FX_TRANSPORT_MODES            7

typedef struct {
    gint mode;
    gint cursor;
    gint looptype;
    gint speed;
    gint direction;
    gint repeat;
    gint loop_in;
    gint loop_out;
    gint step;
    gint nudge;
    gint stiffness;
    gint damping;
    gint lag;
    gint range_start;  /* first frame of the sample or stream */
    gint range_end;    /* last frame of the sample or stream */
    gint sample_pos;   /* sample transport position */
} GvrFxTransportState;

#define GVR_TYPE_FX_TRANSPORT            (gvr_fx_transport_get_type())
#define GVR_FX_TRANSPORT(obj)            (G_TYPE_CHECK_INSTANCE_CAST((obj), GVR_TYPE_FX_TRANSPORT, GvrFxTransport))
#define GVR_IS_FX_TRANSPORT(obj)         (G_TYPE_CHECK_INSTANCE_TYPE((obj), GVR_TYPE_FX_TRANSPORT))

typedef struct _GvrFxTransport GvrFxTransport;
typedef struct _GvrFxTransportClass GvrFxTransportClass;

GType      gvr_fx_transport_get_type(void);
GtkWidget *gvr_fx_transport_new(void);

/* reflect the engine state; does not emit "property-changed" */
void gvr_fx_transport_set_state(GtkWidget *widget, const GvrFxTransportState *state);
/* no sample or stream playing */
void gvr_fx_transport_set_idle(GtkWidget *widget);

const char *gvr_fx_transport_mode_name(gint mode);

/*
 * Signal:
 *
 * "property-changed"
 *   void callback(GtkWidget *widget, gint property, gint value, gpointer user_data)
 */

G_END_DECLS

#endif
