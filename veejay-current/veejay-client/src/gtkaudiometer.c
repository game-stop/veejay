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
#include <pango/pangocairo.h>
#include "gtkaudiometer.h"

#define AM_FLOOR_DB        (-60.0)
#define AM_FALL_DB_S        26.0
#define AM_HOLD_USEC        1500000
#define AM_HOLD_FALL_DB_S   14.0
#define AM_XRUN_FLASH_USEC  1200000
#define AM_CLIP_W           38.0
#define AM_XRUN_W           70.0
#define AM_GR_W             62.0
#define AM_GR_FALL_DB_S     12.0
#define AM_GR_HOLD_USEC     1500000
#define AM_GR_HOLD_FALL_DB_S 6.0
#define AM_GR_STRIP_H        3.0
#define AM_COMPACT_LAMP_W    6.0
#define AM_GAP               6.0
#define AM_LABEL_H          11.0
#define AM_FRAME_MS         33

struct _GvrAudioMeter {
    GtkDrawingArea parent;

    gboolean valid;
    gdouble display_db;
    gdouble hold_db;
    gint64 hold_time;
    gint64 last_tick;
    guint timer_id;

    gboolean have_base;
    guint clips;
    guint xruns;
    guint clip_base;
    guint xrun_base;
    gboolean clip_latched;
    gint64 xrun_flash_until;

    gboolean compact;
    gint dyn_mode;
    gdouble ceiling_db;
    gdouble gr_db;
    gdouble gr_hold_db;
    gint64 gr_hold_time;
};

struct _GvrAudioMeterClass {
    GtkDrawingAreaClass parent_class;
};

G_DEFINE_TYPE(GvrAudioMeter, gvr_audio_meter, GTK_TYPE_DRAWING_AREA)

/* IEC 60268-18 style deflection, 0..1 */
static gdouble am_deflection(gdouble db)
{
    gdouble def;

    if(db < -70.0)      def = 0.0;
    else if(db < -60.0) def = (db + 70.0) * 0.25;
    else if(db < -50.0) def = (db + 60.0) * 0.5 + 2.5;
    else if(db < -40.0) def = (db + 50.0) * 0.75 + 7.5;
    else if(db < -30.0) def = (db + 40.0) * 1.5 + 15.0;
    else if(db < -20.0) def = (db + 30.0) * 2.0 + 30.0;
    else if(db < 0.0)   def = (db + 20.0) * 2.5 + 50.0;
    else                def = 100.0;

    return def / 100.0;
}

static gdouble am_permille_to_db(gint permille)
{
    if(permille <= 0)
        return AM_FLOOR_DB - 10.0;
    if(permille >= 1000)
        return 0.0;
    return 20.0 * log10((gdouble) permille / 1000.0);
}

static void am_lookup(GtkWidget *w, const char *name, const char *fallback_name,
                      gdouble r, gdouble g, gdouble b, GdkRGBA *out)
{
    GtkStyleContext *ctx = gtk_widget_get_style_context(w);

    if(gtk_style_context_lookup_color(ctx, name, out))
        return;
    if(fallback_name && gtk_style_context_lookup_color(ctx, fallback_name, out))
        return;
    out->red = r;
    out->green = g;
    out->blue = b;
    out->alpha = 1.0;
}

static void am_rounded_rect(cairo_t *cr, gdouble x, gdouble y, gdouble w, gdouble h, gdouble r)
{
    r = MIN(r, MIN(w, h) / 2.0);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2.0, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, G_PI / 2.0);
    cairo_arc(cr, x + r, y + h - r, r, G_PI / 2.0, G_PI);
    cairo_arc(cr, x + r, y + r, r, G_PI, 3.0 * G_PI / 2.0);
    cairo_close_path(cr);
}

static PangoLayout *am_layout(GtkWidget *w, const char *text, gdouble scale, gboolean bold)
{
    PangoLayout *layout = gtk_widget_create_pango_layout(w, text);
    const PangoFontDescription *base = pango_context_get_font_description(gtk_widget_get_pango_context(w));
    PangoFontDescription *font = base ? pango_font_description_copy(base) : pango_font_description_from_string("Sans 9");
    gint size = pango_font_description_get_size(font);

    if(size <= 0)
        size = 9 * PANGO_SCALE;
    pango_font_description_set_size(font, MAX(5 * PANGO_SCALE, (gint) (size * scale)));
    if(bold)
        pango_font_description_set_weight(font, PANGO_WEIGHT_BOLD);
    pango_layout_set_font_description(layout, font);
    pango_font_description_free(font);
    return layout;
}

static gboolean am_tick(gpointer data)
{
    GvrAudioMeter *m = GVR_AUDIO_METER(data);
    GtkWidget *widget = GTK_WIDGET(m);
    const gint64 now = g_get_monotonic_time();
    gdouble dt;

    if(m->last_tick <= 0)
        m->last_tick = now;
    dt = (gdouble) (now - m->last_tick) / 1000000.0;
    m->last_tick = now;
    if(dt < 0.0 || dt > 0.5)
        dt = 0.0;

    m->display_db -= AM_FALL_DB_S * dt;
    if(m->display_db < AM_FLOOR_DB - 10.0)
        m->display_db = AM_FLOOR_DB - 10.0;

    if(now - m->hold_time > AM_HOLD_USEC) {
        m->hold_db -= AM_HOLD_FALL_DB_S * dt;
        if(m->hold_db < m->display_db)
            m->hold_db = m->display_db;
    }

    m->gr_db = MAX(0.0, m->gr_db - AM_GR_FALL_DB_S * dt);
    if(now - m->gr_hold_time > AM_GR_HOLD_USEC) {
        m->gr_hold_db -= AM_GR_HOLD_FALL_DB_S * dt;
        if(m->gr_hold_db < m->gr_db)
            m->gr_hold_db = m->gr_db;
    }

    gtk_widget_queue_draw(widget);

    if(m->display_db <= AM_FLOOR_DB - 10.0 && m->hold_db <= AM_FLOOR_DB - 10.0 &&
       m->gr_hold_db <= 0.0 && now > m->xrun_flash_until) {
        m->timer_id = 0;
        m->last_tick = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void am_animate(GvrAudioMeter *m)
{
    if(m->timer_id == 0 && gtk_widget_get_realized(GTK_WIDGET(m))) {
        m->last_tick = 0;
        m->timer_id = g_timeout_add(AM_FRAME_MS, am_tick, m);
    }
    gtk_widget_queue_draw(GTK_WIDGET(m));
}

void gvr_audio_meter_set_peak(GvrAudioMeter *m, gint permille)
{
    gdouble db;

    g_return_if_fail(GVR_IS_AUDIO_METER(m));

    m->valid = TRUE;
    permille = CLAMP(permille, 0, 1000);
    db = am_permille_to_db(permille);

    if(db > m->display_db)
        m->display_db = db;
    if(db >= m->hold_db) {
        m->hold_db = db;
        m->hold_time = g_get_monotonic_time();
    }
    if(permille >= 1000)
        m->clip_latched = TRUE;

    am_animate(m);
}

void gvr_audio_meter_set_counters(GvrAudioMeter *m, guint clips, guint xruns)
{
    g_return_if_fail(GVR_IS_AUDIO_METER(m));

    /* counters run from engine start; show what happens from here on, and
     * start over if the engine restarted */
    if(!m->have_base || clips < m->clips || xruns < m->xruns) {
        m->have_base = TRUE;
        m->clip_base = clips;
        m->xrun_base = xruns;
        m->clips = clips;
        m->xruns = xruns;
        gtk_widget_queue_draw(GTK_WIDGET(m));
        return;
    }

    if(clips > m->clips && clips > m->clip_base)
        m->clip_latched = TRUE;
    if(xruns > m->xruns) {
        m->xrun_flash_until = g_get_monotonic_time() + AM_XRUN_FLASH_USEC;
        am_animate(m);
    }

    m->clips = clips;
    m->xruns = xruns;
    gtk_widget_queue_draw(GTK_WIDGET(m));
}

void gvr_audio_meter_reset(GvrAudioMeter *m)
{
    g_return_if_fail(GVR_IS_AUDIO_METER(m));

    m->clip_latched = FALSE;
    m->clip_base = m->clips;
    m->xrun_base = m->xruns;
    m->xrun_flash_until = 0;
    m->hold_db = m->display_db;
    m->gr_hold_db = m->gr_db;
    gtk_widget_queue_draw(GTK_WIDGET(m));
}

static void am_update_tooltip(GvrAudioMeter *m)
{
    const char *tip;

    if(m->compact)
        tip = "Output level of this track in dBFS. The lamp at the end lights when the output clipped "
              "and stays lit until the meter is clicked.";
    else if(m->dyn_mode >= 1)
        tip = "Output level of the final mix in dBFS, with peak hold. The blue line marks the output ceiling; "
              "the amber strip and GR show the gain the master dynamics take off, GR holding the largest reduction. "
              "CLIP lights when the output clipped and stays lit; XRUN counts output dropouts. "
              "Click to clear CLIP and restart the XRUN count.";
    else
        tip = "Output level of the final mix in dBFS, with peak hold. "
              "CLIP lights when the output clipped and stays lit; XRUN counts output dropouts. "
              "Click to clear CLIP and restart the XRUN count.";
    gtk_widget_set_tooltip_text(GTK_WIDGET(m), tip);
}

void gvr_audio_meter_set_dynamics(GvrAudioMeter *m, gint mode, gint ceiling_db10)
{
    gdouble ceiling;

    g_return_if_fail(GVR_IS_AUDIO_METER(m));

    if(mode < 0 || mode > 2)
        mode = -1;
    ceiling = CLAMP(ceiling_db10, -120, 0) / 10.0;
    if(mode == m->dyn_mode && ceiling == m->ceiling_db)
        return;
    m->dyn_mode = mode;
    m->ceiling_db = ceiling;
    if(mode < 1) {
        m->gr_db = 0.0;
        m->gr_hold_db = 0.0;
    }
    am_update_tooltip(m);
    gtk_widget_queue_draw(GTK_WIDGET(m));
}

void gvr_audio_meter_set_gain_reduction(GvrAudioMeter *m, gint gr_db10)
{
    gdouble gr;

    g_return_if_fail(GVR_IS_AUDIO_METER(m));

    if(m->dyn_mode < 1)
        return;
    gr = CLAMP(gr_db10, 0, 600) / 10.0;
    if(gr > m->gr_db)
        m->gr_db = gr;
    if(gr >= m->gr_hold_db && gr > 0.0) {
        m->gr_hold_db = gr;
        m->gr_hold_time = g_get_monotonic_time();
    }
    if(gr > 0.0)
        am_animate(m);
}

void gvr_audio_meter_set_compact(GvrAudioMeter *m, gboolean compact)
{
    g_return_if_fail(GVR_IS_AUDIO_METER(m));

    compact = compact ? TRUE : FALSE;
    if(m->compact == compact)
        return;
    m->compact = compact;
    gtk_widget_set_size_request(GTK_WIDGET(m), compact ? 36 : 220, compact ? 10 : 28);
    am_update_tooltip(m);
    gtk_widget_queue_resize(GTK_WIDGET(m));
}

void gvr_audio_meter_set_idle(GvrAudioMeter *m)
{
    g_return_if_fail(GVR_IS_AUDIO_METER(m));

    if(!m->valid)
        return;
    m->valid = FALSE;
    m->display_db = AM_FLOOR_DB - 10.0;
    m->hold_db = AM_FLOOR_DB - 10.0;
    m->have_base = FALSE;
    m->clip_latched = FALSE;
    m->xrun_flash_until = 0;
    m->gr_db = 0.0;
    m->gr_hold_db = 0.0;
    gtk_widget_queue_draw(GTK_WIDGET(m));
}

static void am_set_rgba(cairo_t *cr, const GdkRGBA *c, gdouble alpha)
{
    cairo_set_source_rgba(cr, c->red, c->green, c->blue, c->alpha * alpha);
}

static void am_draw_text(cairo_t *cr, PangoLayout *layout, gdouble x, gdouble y)
{
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
}

/* LED zones: green, yellow from -18 dB, orange from -6 dB, red from -3 dB */
static cairo_pattern_t *am_level_gradient(gdouble x, gdouble w)
{
    cairo_pattern_t *grad = cairo_pattern_create_linear(x, 0, x + w, 0);

    cairo_pattern_add_color_stop_rgb(grad, 0.0,                 0.16, 0.66, 0.36);
    cairo_pattern_add_color_stop_rgb(grad, am_deflection(-18.0), 0.25, 0.82, 0.42);
    cairo_pattern_add_color_stop_rgb(grad, am_deflection(-18.0), 0.86, 0.80, 0.25);
    cairo_pattern_add_color_stop_rgb(grad, am_deflection(-6.0),  0.93, 0.80, 0.25);
    cairo_pattern_add_color_stop_rgb(grad, am_deflection(-6.0),  0.98, 0.55, 0.16);
    cairo_pattern_add_color_stop_rgb(grad, am_deflection(-3.0),  0.98, 0.55, 0.16);
    cairo_pattern_add_color_stop_rgb(grad, am_deflection(-3.0),  0.96, 0.24, 0.20);
    cairo_pattern_add_color_stop_rgb(grad, 1.0,                 0.96, 0.24, 0.20);
    return grad;
}

/* the segmented bar with its peak hold inside the well at x, y, w, h */
static void am_draw_bar(GvrAudioMeter *m, cairo_t *cr, gboolean on, gdouble dim,
                        gdouble x, gdouble y, gdouble w, gdouble h, gdouble cell)
{
    cairo_pattern_t *grad = am_level_gradient(x, w);
    const gdouble lit = on ? am_deflection(m->display_db) : 0.0;

    cairo_save(cr);
    cairo_rectangle(cr, x, y, w, h);
    cairo_clip(cr);
    cairo_new_path(cr);
    for(gdouble cx = x; cx < x + w; cx += cell + 1.0)
        cairo_rectangle(cr, cx, y, cell, h);
    cairo_clip(cr);

    /* unlit */
    cairo_set_source(cr, grad);
    cairo_paint_with_alpha(cr, 0.13 * dim);

    if(lit > 0.0) {
        cairo_rectangle(cr, x, y, w * lit, h);
        cairo_clip(cr);
        cairo_set_source(cr, grad);
        cairo_paint(cr);
    }
    cairo_restore(cr);

    /* peak hold */
    if(on && m->hold_db > AM_FLOOR_DB) {
        const gdouble hx = MAX(x, floor(x + w * am_deflection(m->hold_db)) - 1.0);
        cairo_set_source(cr, grad);
        cairo_rectangle(cr, hx, y, 2.0, h);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.35);
        cairo_rectangle(cr, hx, y, 2.0, h);
        cairo_fill(cr);
    }
    cairo_pattern_destroy(grad);
}

/* ceiling marker across the well, and the gain reduction strip in its own
 * lane along the top of the well (strip_h > 0): the strip starts at the
 * ceiling and grows down the scale by the reduction */
static void am_draw_dynamics(GvrAudioMeter *m, cairo_t *cr, gboolean on, gdouble dim,
                             gdouble x, gdouble y, gdouble w, gdouble h, gdouble strip_h)
{
    gdouble cx;

    if(m->dyn_mode < 1)
        return;

    cx = floor(x + w * am_deflection(m->ceiling_db)) + 0.5;

    if(strip_h > 0.0) {
        cairo_set_source_rgba(cr, 0.98, 0.70, 0.22, 0.10 * dim);
        cairo_rectangle(cr, x, y, cx - x, strip_h);
        cairo_fill(cr);
        if(on && m->gr_db > 0.05) {
            const gdouble lx = x + w * am_deflection(m->ceiling_db - m->gr_db);
            cairo_set_source_rgba(cr, 0.98, 0.70, 0.22, 1.0);
            cairo_rectangle(cr, lx, y, cx - lx, strip_h);
            cairo_fill(cr);
        }
        if(on && m->gr_hold_db > 0.05) {
            const gdouble hx = floor(x + w * am_deflection(m->ceiling_db - m->gr_hold_db));
            cairo_set_source_rgba(cr, 1.0, 0.88, 0.55, 1.0);
            cairo_rectangle(cr, hx - 1.0, y, 2.0, strip_h);
            cairo_fill(cr);
        }
    }

    /* dark halo keeps the line visible over lit segments */
    cairo_set_line_width(cr, 3.0);
    cairo_set_source_rgba(cr, 0.05, 0.06, 0.08, 0.65 * dim);
    cairo_move_to(cr, cx, y - 1.0);
    cairo_line_to(cr, cx, y + h + 1.0);
    cairo_stroke(cr);
    cairo_set_line_width(cr, 1.0);
    cairo_set_source_rgba(cr, 0.72, 0.86, 1.0, 0.95 * dim);
    cairo_move_to(cr, cx, y - 1.0);
    cairo_line_to(cr, cx, y + h + 1.0);
    cairo_stroke(cr);
}

static gboolean am_draw_compact(GvrAudioMeter *m, cairo_t *cr, gdouble w, gdouble h,
                                gboolean on, gdouble dim, const GdkRGBA *bg, const GdkRGBA *border)
{
    const gdouble lamp_x = w - AM_COMPACT_LAMP_W - 0.5;
    const gdouble well_w = MAX(8.0, lamp_x - 2.0 - 0.5);
    const gdouble well_h = MAX(4.0, h - 1.0);

    am_rounded_rect(cr, 0.5, 0.5, well_w, well_h, 2.0);
    cairo_set_source_rgba(cr, bg->red * 0.6, bg->green * 0.6, bg->blue * 0.6, 1.0);
    cairo_fill_preserve(cr);
    am_set_rgba(cr, border, 1.0);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    am_draw_bar(m, cr, on, dim, 1.5, 1.5, well_w - 2.0, well_h - 2.0, 2.0);
    am_draw_dynamics(m, cr, on, dim, 1.5, 1.5, well_w - 2.0, well_h - 2.0, 0.0);

    am_rounded_rect(cr, lamp_x, 0.5, AM_COMPACT_LAMP_W, well_h, 2.0);
    if(on && m->clip_latched) {
        cairo_set_source_rgba(cr, 0.90, 0.20, 0.20, 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1.0, 0.45, 0.42, 1.0);
    }
    else {
        cairo_set_source_rgba(cr, bg->red * 0.6, bg->green * 0.6, bg->blue * 0.6, 1.0);
        cairo_fill_preserve(cr);
        am_set_rgba(cr, border, 1.0);
    }
    cairo_stroke(cr);
    return FALSE;
}

static gboolean am_draw(GtkWidget *widget, cairo_t *cr)
{
    GvrAudioMeter *m = GVR_AUDIO_METER(widget);
    const gdouble w = gtk_widget_get_allocated_width(widget);
    const gdouble h = gtk_widget_get_allocated_height(widget);
    const gboolean on = m->valid && gtk_widget_is_sensitive(widget);
    const gdouble dim = on ? 1.0 : 0.45;
    const gboolean has_gr = m->dyn_mode >= 0;
    GdkRGBA bg, border, text, muted;
    gdouble bar_x, bar_y, bar_w, bar_h, clip_x, xrun_x, gr_x;
    PangoLayout *layout;
    gint tw, th;
    char buf[32];
    guint xr;
    static const gint scale_marks[] = { -48, -36, -24, -12, -6, -3, 0 };

    am_lookup(widget, "bg-color", "theme_base_color", 0.15, 0.16, 0.18, &bg);
    am_lookup(widget, "border-color", "borders", 0.20, 0.21, 0.25, &border);
    am_lookup(widget, "text-color", "theme_fg_color", 0.92, 0.92, 0.92, &text);
    am_lookup(widget, "text-muted", "insensitive_fg_color", 0.52, 0.54, 0.60, &muted);

    if(m->compact)
        return am_draw_compact(m, cr, w, h, on, dim, &bg, &border);

    xrun_x = w - AM_XRUN_W;
    clip_x = xrun_x - AM_GAP - AM_CLIP_W;
    gr_x = has_gr ? clip_x - AM_GAP - AM_GR_W : clip_x;
    bar_x = 1.0;
    bar_y = 2.0;
    bar_w = MAX(20.0, gr_x - AM_GAP - bar_x);
    bar_h = MAX(6.0, h - AM_LABEL_H - bar_y - 1.0);

    /* well */
    am_rounded_rect(cr, bar_x - 0.5, bar_y - 0.5, bar_w + 1.0, bar_h + 1.0, 3.0);
    cairo_set_source_rgba(cr, bg.red * 0.6, bg.green * 0.6, bg.blue * 0.6, 1.0);
    cairo_fill_preserve(cr);
    am_set_rgba(cr, &border, 1.0);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    /* segment cells: 3 px with 1 px gaps; with dynamics a gain reduction
     * lane sits above them */
    {
        const gdouble lane = m->dyn_mode >= 1 ? AM_GR_STRIP_H + 1.0 : 0.0;
        am_draw_bar(m, cr, on, dim, bar_x + 1.0, bar_y + 1.0 + lane, bar_w - 2.0, bar_h - 2.0 - lane, 3.0);
        am_draw_dynamics(m, cr, on, dim, bar_x + 1.0, bar_y + 1.0, bar_w - 2.0, bar_h - 2.0,
                         lane > 0.0 ? AM_GR_STRIP_H : 0.0);
    }

    /* scale */
    {
        gdouble last_right = -1000.0;
        for(guint i = 0; i < G_N_ELEMENTS(scale_marks); i++) {
            const gdouble sx = bar_x + 1.0 + (bar_w - 2.0) * am_deflection((gdouble) scale_marks[i]);
            g_snprintf(buf, sizeof(buf), "%d", scale_marks[i]);
            layout = am_layout(widget, buf, 0.68, FALSE);
            pango_layout_get_pixel_size(layout, &tw, &th);
            {
                gdouble lx = CLAMP(sx - tw / 2.0, bar_x, bar_x + bar_w - tw);
                if(lx > last_right + 3.0) {
                    am_set_rgba(cr, &muted, 0.9 * dim);
                    cairo_rectangle(cr, floor(sx) + 0.0, bar_y + bar_h + 0.5, 1.0, 2.0);
                    cairo_fill(cr);
                    am_draw_text(cr, layout, lx, bar_y + bar_h + 1.5);
                    last_right = lx + tw;
                }
            }
            g_object_unref(layout);
        }
    }

    /* gain reduction readout, holding the largest reduction */
    if(has_gr) {
        const gboolean active = on && m->dyn_mode >= 1 && m->gr_db > 0.05;
        const gboolean shown = on && m->dyn_mode >= 1 && m->gr_hold_db > 0.05;
        gdouble label_w;

        am_rounded_rect(cr, gr_x, bar_y - 0.5, AM_GR_W, bar_h + 1.0, 3.0);
        cairo_set_source_rgba(cr, bg.red * 0.6, bg.green * 0.6, bg.blue * 0.6, 1.0);
        cairo_fill_preserve(cr);
        if(active) {
            cairo_set_source_rgba(cr, 0.98, 0.70, 0.22, 0.20);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 0.98, 0.70, 0.22, 0.75);
        }
        else
            am_set_rgba(cr, &border, 1.0);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        layout = am_layout(widget, "GR", 0.62, TRUE);
        pango_layout_get_pixel_size(layout, &tw, &th);
        am_set_rgba(cr, &muted, 0.9 * dim);
        am_draw_text(cr, layout, gr_x + 4.0, bar_y + (bar_h - th) / 2.0);
        label_w = tw;
        g_object_unref(layout);

        if(m->dyn_mode < 1)
            g_snprintf(buf, sizeof(buf), "off");
        else if(shown)
            g_snprintf(buf, sizeof(buf), "\xe2\x88\x92%.1f", m->gr_hold_db);
        else
            g_snprintf(buf, sizeof(buf), "0.0");
        layout = am_layout(widget, buf, 0.82, shown);
        pango_layout_get_pixel_size(layout, &tw, &th);
        if(shown)
            cairo_set_source_rgba(cr, 0.98, 0.74, 0.25, 1.0);
        else
            am_set_rgba(cr, &text, 0.55 * dim);
        am_draw_text(cr, layout, MAX(gr_x + label_w + 7.0, gr_x + AM_GR_W - tw - 4.0),
                     bar_y + (bar_h - th) / 2.0);
        g_object_unref(layout);
    }

    /* clip latch */
    am_rounded_rect(cr, clip_x, bar_y - 0.5, AM_CLIP_W, bar_h + 1.0, 3.0);
    if(on && m->clip_latched) {
        cairo_set_source_rgba(cr, 0.90, 0.20, 0.20, 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1.0, 0.45, 0.42, 1.0);
    }
    else {
        cairo_set_source_rgba(cr, bg.red * 0.6, bg.green * 0.6, bg.blue * 0.6, 1.0);
        cairo_fill_preserve(cr);
        am_set_rgba(cr, &border, 1.0);
    }
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    layout = am_layout(widget, "CLIP", 0.72, TRUE);
    pango_layout_get_pixel_size(layout, &tw, &th);
    if(on && m->clip_latched)
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 1.0);
    else
        am_set_rgba(cr, &muted, 0.8 * dim);
    am_draw_text(cr, layout, clip_x + (AM_CLIP_W - tw) / 2.0, bar_y + (bar_h - th) / 2.0);
    g_object_unref(layout);

    /* xrun counter */
    xr = m->xruns >= m->xrun_base ? m->xruns - m->xrun_base : 0;
    if(on && g_get_monotonic_time() < m->xrun_flash_until) {
        am_rounded_rect(cr, xrun_x, bar_y - 0.5, AM_XRUN_W, bar_h + 1.0, 3.0);
        cairo_set_source_rgba(cr, 0.85, 0.60, 0.15, 0.35);
        cairo_fill(cr);
    }
    layout = am_layout(widget, "XRUN", 0.62, TRUE);
    pango_layout_get_pixel_size(layout, &tw, &th);
    am_set_rgba(cr, &muted, 0.9 * dim);
    am_draw_text(cr, layout, xrun_x + 4.0, bar_y + (bar_h - th) / 2.0);
    {
        const gdouble label_w = tw;
        g_object_unref(layout);
        g_snprintf(buf, sizeof(buf), "%u", xr);
        layout = am_layout(widget, buf, 0.82, TRUE);
        pango_layout_get_pixel_size(layout, &tw, &th);
        if(on && xr > 0)
            cairo_set_source_rgba(cr, 0.98, 0.74, 0.25, 1.0);
        else
            am_set_rgba(cr, &text, 0.75 * dim);
        am_draw_text(cr, layout, MAX(xrun_x + label_w + 8.0, w - tw - 3.0), bar_y + (bar_h - th) / 2.0);
        g_object_unref(layout);
    }

    return FALSE;
}

static gboolean am_button_press(GtkWidget *widget, GdkEventButton *ev)
{
    if(ev->button != 1 || ev->type != GDK_BUTTON_PRESS)
        return FALSE;
    gvr_audio_meter_reset(GVR_AUDIO_METER(widget));
    return TRUE;
}

static void am_unrealize(GtkWidget *widget)
{
    GvrAudioMeter *m = GVR_AUDIO_METER(widget);

    if(m->timer_id) {
        g_source_remove(m->timer_id);
        m->timer_id = 0;
    }
    GTK_WIDGET_CLASS(gvr_audio_meter_parent_class)->unrealize(widget);
}

static void gvr_audio_meter_class_init(GvrAudioMeterClass *klass)
{
    GtkWidgetClass *wc = GTK_WIDGET_CLASS(klass);

    wc->draw = am_draw;
    wc->button_press_event = am_button_press;
    wc->unrealize = am_unrealize;
}

static void gvr_audio_meter_init(GvrAudioMeter *m)
{
    m->valid = FALSE;
    m->display_db = AM_FLOOR_DB - 10.0;
    m->hold_db = AM_FLOOR_DB - 10.0;
    m->dyn_mode = -1;
    m->ceiling_db = 0.0;

    gtk_widget_add_events(GTK_WIDGET(m), GDK_BUTTON_PRESS_MASK);
    gtk_widget_set_size_request(GTK_WIDGET(m), 220, 28);
    am_update_tooltip(m);
    gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(m)), "audio-meter");
}

GtkWidget *gvr_audio_meter_new(void)
{
    return GTK_WIDGET(g_object_new(GVR_TYPE_AUDIO_METER, NULL));
}
