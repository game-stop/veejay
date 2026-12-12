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
#include <config.h>
#include <math.h>
#include <string.h>
#include <gtk/gtk.h>
#include "gtkfxtransport.h"

#define FXT_BAR_HEIGHT   26
#define FXT_BAR_MARGIN    7
#define FXT_HANDLE_GRAB   6
/* status that left the engine before a change arrived still carries the old
 * value; a control keeps what the user set for this long */
#define FXT_HOLD_USEC     500000
#define FXT_PROPS         16

/* colours shared with the animation curve playheads */
#define FXT_FX_R 0.000
#define FXT_FX_G 0.820
#define FXT_FX_B 0.900
#define FXT_SAMPLE_R 1.000
#define FXT_SAMPLE_G 0.517
#define FXT_SAMPLE_B 0.000

enum {
    FXT_DRAG_NONE = 0,
    FXT_DRAG_SEEK,
    FXT_DRAG_LOOP_IN,
    FXT_DRAG_LOOP_OUT
};

enum {
    SIGNAL_PROPERTY_CHANGED,
    SIGNAL_LAST
};

struct _GvrFxTransport {
    GtkBox parent;

    GtkWidget *mode_combo;
    GtkWidget *loop_combo;
    GtkWidget *dir_button;
    GtkWidget *speed_spin;
    GtkWidget *repeat_spin;
    GtkWidget *step_spin;
    GtkWidget *nudge_spin;
    GtkWidget *stiffness_spin;
    GtkWidget *damping_spin;
    GtkWidget *lag_spin;
    GtkWidget *reset_button;
    GtkWidget *bar;

    GtkWidget *speed_box;
    GtkWidget *repeat_box;
    GtkWidget *step_box;
    GtkWidget *nudge_box;
    GtkWidget *elastic_box;

    GvrFxTransportState st;
    gboolean valid;
    gboolean updating;
    gint64 hold_until[FXT_PROPS];

    gint drag;
    gint drag_frame;
    gint last_seek;
};

struct _GvrFxTransportClass {
    GtkBoxClass parent_class;
};

static guint fxt_signals[SIGNAL_LAST] = { 0 };

G_DEFINE_TYPE(GvrFxTransport, gvr_fx_transport, GTK_TYPE_BOX)

static const char *fxt_mode_names[GVR_FX_TRANSPORT_MODES] = {
    "Locked", "Free Run", "Ping Pong", "Random Step", "Drift", "Beat Nudged", "Elastic"
};

static const char *fxt_mode_tips[GVR_FX_TRANSPORT_MODES] = {
    "The FX timeline follows the sample position",
    "The FX cursor runs on its own speed and direction",
    "The FX cursor reverses direction at every sample loop edge",
    "The FX cursor jumps to a random frame at every sample loop edge, or every N frames",
    "The FX cursor advances with the sample speed multiplied by the FX speed",
    "The FX cursor follows the sample; kick, snare and bass push it forward",
    "The FX cursor is pulled toward the sample position like a damped spring; beats kick it"
};

static const char *fxt_loop_names[3] = { "Once", "Loop", "Bounce" };

const char *gvr_fx_transport_mode_name(gint mode)
{
    if(mode < 0 || mode >= GVR_FX_TRANSPORT_MODES)
        return "?";
    return fxt_mode_names[mode];
}

static void fxt_emit(GvrFxTransport *fxt, gint prop, gint value)
{
    if(fxt->updating || !fxt->valid)
        return;
    if(prop >= 0 && prop < FXT_PROPS)
        fxt->hold_until[prop] = g_get_monotonic_time() + FXT_HOLD_USEC;
    g_signal_emit(fxt, fxt_signals[SIGNAL_PROPERTY_CHANGED], 0, prop, value);
}

static void fxt_loop_bounds(const GvrFxTransport *fxt, gint *lo, gint *hi)
{
    gint a = fxt->st.loop_in;
    gint b = fxt->st.loop_out;

    if(fxt->drag == FXT_DRAG_LOOP_IN)
        a = fxt->drag_frame;
    else if(fxt->drag == FXT_DRAG_LOOP_OUT)
        b = fxt->drag_frame;

    if(a < fxt->st.range_start) a = fxt->st.range_start;
    if(b > fxt->st.range_end) b = fxt->st.range_end;
    if(b < a) b = a;

    *lo = a;
    *hi = b;
}

static gdouble fxt_frame_to_x(const GvrFxTransport *fxt, gint width, gdouble frame)
{
    const gdouble span = (gdouble) MAX(1, fxt->st.range_end - fxt->st.range_start);
    const gdouble usable = (gdouble) MAX(1, width - 2 * FXT_BAR_MARGIN);
    return FXT_BAR_MARGIN + ((frame - fxt->st.range_start) / span) * usable;
}

static gint fxt_x_to_frame(const GvrFxTransport *fxt, gint width, gdouble x)
{
    const gdouble span = (gdouble) MAX(1, fxt->st.range_end - fxt->st.range_start);
    const gdouble usable = (gdouble) MAX(1, width - 2 * FXT_BAR_MARGIN);
    gdouble f = fxt->st.range_start + ((x - FXT_BAR_MARGIN) / usable) * span;
    gint frame = (gint) lround(f);

    if(frame < fxt->st.range_start) frame = fxt->st.range_start;
    if(frame > fxt->st.range_end) frame = fxt->st.range_end;
    return frame;
}

static gboolean fxt_bar_draw(GtkWidget *bar, cairo_t *cr, gpointer data)
{
    GvrFxTransport *fxt = GVR_FX_TRANSPORT(data);
    const gint width = gtk_widget_get_allocated_width(bar);
    const gint height = gtk_widget_get_allocated_height(bar);
    gint lo, hi;
    gdouble xlo, xhi, xs, xf;
    char text[96];

    /* track */
    cairo_set_source_rgba(cr, 0.10, 0.10, 0.11, 0.95);
    cairo_rectangle(cr, FXT_BAR_MARGIN - 3, 2, width - 2 * (FXT_BAR_MARGIN - 3), height - 4);
    cairo_fill(cr);

    if(!fxt->valid) {
        cairo_set_source_rgba(cr, 0.55, 0.55, 0.55, 0.8);
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 10.0);
        cairo_move_to(cr, FXT_BAR_MARGIN + 4, height / 2.0 + 4);
        cairo_show_text(cr, "FX transport: no sample or stream playing");
        return FALSE;
    }

    fxt_loop_bounds(fxt, &lo, &hi);
    xlo = fxt_frame_to_x(fxt, width, lo);
    xhi = fxt_frame_to_x(fxt, width, hi);

    /* FX loop region */
    cairo_set_source_rgba(cr, FXT_FX_R, FXT_FX_G, FXT_FX_B, 0.16);
    cairo_rectangle(cr, xlo, 3, MAX(1.0, xhi - xlo), height - 6);
    cairo_fill(cr);

    /* loop edge handles */
    cairo_set_source_rgba(cr, FXT_FX_R, FXT_FX_G, FXT_FX_B, 0.85);
    cairo_rectangle(cr, xlo - 2, 3, 3, height - 6);
    cairo_rectangle(cr, xhi - 1, 3, 3, height - 6);
    cairo_fill(cr);

    /* mode and cursor text */
    g_snprintf(text, sizeof(text), "%s  FX %d  [%d - %d]",
               gvr_fx_transport_mode_name(fxt->st.mode), fxt->st.cursor, lo, hi);
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, 9.0);
    cairo_set_source_rgba(cr, 0.85, 0.85, 0.85, 0.75);
    cairo_move_to(cr, FXT_BAR_MARGIN + 4, height - 7);
    cairo_show_text(cr, text);

    /* sample playhead */
    xs = fxt_frame_to_x(fxt, width, CLAMP(fxt->st.sample_pos, fxt->st.range_start, fxt->st.range_end));
    cairo_set_source_rgba(cr, FXT_SAMPLE_R, FXT_SAMPLE_G, FXT_SAMPLE_B, 0.95);
    cairo_set_line_width(cr, 2.0);
    cairo_move_to(cr, floor(xs) + 0.5, 2);
    cairo_line_to(cr, floor(xs) + 0.5, height - 2);
    cairo_stroke(cr);

    /* FX playhead with a marker on top */
    xf = fxt_frame_to_x(fxt, width, CLAMP(fxt->st.cursor, fxt->st.range_start, fxt->st.range_end));
    cairo_set_source_rgba(cr, FXT_FX_R, FXT_FX_G, FXT_FX_B,
                          fxt->st.mode == GVR_FX_TRANSPORT_MODE_LOCKED ? 0.45 : 1.0);
    cairo_set_line_width(cr, 2.0);
    cairo_move_to(cr, floor(xf) + 0.5, 2);
    cairo_line_to(cr, floor(xf) + 0.5, height - 2);
    cairo_stroke(cr);
    cairo_move_to(cr, xf - 5, 2);
    cairo_line_to(cr, xf + 5, 2);
    cairo_line_to(cr, xf, 8);
    cairo_close_path(cr);
    cairo_fill(cr);

    return FALSE;
}

static gboolean fxt_bar_press(GtkWidget *bar, GdkEventButton *ev, gpointer data)
{
    GvrFxTransport *fxt = GVR_FX_TRANSPORT(data);
    const gint width = gtk_widget_get_allocated_width(bar);
    gint lo, hi;
    gdouble xlo, xhi;

    if(!fxt->valid || ev->button != 1)
        return FALSE;

    if(ev->type == GDK_2BUTTON_PRESS) {
        fxt->drag = FXT_DRAG_NONE;
        fxt_emit(fxt, GVR_FX_TRANSPORT_PROP_LOOP_IN, -1);
        fxt_emit(fxt, GVR_FX_TRANSPORT_PROP_LOOP_OUT, -1);
        return TRUE;
    }
    if(ev->type != GDK_BUTTON_PRESS)
        return FALSE;

    fxt_loop_bounds(fxt, &lo, &hi);
    xlo = fxt_frame_to_x(fxt, width, lo);
    xhi = fxt_frame_to_x(fxt, width, hi);

    if(fabs(ev->x - xhi) <= FXT_HANDLE_GRAB && fabs(ev->x - xhi) <= fabs(ev->x - xlo)) {
        fxt->drag = FXT_DRAG_LOOP_OUT;
        fxt->drag_frame = hi;
    }
    else if(fabs(ev->x - xlo) <= FXT_HANDLE_GRAB) {
        fxt->drag = FXT_DRAG_LOOP_IN;
        fxt->drag_frame = lo;
    }
    else {
        fxt->drag = FXT_DRAG_SEEK;
        fxt->last_seek = fxt_x_to_frame(fxt, width, ev->x);
        fxt_emit(fxt, GVR_FX_TRANSPORT_PROP_CURSOR, fxt->last_seek);
    }

    gtk_widget_queue_draw(bar);
    return TRUE;
}

static gboolean fxt_bar_motion(GtkWidget *bar, GdkEventMotion *ev, gpointer data)
{
    GvrFxTransport *fxt = GVR_FX_TRANSPORT(data);
    const gint width = gtk_widget_get_allocated_width(bar);
    gint frame;

    if(!fxt->valid || fxt->drag == FXT_DRAG_NONE)
        return FALSE;

    frame = fxt_x_to_frame(fxt, width, ev->x);

    switch(fxt->drag) {
        case FXT_DRAG_SEEK:
            if(frame != fxt->last_seek) {
                fxt->last_seek = frame;
                fxt_emit(fxt, GVR_FX_TRANSPORT_PROP_CURSOR, frame);
            }
            break;
        case FXT_DRAG_LOOP_IN:
            fxt->drag_frame = MIN(frame, fxt->st.loop_out);
            break;
        case FXT_DRAG_LOOP_OUT:
            fxt->drag_frame = MAX(frame, fxt->st.loop_in);
            break;
        default:
            break;
    }

    gtk_widget_queue_draw(bar);
    return TRUE;
}

static gboolean fxt_bar_release(GtkWidget *bar, GdkEventButton *ev, gpointer data)
{
    GvrFxTransport *fxt = GVR_FX_TRANSPORT(data);
    const gint drag = fxt->drag;
    const gint frame = fxt->drag_frame;

    if(ev->button != 1 || drag == FXT_DRAG_NONE)
        return FALSE;

    fxt->drag = FXT_DRAG_NONE;

    if(drag == FXT_DRAG_LOOP_IN) {
        fxt->st.loop_in = frame;
        fxt_emit(fxt, GVR_FX_TRANSPORT_PROP_LOOP_IN, frame);
    }
    else if(drag == FXT_DRAG_LOOP_OUT) {
        fxt->st.loop_out = frame;
        fxt_emit(fxt, GVR_FX_TRANSPORT_PROP_LOOP_OUT, frame);
    }

    gtk_widget_queue_draw(bar);
    return TRUE;
}

static void fxt_mode_changed(GtkComboBox *combo, gpointer data)
{
    GvrFxTransport *fxt = GVR_FX_TRANSPORT(data);
    gint mode = gtk_combo_box_get_active(combo);
    if(mode >= 0 && mode < GVR_FX_TRANSPORT_MODES)
        gtk_widget_set_tooltip_text(GTK_WIDGET(combo), fxt_mode_tips[mode]);
    if(mode >= 0)
        fxt_emit(fxt, GVR_FX_TRANSPORT_PROP_MODE, mode);
}

static void fxt_loop_changed(GtkComboBox *combo, gpointer data)
{
    GvrFxTransport *fxt = GVR_FX_TRANSPORT(data);
    gint looptype = gtk_combo_box_get_active(combo);
    if(looptype >= 0)
        fxt_emit(fxt, GVR_FX_TRANSPORT_PROP_LOOPTYPE, looptype);
}

static void fxt_direction_clicked(GtkButton *button, gpointer data)
{
    GvrFxTransport *fxt = GVR_FX_TRANSPORT(data);
    (void) button;
    fxt->st.direction = (fxt->st.direction < 0 ? 1 : -1);
    fxt_emit(fxt, GVR_FX_TRANSPORT_PROP_DIRECTION, fxt->st.direction);
    gtk_button_set_label(GTK_BUTTON(fxt->dir_button), fxt->st.direction < 0 ? "\342\227\200" : "\342\226\266");
}

static void fxt_reset_clicked(GtkButton *button, gpointer data)
{
    GvrFxTransport *fxt = GVR_FX_TRANSPORT(data);
    (void) button;
    fxt_emit(fxt, GVR_FX_TRANSPORT_PROP_RESET, 0);
}

static void fxt_spin_changed(GtkSpinButton *spin, gpointer data)
{
    GvrFxTransport *fxt = GVR_FX_TRANSPORT(data);
    gint prop = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(spin), "fxt-prop"));
    fxt_emit(fxt, prop, gtk_spin_button_get_value_as_int(spin));
}

static GtkWidget *fxt_spin_group(GvrFxTransport *fxt, const char *label, const char *tip,
                                 gint prop, gdouble lo, gdouble hi, gdouble step,
                                 GtkWidget **spin_out)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    GtkWidget *lbl = gtk_label_new(label);
    GtkWidget *spin = gtk_spin_button_new_with_range(lo, hi, step);

    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(spin), 0);
    gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(spin), TRUE);
    gtk_entry_set_width_chars(GTK_ENTRY(spin), 4);
    gtk_widget_set_tooltip_text(box, tip);
    g_object_set_data(G_OBJECT(spin), "fxt-prop", GINT_TO_POINTER(prop));
    g_signal_connect(spin, "value-changed", G_CALLBACK(fxt_spin_changed), fxt);

    gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), spin, FALSE, FALSE, 0);

    *spin_out = spin;
    return box;
}

static gboolean fxt_held(const GvrFxTransport *fxt, gint prop)
{
    return prop >= 0 && prop < FXT_PROPS && g_get_monotonic_time() < fxt->hold_until[prop];
}

/* typed text not yet committed with Enter or by leaving the field */
static gboolean fxt_spin_editing(GtkWidget *spin)
{
    const gchar *text;
    gchar *end = NULL;
    gint64 typed;

    if(!gtk_widget_has_focus(spin))
        return FALSE;
    text = gtk_entry_get_text(GTK_ENTRY(spin));
    typed = g_ascii_strtoll(text, &end, 10);
    return end == text || *end != '\0' ||
           typed != gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(spin));
}

static void fxt_sync_spin(GvrFxTransport *fxt, GtkWidget *spin, gint value)
{
    const gint prop = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(spin), "fxt-prop"));

    if(fxt_held(fxt, prop) || fxt_spin_editing(spin))
        return;
    if(gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(spin)) != value)
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), (gdouble) value);
}

static void fxt_sync_combo(GvrFxTransport *fxt, GtkWidget *combo, gint prop, gint value)
{
    if(fxt_held(fxt, prop))
        return;
    if(gtk_combo_box_get_active(GTK_COMBO_BOX(combo)) != value)
        gtk_combo_box_set_active(GTK_COMBO_BOX(combo), value);
}

static void fxt_sync_visibility(GvrFxTransport *fxt)
{
    const gint mode = fxt->st.mode;
    const gboolean running = fxt->valid && mode != GVR_FX_TRANSPORT_MODE_LOCKED;
    const gboolean own_speed = running && mode != GVR_FX_TRANSPORT_MODE_ELASTIC;

    gtk_widget_set_sensitive(fxt->mode_combo, fxt->valid);
    gtk_widget_set_sensitive(fxt->reset_button, running);
    gtk_widget_set_sensitive(fxt->loop_combo, running);
    gtk_widget_set_sensitive(fxt->dir_button, own_speed);
    gtk_widget_set_sensitive(fxt->speed_box, own_speed);
    gtk_widget_set_sensitive(fxt->repeat_box, own_speed);

    gtk_widget_set_visible(fxt->step_box, mode == GVR_FX_TRANSPORT_MODE_RANDOM_STEP);
    gtk_widget_set_visible(fxt->nudge_box, mode == GVR_FX_TRANSPORT_MODE_BEAT_NUDGED ||
                                           mode == GVR_FX_TRANSPORT_MODE_ELASTIC);
    gtk_widget_set_visible(fxt->elastic_box, mode == GVR_FX_TRANSPORT_MODE_ELASTIC);
}

void gvr_fx_transport_set_state(GtkWidget *widget, const GvrFxTransportState *state)
{
    GvrFxTransport *fxt;
    GvrFxTransportState old;

    g_return_if_fail(GVR_IS_FX_TRANSPORT(widget));
    fxt = GVR_FX_TRANSPORT(widget);

    old = fxt->st;
    fxt->st = *state;

    /* a value the user just set outlives status that predates it */
    if(fxt_held(fxt, GVR_FX_TRANSPORT_PROP_MODE))
        fxt->st.mode = old.mode;
    if(fxt_held(fxt, GVR_FX_TRANSPORT_PROP_DIRECTION))
        fxt->st.direction = old.direction;
    if(fxt->st.range_end < fxt->st.range_start)
        fxt->st.range_end = fxt->st.range_start;

    /* a loop edge being dragged keeps its local value */
    if(fxt->drag == FXT_DRAG_LOOP_IN || fxt->drag == FXT_DRAG_LOOP_OUT) {
        fxt->st.loop_in = old.loop_in;
        fxt->st.loop_out = old.loop_out;
    }

    fxt->valid = TRUE;
    fxt->updating = TRUE;

    fxt_sync_combo(fxt, fxt->mode_combo, GVR_FX_TRANSPORT_PROP_MODE,
                   CLAMP(state->mode, 0, GVR_FX_TRANSPORT_MODES - 1));
    fxt_sync_combo(fxt, fxt->loop_combo, GVR_FX_TRANSPORT_PROP_LOOPTYPE, CLAMP(state->looptype, 0, 2));
    gtk_button_set_label(GTK_BUTTON(fxt->dir_button), fxt->st.direction < 0 ? "\342\227\200" : "\342\226\266");
    fxt_sync_spin(fxt, fxt->speed_spin, state->speed);
    fxt_sync_spin(fxt, fxt->repeat_spin, state->repeat);
    fxt_sync_spin(fxt, fxt->step_spin, state->step);
    fxt_sync_spin(fxt, fxt->nudge_spin, state->nudge);
    fxt_sync_spin(fxt, fxt->stiffness_spin, state->stiffness);
    fxt_sync_spin(fxt, fxt->damping_spin, state->damping);
    fxt_sync_spin(fxt, fxt->lag_spin, state->lag);
    fxt_sync_visibility(fxt);

    fxt->updating = FALSE;

    gtk_widget_queue_draw(fxt->bar);
}

void gvr_fx_transport_set_idle(GtkWidget *widget)
{
    GvrFxTransport *fxt;

    g_return_if_fail(GVR_IS_FX_TRANSPORT(widget));
    fxt = GVR_FX_TRANSPORT(widget);

    if(!fxt->valid)
        return;

    fxt->valid = FALSE;
    fxt->drag = FXT_DRAG_NONE;
    fxt_sync_visibility(fxt);
    gtk_widget_queue_draw(fxt->bar);
}

static void gvr_fx_transport_class_init(GvrFxTransportClass *klass)
{
    fxt_signals[SIGNAL_PROPERTY_CHANGED] =
        g_signal_new("property-changed",
                     G_TYPE_FROM_CLASS(klass),
                     G_SIGNAL_RUN_LAST,
                     0,
                     NULL, NULL,
                     NULL,
                     G_TYPE_NONE,
                     2,
                     G_TYPE_INT,
                     G_TYPE_INT);
}

static void gvr_fx_transport_init(GvrFxTransport *fxt)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *title = gtk_label_new("FX transport");
    gint i;

    gtk_orientable_set_orientation(GTK_ORIENTABLE(fxt), GTK_ORIENTATION_VERTICAL);
    gtk_box_set_spacing(GTK_BOX(fxt), 2);

    memset(&fxt->st, 0, sizeof(fxt->st));
    fxt->st.speed = 100;
    fxt->st.direction = 1;
    fxt->st.stiffness = 80;
    fxt->st.damping = 300;
    fxt->valid = FALSE;
    fxt->drag = FXT_DRAG_NONE;

    gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(fxt)), "fx-transport");

    fxt->mode_combo = gtk_combo_box_text_new();
    for(i = 0; i < GVR_FX_TRANSPORT_MODES; i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(fxt->mode_combo), fxt_mode_names[i]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(fxt->mode_combo), 0);
    gtk_widget_set_tooltip_text(fxt->mode_combo, fxt_mode_tips[0]);
    g_signal_connect(fxt->mode_combo, "changed", G_CALLBACK(fxt_mode_changed), fxt);

    fxt->loop_combo = gtk_combo_box_text_new();
    for(i = 0; i < 3; i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(fxt->loop_combo), fxt_loop_names[i]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(fxt->loop_combo), 1);
    gtk_widget_set_tooltip_text(fxt->loop_combo, "What the FX cursor does at the FX loop edge");
    g_signal_connect(fxt->loop_combo, "changed", G_CALLBACK(fxt_loop_changed), fxt);

    fxt->dir_button = gtk_button_new_with_label("\342\226\266");
    gtk_widget_set_tooltip_text(fxt->dir_button, "FX playback direction");
    g_signal_connect(fxt->dir_button, "clicked", G_CALLBACK(fxt_direction_clicked), fxt);

    fxt->speed_box = fxt_spin_group(fxt, "Speed %", "FX speed in percent; in Drift and Beat Nudged a multiple of the sample speed",
                                    GVR_FX_TRANSPORT_PROP_SPEED, 0, 1000, 1, &fxt->speed_spin);
    fxt->repeat_box = fxt_spin_group(fxt, "Repeat", "Show every FX frame this many extra times",
                                     GVR_FX_TRANSPORT_PROP_REPEAT, 0, 100, 1, &fxt->repeat_spin);
    fxt->step_box = fxt_spin_group(fxt, "Every", "Random jump every N frames; 0 jumps only at the sample loop edge",
                                   GVR_FX_TRANSPORT_PROP_STEP, 0, 10000, 1, &fxt->step_spin);
    fxt->nudge_box = fxt_spin_group(fxt, "Nudge", "Frames a kick pushes the FX cursor (snare half, bass continuously)",
                                    GVR_FX_TRANSPORT_PROP_NUDGE, 0, 250, 1, &fxt->nudge_spin);

    fxt->elastic_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(fxt->elastic_box),
                       fxt_spin_group(fxt, "Stiffness", "Spring stiffness toward the sample position (1/1000 per frame)",
                                      GVR_FX_TRANSPORT_PROP_STIFFNESS, 1, 1000, 5, &fxt->stiffness_spin),
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fxt->elastic_box),
                       fxt_spin_group(fxt, "Damping", "Velocity damping (1/1000 per frame)",
                                      GVR_FX_TRANSPORT_PROP_DAMPING, 0, 1000, 5, &fxt->damping_spin),
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fxt->elastic_box),
                       fxt_spin_group(fxt, "Lag", "Rest offset from the sample position in frames (negative trails)",
                                      GVR_FX_TRANSPORT_PROP_LAG, -1000, 1000, 1, &fxt->lag_spin),
                       FALSE, FALSE, 0);

    fxt->reset_button = gtk_button_new_with_label("Reset");
    gtk_widget_set_tooltip_text(fxt->reset_button, "Move the FX cursor to the start of the FX loop");
    g_signal_connect(fxt->reset_button, "clicked", G_CALLBACK(fxt_reset_clicked), fxt);

    gtk_box_pack_start(GTK_BOX(row), title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), fxt->mode_combo, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), fxt->loop_combo, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), fxt->dir_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), fxt->speed_box, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), fxt->repeat_box, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), fxt->step_box, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), fxt->nudge_box, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), fxt->elastic_box, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(row), fxt->reset_button, FALSE, FALSE, 0);

    gtk_widget_set_no_show_all(fxt->step_box, TRUE);
    gtk_widget_set_no_show_all(fxt->nudge_box, TRUE);
    gtk_widget_set_no_show_all(fxt->elastic_box, TRUE);
    gtk_widget_show_all(fxt->step_box);
    gtk_widget_show_all(fxt->nudge_box);
    gtk_widget_show_all(fxt->elastic_box);
    gtk_widget_hide(fxt->step_box);
    gtk_widget_hide(fxt->nudge_box);
    gtk_widget_hide(fxt->elastic_box);

    fxt->bar = gtk_drawing_area_new();
    gtk_widget_set_size_request(fxt->bar, -1, FXT_BAR_HEIGHT);
    gtk_widget_add_events(fxt->bar, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                    GDK_POINTER_MOTION_MASK | GDK_BUTTON1_MOTION_MASK);
    gtk_widget_set_tooltip_text(fxt->bar,
        "FX timeline: click or drag to move the FX cursor, drag a loop edge to set the FX loop, "
        "double click to reset the FX loop to the sample range. "
        "Orange: sample position; cyan: FX cursor.");
    g_signal_connect(fxt->bar, "draw", G_CALLBACK(fxt_bar_draw), fxt);
    g_signal_connect(fxt->bar, "button-press-event", G_CALLBACK(fxt_bar_press), fxt);
    g_signal_connect(fxt->bar, "motion-notify-event", G_CALLBACK(fxt_bar_motion), fxt);
    g_signal_connect(fxt->bar, "button-release-event", G_CALLBACK(fxt_bar_release), fxt);

    gtk_box_pack_start(GTK_BOX(fxt), row, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fxt), fxt->bar, FALSE, FALSE, 0);

    fxt_sync_visibility(fxt);
}

GtkWidget *gvr_fx_transport_new(void)
{
    return GTK_WIDGET(g_object_new(GVR_TYPE_FX_TRANSPORT, NULL));
}
