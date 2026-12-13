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
#include "gtkaudiosync.h"
#include "common.h"

#define AS_CANVAS_MIN_H      184
#define AS_RULER_H            24.0
#define AS_FOOTER_H           26.0
#define AS_LANE_GAP            1.0
#define AS_HANDLE_GRAB         7.0
#define AS_MIN_VIEW_FRAMES     4.0
#define AS_HITS              128
#define AS_HIT_LIFE_USEC    6000000
/* the engine needs a moment to report an anchor the user just set; until
 * it does, the local value wins over status that predates it */
#define AS_HOLD_USEC        1500000
#define AS_NUDGE_COMMIT_MS   350
#define AS_PEAKS_CHECK_MS    120
#define AS_REREQUEST_USEC   8000000
#define AS_MAX_BUCKETS      4096
/* a lane the source could not serve is asked again after this long,
 * doubling up to the maximum */
#define AS_UNAVAIL_RETRY_MIN_MS  2000
#define AS_UNAVAIL_RETRY_MAX_MS 30000
#define AS_LEVEL_OVERVIEW      0
#define AS_LEVEL_DETAIL        1

enum {
    AS_DRAG_NONE = 0,
    AS_DRAG_SEEK,
    AS_DRAG_WAV,
    AS_DRAG_SWITCH,
    AS_DRAG_PAN
};

enum {
    SIGNAL_ANCHOR_CHANGED,
    SIGNAL_SEEK_REQUESTED,
    SIGNAL_PEAKS_REQUESTED,
    SIGNAL_APPLY_LOCK_REQUESTED,
    SIGNAL_LAST
};

typedef struct {
    gint8 *data;      /* n (min, max) pairs */
    guint n;
    gdouble from;     /* lane units */
    gdouble end;      /* exclusive end in lane units */
    gdouble peak;     /* largest magnitude, 0..1 */
} AsLevel;

typedef struct {
    guint generation;
    gboolean have_generation;
    gdouble max_density;    /* buckets per lane unit the source can give */
    AsLevel level[2];
    gint status;
    gint req_from;
    gint req_to;
    gint req_buckets;
    gint64 req_time;
    gint64 unavail_until;   /* UNAVAILABLE: when to ask again */
    gint unavail_backoff_ms;
} AsLane;

typedef struct {
    gint frame;
    gint kind;
    gint strength;
    gint64 when;
} AsHit;

typedef struct {
    GdkRGBA bg, panel, raised, border, text, muted, select;
    GdkRGBA playhead, original, wav, wav_head, fx, kick, snare, hat;
    gboolean valid;
} AsColors;

typedef struct {
    gdouble w, h;
    gdouble x0, x1;
    gdouble ruler_y, ruler_h;
    gdouble orig_y, orig_h;
    gdouble wav_y, wav_h;
    gdouble foot_y, foot_h;
} AsGeom;

struct _GvrAudioSync {
    GtkBox parent;

    GtkWidget *canvas;
    GtkWidget *fit_button;
    GtkWidget *zoom_in_button;
    GtkWidget *zoom_out_button;
    GtkWidget *nudge_label;
    GtkWidget *nudge_buttons[4];
    GtkWidget *apply_lock_button;

    GvrAudioSyncState st;
    gboolean valid;
    gchar *slot_title;
    gboolean slot_playable;

    gdouble view_lo;
    gdouble view_hi;

    /* local anchor pair while dragging, nudging, or until the engine
     * reports what was sent */
    gboolean edit_active;
    gint edit_video_anchor;
    gint edit_wav_ms;
    gint64 hold_until;
    guint nudge_timer;

    gint drag;
    gdouble drag_x0;
    gint drag_base_video;
    gint drag_base_wav;
    gdouble drag_view_lo;
    gdouble drag_view_hi;
    gboolean drag_keep_wav;
    gboolean drag_moved;
    gint last_seek;

    gboolean hover;
    gdouble hover_x;
    const gchar *cursor_name;

    AsLane lanes[GVR_AUDIO_SYNC_LANES];

    AsHit hits[AS_HITS];
    gint hit_head;
    gint hit_count;

    gdouble grid_origin;
    gboolean grid_valid;

    /* the engine's drift includes a steady output latency; what matters
     * is whether it holds still, so it is shown against its own average */
    gdouble drift_base;
    gdouble drift_jitter;
    gboolean drift_valid;

    cairo_surface_t *layer;
    gboolean layer_dirty;
    gint layer_w;
    gint layer_h;

    guint peaks_check_id;
    gint64 peaks_check_due;
    AsColors colors;
    gdouble device_scale;   /* of the surface drawn to last */
};

struct _GvrAudioSyncClass {
    GtkBoxClass parent_class;
};

static guint as_signals[SIGNAL_LAST] = { 0 };

G_DEFINE_TYPE(GvrAudioSync, gvr_audio_sync, GTK_TYPE_BOX)

/* ---------------------------------------------------------------------- */
/* helpers                                                                 */

static gdouble as_fps(const GvrAudioSync *as)
{
    return as->st.fps > 1.0 ? as->st.fps : 25.0;
}

static gdouble as_ms_per_frame(const GvrAudioSync *as)
{
    return 1000.0 / as_fps(as);
}

static gboolean as_has_wav(const GvrAudioSync *as)
{
    return as->valid && as->st.wav_route && as->st.profile > 0;
}

static gboolean as_holding(const GvrAudioSync *as)
{
    return as->edit_active || g_get_monotonic_time() < as->hold_until;
}

static gint as_video_anchor(const GvrAudioSync *as)
{
    return as_holding(as) ? as->edit_video_anchor : as->st.video_anchor;
}

static gint as_wav_anchor(const GvrAudioSync *as)
{
    return as_holding(as) ? as->edit_wav_ms : as->st.wav_anchor_ms;
}

static gdouble as_frame_to_wav_ms(const GvrAudioSync *as, gdouble frame)
{
    return (gdouble) as_wav_anchor(as) + (frame - (gdouble) as_video_anchor(as)) * as_ms_per_frame(as);
}

static gdouble as_wav_ms_to_frame(const GvrAudioSync *as, gdouble ms)
{
    return (gdouble) as_video_anchor(as) + (ms - (gdouble) as_wav_anchor(as)) / as_ms_per_frame(as);
}

static gdouble as_full_lo(const GvrAudioSync *as)
{
    return (gdouble) as->st.range_start;
}

static gdouble as_full_hi(const GvrAudioSync *as)
{
    return (gdouble) MAX(as->st.range_end, as->st.range_start) + 1.0;
}

static void as_geom(const GvrAudioSync *as, gdouble w, gdouble h, AsGeom *g)
{
    gdouble lanes;

    (void) as;
    g->w = w;
    g->h = h;
    g->x0 = 0.0;
    g->x1 = MAX(1.0, w);
    g->ruler_y = 0.0;
    g->ruler_h = AS_RULER_H;
    g->foot_h = AS_FOOTER_H;
    g->foot_y = h - AS_FOOTER_H;
    lanes = MAX(20.0, g->foot_y - (g->ruler_y + g->ruler_h) - 2.0 * AS_LANE_GAP);
    g->orig_y = g->ruler_y + g->ruler_h + AS_LANE_GAP;
    g->orig_h = floor(lanes * 0.42);
    g->wav_y = g->orig_y + g->orig_h + AS_LANE_GAP;
    g->wav_h = lanes - g->orig_h;
}

static gdouble as_f2x(const GvrAudioSync *as, const AsGeom *g, gdouble frame)
{
    const gdouble span = MAX(1e-6, as->view_hi - as->view_lo);
    return g->x0 + (frame - as->view_lo) / span * (g->x1 - g->x0);
}

static gdouble as_x2f(const GvrAudioSync *as, const AsGeom *g, gdouble x)
{
    const gdouble span = MAX(1e-6, as->view_hi - as->view_lo);
    return as->view_lo + (x - g->x0) / MAX(1.0, g->x1 - g->x0) * span;
}

static gint as_clamp_frame(const GvrAudioSync *as, gdouble frame)
{
    gint f = (gint) floor(frame + 0.5);
    return CLAMP(f, as->st.range_start, MAX(as->st.range_start, as->st.range_end));
}

static gint as_clamp_wav_ms(const GvrAudioSync *as, gdouble ms)
{
    gint v = (gint) floor(ms + 0.5);

    if(v < 0)
        v = 0;
    if(as->st.wav_length_ms > 0 && !as->st.wav_loop && v > as->st.wav_length_ms)
        v = as->st.wav_length_ms;
    return v;
}

static void as_format_ms(gint ms, gchar *buf, gsize len)
{
    const gboolean neg = ms < 0;
    gint a = ABS(ms);
    g_snprintf(buf, len, "%s%02d:%02d.%03d", neg ? "-" : "", a / 60000, (a / 1000) % 60, a % 1000);
}

static void as_format_tc(const GvrAudioSync *as, gdouble rel_frames, gboolean with_frames, gchar *buf, gsize len)
{
    const gdouble fps = as_fps(as);
    const gint nominal = MAX(1, (gint) floor(fps + 0.5));
    const gboolean neg = rel_frames < 0.0;
    gint64 f = (gint64) floor(fabs(rel_frames) + 0.5);
    gint64 secs = (gint64) floor((gdouble) f / fps);
    gint ff = (gint) (f - (gint64) floor((gdouble) secs * fps + 0.5));

    if(ff >= nominal) {
        ff = 0;
        secs++;
    }
    if(ff < 0)
        ff = 0;
    if(with_frames)
        g_snprintf(buf, len, "%s%d:%02d:%02d", neg ? "-" : "", (gint) (secs / 60), (gint) (secs % 60), ff);
    else
        g_snprintf(buf, len, "%s%d:%02d", neg ? "-" : "", (gint) (secs / 60), (gint) (secs % 60));
}

static void as_rounded_rect(cairo_t *cr, gdouble x, gdouble y, gdouble w, gdouble h, gdouble r)
{
    r = MIN(r, MIN(w, h) / 2.0);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2.0, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, G_PI / 2.0);
    cairo_arc(cr, x + r, y + h - r, r, G_PI / 2.0, G_PI);
    cairo_arc(cr, x + r, y + r, r, G_PI, 3.0 * G_PI / 2.0);
    cairo_close_path(cr);
}

static void as_rgba(cairo_t *cr, const GdkRGBA *c, gdouble alpha)
{
    cairo_set_source_rgba(cr, c->red, c->green, c->blue, c->alpha * alpha);
}

static void as_hex(const GdkRGBA *c, gchar *buf, gsize len)
{
    g_snprintf(buf, len, "#%02x%02x%02x",
               (guint) CLAMP(c->red * 255.0 + 0.5, 0, 255),
               (guint) CLAMP(c->green * 255.0 + 0.5, 0, 255),
               (guint) CLAMP(c->blue * 255.0 + 0.5, 0, 255));
}

static PangoLayout *as_layout(GtkWidget *w, const gchar *text, gboolean markup, gdouble scale, gboolean bold)
{
    PangoLayout *layout = gtk_widget_create_pango_layout(w, NULL);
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

    if(markup)
        pango_layout_set_markup(layout, text, -1);
    else
        pango_layout_set_text(layout, text, -1);
    return layout;
}

/* draw text; xalign 0 left, 0.5 centre, 1 right of x; returns the width */
static gdouble as_text(cairo_t *cr, GtkWidget *w, const gchar *text, gboolean markup,
                       gdouble scale, gboolean bold, gdouble x, gdouble y_center, gdouble xalign)
{
    PangoLayout *layout = as_layout(w, text, markup, scale, bold);
    gint tw, th;

    pango_layout_get_pixel_size(layout, &tw, &th);
    cairo_move_to(cr, floor(x - tw * xalign), floor(y_center - th / 2.0));
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
    return (gdouble) tw;
}

static void as_lookup(GtkStyleContext *ctx, const char *name, const char *fallback_name,
                      guint32 rgb, GdkRGBA *out)
{
    if(name && gtk_style_context_lookup_color(ctx, name, out))
        return;
    if(fallback_name && gtk_style_context_lookup_color(ctx, fallback_name, out))
        return;
    out->red = ((rgb >> 16) & 0xff) / 255.0;
    out->green = ((rgb >> 8) & 0xff) / 255.0;
    out->blue = (rgb & 0xff) / 255.0;
    out->alpha = 1.0;
}

static void as_load_colors(GvrAudioSync *as)
{
    GtkStyleContext *ctx = gtk_widget_get_style_context(GTK_WIDGET(as));
    AsColors *c = &as->colors;

    as_lookup(ctx, "bg-color", "theme_bg_color", 0x27282f, &c->bg);
    as_lookup(ctx, "panel-color", "theme_base_color", 0x2d2e36, &c->panel);
    as_lookup(ctx, "raised-color", NULL, 0x35363e, &c->raised);
    as_lookup(ctx, "border-color", "borders", 0x323540, &c->border);
    as_lookup(ctx, "text-color", "theme_fg_color", 0xeeeeee, &c->text);
    as_lookup(ctx, "text-muted", "insensitive_fg_color", 0x858999, &c->muted);
    as_lookup(ctx, "select-color", "theme_selected_bg_color", 0x5a6d8c, &c->select);
    as_lookup(ctx, "audio-sync-playhead-color", "playing-color", 0xff8400, &c->playhead);
    as_lookup(ctx, "audio-sync-original-color", NULL, 0x7f9cc8, &c->original);
    as_lookup(ctx, "audio-sync-wav-color", NULL, 0xa77bf3, &c->wav);
    as_lookup(ctx, "audio-sync-wav-playhead-color", NULL, 0xe4c9ff, &c->wav_head);
    as_lookup(ctx, "audio-sync-fx-color", NULL, 0x00d1e6, &c->fx);
    as_lookup(ctx, "audio-sync-kick-color", "autofx-transient", 0xff5a4f, &c->kick);
    as_lookup(ctx, "audio-sync-snare-color", "autofx-mid", 0xd6b545, &c->snare);
    as_lookup(ctx, "audio-sync-hat-color", "autofx-high", 0x48a8ff, &c->hat);
    c->valid = TRUE;
}

static void as_invalidate(GvrAudioSync *as)
{
    as->layer_dirty = TRUE;
    if(as->canvas)
        gtk_widget_queue_draw(as->canvas);
}

/* ---------------------------------------------------------------------- */
/* peaks                                                                   */

static void as_level_free(AsLevel *lv)
{
    g_free(lv->data);
    memset(lv, 0, sizeof(*lv));
}

static void as_lane_reset(AsLane *lane)
{
    /* max_density describes the source and survives a reset */
    as_level_free(&lane->level[0]);
    as_level_free(&lane->level[1]);
    lane->have_generation = FALSE;
    lane->generation = 0;
    lane->status = GVR_AUDIO_SYNC_PEAKS_NONE;
    lane->req_from = lane->req_to = lane->req_buckets = 0;
    lane->req_time = 0;
    lane->unavail_until = 0;
    lane->unavail_backoff_ms = 0;
}

static gboolean as_lane_has_data(const AsLane *lane)
{
    return lane->level[0].n > 0 || lane->level[1].n > 0;
}

/* extent of a lane in lane units, FALSE when there is nothing to show */
static gboolean as_lane_extent(const GvrAudioSync *as, gint lane, gdouble *lo, gdouble *hi)
{
    if(!as->valid || as->st.sample_id <= 0)
        return FALSE;

    if(lane == GVR_AUDIO_SYNC_LANE_ORIGINAL) {
        *lo = as_full_lo(as);
        *hi = as_full_hi(as);
        return TRUE;
    }
    if(!as_has_wav(as))
        return FALSE;
    *lo = 0.0;
    *hi = (gdouble) as->st.wav_length_ms;
    return as->st.wav_length_ms > 0;
}

static gboolean as_level_get(const AsLevel *lv, gdouble u0, gdouble u1, gdouble *mn, gdouble *mx)
{
    const gdouble bw = (lv->end - lv->from) / (gdouble) lv->n;
    gdouble b0, b1;
    gint i0, i1;
    gdouble lo = 1.0, hi = -1.0;

    if(lv->n == 0 || bw <= 0.0 || u1 <= lv->from || u0 >= lv->end)
        return FALSE;

    b0 = (u0 - lv->from) / bw;
    b1 = (u1 - lv->from) / bw;

    if(b1 - b0 >= 1.0) {
        i0 = (gint) floor(b0);
        i1 = (gint) ceil(b1) - 1;
        i0 = CLAMP(i0, 0, (gint) lv->n - 1);
        i1 = CLAMP(i1, 0, (gint) lv->n - 1);
        for(gint i = i0; i <= i1; i++) {
            const gdouble a = lv->data[2 * i] / 127.0;
            const gdouble b = lv->data[2 * i + 1] / 127.0;
            if(a < lo) lo = a;
            if(b > hi) hi = b;
        }
    }
    else {
        /* deeper than the data: interpolate between bucket centres */
        const gdouble c = (b0 + b1) * 0.5 - 0.5;
        gint i = (gint) floor(c);
        gdouble t = c - i;
        gint j;

        if(i < 0) { i = 0; t = 0.0; }
        if(i >= (gint) lv->n - 1) { i = (gint) lv->n - 1; t = 0.0; }
        j = MIN(i + 1, (gint) lv->n - 1);
        lo = (lv->data[2 * i] * (1.0 - t) + lv->data[2 * j] * t) / 127.0;
        hi = (lv->data[2 * i + 1] * (1.0 - t) + lv->data[2 * j + 1] * t) / 127.0;
    }

    if(hi < lo) {
        const gdouble s = lo;
        lo = hi;
        hi = s;
    }
    *mn = lo;
    *mx = hi;
    return TRUE;
}

static gboolean as_lane_get(const AsLane *lane, gdouble u0, gdouble u1, gdouble *mn, gdouble *mx)
{
    const AsLevel *d = &lane->level[AS_LEVEL_DETAIL];

    if(d->n > 0 && u0 >= d->from && u1 <= d->end) {
        const AsLevel *o = &lane->level[AS_LEVEL_OVERVIEW];
        const gdouble dd = d->n / MAX(1e-9, d->end - d->from);
        const gdouble od = o->n > 0 ? o->n / MAX(1e-9, o->end - o->from) : 0.0;
        if(dd >= od && as_level_get(d, u0, u1, mn, mx))
            return TRUE;
    }
    if(as_level_get(&lane->level[AS_LEVEL_OVERVIEW], u0, u1, mn, mx))
        return TRUE;
    return as_level_get(d, u0, u1, mn, mx);
}

static gdouble as_lane_gain(const AsLane *lane)
{
    gdouble peak = lane->level[AS_LEVEL_OVERVIEW].n > 0 ? lane->level[AS_LEVEL_OVERVIEW].peak
                                                         : lane->level[AS_LEVEL_DETAIL].peak;
    if(peak <= 0.02)
        return 1.0;
    return CLAMP(0.94 / peak, 1.0, 4.0);
}

static gdouble as_canvas_px(const GvrAudioSync *as, gdouble *scale_out)
{
    gint w = as->canvas ? gtk_widget_get_allocated_width(as->canvas) : 0;
    const gdouble scale = MAX(1.0, as->device_scale);

    if(w <= 1)
        w = 720;
    if(scale_out)
        *scale_out = scale;
    return (gdouble) w * scale;
}

static void as_request(GvrAudioSync *as, gint lane_id, gint from, gint to, gint buckets)
{
    AsLane *lane = &as->lanes[lane_id];
    const gint64 now = g_get_monotonic_time();

    /* frame ranges are inclusive: a one frame sample asks for from == to */
    if(to < from || (to == from && lane_id != GVR_AUDIO_SYNC_LANE_ORIGINAL) || buckets <= 0)
        return;
    if(lane->req_from == from && lane->req_to == to && lane->req_buckets == buckets &&
       now - lane->req_time < AS_REREQUEST_USEC)
        return;

    lane->req_from = from;
    lane->req_to = to;
    lane->req_buckets = buckets;
    lane->req_time = now;

    if(!as_lane_has_data(lane) && lane->status == GVR_AUDIO_SYNC_PEAKS_NONE) {
        lane->status = GVR_AUDIO_SYNC_PEAKS_LOADING;
        as_invalidate(as);
    }

    g_signal_emit(as, as_signals[SIGNAL_PEAKS_REQUESTED], 0, lane_id, from, to, buckets);
}

static gboolean as_level_covers(const AsLevel *lv, gdouble lo, gdouble hi, gdouble density)
{
    if(lv->n == 0)
        return FALSE;
    if(lo < lv->from - 1e-6 || hi > lv->end + 1e-6)
        return FALSE;
    return lv->n / MAX(1e-9, lv->end - lv->from) >= density;
}

/* the finest density one request can bring for a span: px_per_unit,
 * unless the bucket limit caps it */
static gdouble as_reachable_density(gdouble span, gdouble px_per_unit)
{
    return MIN(px_per_unit, (gdouble) AS_MAX_BUCKETS / MAX(1e-9, span));
}

/* FALSE while an UNAVAILABLE lane waits for its next attempt */
static gboolean as_lane_may_ask(const AsLane *lane, gint64 now)
{
    return lane->status != GVR_AUDIO_SYNC_PEAKS_UNAVAILABLE || now >= lane->unavail_until;
}

static void as_check_lane(GvrAudioSync *as, gint lane_id, gdouble px_per_frame)
{
    AsLane *lane = &as->lanes[lane_id];
    const gboolean frames = (lane_id == GVR_AUDIO_SYNC_LANE_ORIGINAL);
    const gdouble px_per_unit = MIN(frames ? px_per_frame : px_per_frame / as_ms_per_frame(as),
                                    lane->max_density);
    gdouble ext_lo = 0.0, ext_hi = 0.0;
    gdouble vis_lo, vis_hi, span, need, margin;
    gint ov_buckets;
    const AsLevel *ov = &lane->level[AS_LEVEL_OVERVIEW];

    if(!as_lane_may_ask(lane, g_get_monotonic_time()))
        return;

    if(frames) {
        if(!as_lane_extent(as, lane_id, &ext_lo, &ext_hi))
            return;
        vis_lo = as->view_lo;
        vis_hi = as->view_hi;
    }
    else {
        if(!as_has_wav(as) || as->st.sample_id <= 0)
            return;
        vis_lo = as_frame_to_wav_ms(as, as->view_lo);
        vis_hi = as_frame_to_wav_ms(as, as->view_hi);
        if(!as_lane_extent(as, lane_id, &ext_lo, &ext_hi)) {
            /* length unknown: ask for what is on screen */
            vis_lo = MAX(0.0, vis_lo);
            if(vis_hi <= vis_lo)
                return;
            need = as_reachable_density(vis_hi - vis_lo, px_per_unit) * 0.75;
            if(!as_level_covers(&lane->level[AS_LEVEL_DETAIL], vis_lo, vis_hi, need) &&
               !as_level_covers(ov, vis_lo, vis_hi, need))
                as_request(as, lane_id, (gint) floor(vis_lo), (gint) ceil(vis_hi),
                           CLAMP((gint) ceil((vis_hi - vis_lo) * px_per_unit), 64, AS_MAX_BUCKETS));
            return;
        }
    }

    /* overview of the whole lane first */
    if(ov->n == 0) {
        span = ext_hi - ext_lo;
        ov_buckets = (gint) (span * lane->max_density);
        ov_buckets = CLAMP(ov_buckets, 256, AS_MAX_BUCKETS);
        as_request(as, lane_id, (gint) floor(ext_lo), frames ? (gint) ext_hi - 1 : (gint) ceil(ext_hi), ov_buckets);
        return;
    }

    /* then detail for the visible part when the overview is too coarse */
    vis_lo = MAX(vis_lo, ext_lo);
    vis_hi = MIN(vis_hi, ext_hi);
    if(vis_hi <= vis_lo)
        return;
    span = vis_hi - vis_lo;
    need = as_reachable_density(span, px_per_unit) * 0.75;
    if(as_level_covers(ov, vis_lo, vis_hi, need) ||
       as_level_covers(&lane->level[AS_LEVEL_DETAIL], vis_lo, vis_hi, need))
        return;
    if(ov->n >= AS_MAX_BUCKETS && (ov->end - ov->from) <= span * 1.01)
        return;
    if(ov->n / MAX(1e-9, ov->end - ov->from) >= lane->max_density * 0.98)
        return;

    /* half a view either side for panning, less when the bucket limit
     * would otherwise thin out the visible part */
    margin = MIN(span * 0.5, MAX(0.0, ((gdouble) AS_MAX_BUCKETS / MAX(1e-9, px_per_unit) - span) * 0.5));
    vis_lo = MAX(ext_lo, vis_lo - margin);
    vis_hi = MIN(ext_hi, vis_hi + margin);
    {
        const gint buckets = CLAMP((gint) ceil((vis_hi - vis_lo) * px_per_unit), 64, AS_MAX_BUCKETS);
        const gint from = (gint) floor(vis_lo);
        const gint to = frames ? MAX(from, (gint) ceil(vis_hi) - 1) : (gint) ceil(vis_hi);
        as_request(as, lane_id, from, to, buckets);
    }
}

static gboolean as_peaks_check(gpointer data);

static gboolean as_peaks_checkable(GvrAudioSync *as)
{
    /* a hidden page asks for nothing; mapping it checks again */
    return gtk_widget_get_mapped(GTK_WIDGET(as));
}

static void as_cancel_peaks_check(GvrAudioSync *as)
{
    if(as->peaks_check_id) {
        g_source_remove(as->peaks_check_id);
        as->peaks_check_id = 0;
    }
}

/* a check no later than due; an earlier pending check is kept */
static void as_schedule_peaks_check_at(GvrAudioSync *as, gint64 due)
{
    const gint64 now = g_get_monotonic_time();

    if(!as_peaks_checkable(as)) {
        as_cancel_peaks_check(as);
        return;
    }
    if(as->peaks_check_id) {
        if(as->peaks_check_due <= due)
            return;
        g_source_remove(as->peaks_check_id);
    }
    as->peaks_check_due = due;
    as->peaks_check_id = g_timeout_add((guint) CLAMP((due - now) / 1000, 0, AS_UNAVAIL_RETRY_MAX_MS),
                                       as_peaks_check, as);
}

/* settles for AS_PEAKS_CHECK_MS after the last call */
static void as_schedule_peaks_check(GvrAudioSync *as)
{
    as_cancel_peaks_check(as);
    as_schedule_peaks_check_at(as, g_get_monotonic_time() + (gint64) AS_PEAKS_CHECK_MS * 1000);
}

static gboolean as_peaks_check(gpointer data)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(data);
    gdouble scale = 1.0;
    const gdouble px = as_canvas_px(as, &scale);
    const gdouble px_per_frame = px / MAX(1e-6, as->view_hi - as->view_lo);

    as->peaks_check_id = 0;
    if(!as->valid || as->st.sample_id <= 0 || !as_peaks_checkable(as))
        return G_SOURCE_REMOVE;

    as_check_lane(as, GVR_AUDIO_SYNC_LANE_ORIGINAL, px_per_frame);
    as_check_lane(as, GVR_AUDIO_SYNC_LANE_WAV, px_per_frame);

    /* wake up for a lane that waits to be asked again */
    for(gint i = 0; i < GVR_AUDIO_SYNC_LANES; i++) {
        const AsLane *lane = &as->lanes[i];
        if(lane->status == GVR_AUDIO_SYNC_PEAKS_UNAVAILABLE && lane->unavail_until > g_get_monotonic_time())
            as_schedule_peaks_check_at(as, lane->unavail_until);
    }
    return G_SOURCE_REMOVE;
}

void gvr_audio_sync_set_peaks(GvrAudioSync *as, gint lane_id, guint generation,
                              const gint8 *peaks, guint n, gint from, gint to)
{
    AsLane *lane;
    AsLevel *lv;
    gdouble ext_lo = 0.0, ext_hi = 0.0;
    gdouble end;
    gint level = AS_LEVEL_DETAIL;
    gdouble peak = 0.0;
    gboolean new_generation = FALSE;

    g_return_if_fail(GVR_IS_AUDIO_SYNC(as));
    if(lane_id < 0 || lane_id >= GVR_AUDIO_SYNC_LANES || !peaks || n == 0 || to < from ||
       (to == from && lane_id != GVR_AUDIO_SYNC_LANE_ORIGINAL))
        return;

    lane = &as->lanes[lane_id];

    if(lane->have_generation && lane->generation != generation) {
        as_level_free(&lane->level[0]);
        as_level_free(&lane->level[1]);
        new_generation = TRUE;
    }
    lane->generation = generation;
    lane->have_generation = TRUE;

    /* frame ranges are inclusive, millisecond ranges are not */
    end = (lane_id == GVR_AUDIO_SYNC_LANE_ORIGINAL) ? (gdouble) to + 1.0 : (gdouble) to;

    /* without a known extent a reply is what was on screen: detail, so
     * the overview of the whole lane is still asked for once the length
     * is known */
    if(as_lane_extent(as, lane_id, &ext_lo, &ext_hi)) {
        const gdouble tol = (ext_hi - ext_lo) * 0.002 + 1.0;
        if((gdouble) from <= ext_lo + tol && end >= ext_hi - tol)
            level = AS_LEVEL_OVERVIEW;
    }

    lv = &lane->level[level];
    as_level_free(lv);
    lv->data = g_new(gint8, n * 2);
    memcpy(lv->data, peaks, n * 2);
    lv->n = n;
    lv->from = (gdouble) from;
    lv->end = end;
    for(guint i = 0; i < n * 2; i++) {
        const gdouble a = fabs(peaks[i] / 127.0);
        if(a > peak)
            peak = a;
    }
    lv->peak = MIN(1.0, peak);

    if(level == AS_LEVEL_OVERVIEW) {
        /* a finer overview makes an older detail level pointless */
        const AsLevel *d = &lane->level[AS_LEVEL_DETAIL];
        if(d->n > 0 && d->n / MAX(1e-9, d->end - d->from) <= lv->n / MAX(1e-9, lv->end - lv->from))
            as_level_free(&lane->level[AS_LEVEL_DETAIL]);
    }

    lane->status = GVR_AUDIO_SYNC_PEAKS_NONE;
    lane->unavail_until = 0;
    lane->unavail_backoff_ms = 0;
    /* the answer to the outstanding request keeps that request from going
     * out again; anything else lets the next check ask afresh */
    if(new_generation || from > lane->req_from || to < lane->req_to)
        lane->req_time = 0;
    as_invalidate(as);
    as_schedule_peaks_check(as);
}

void gvr_audio_sync_clear_peaks(GvrAudioSync *as, gint lane_id)
{
    g_return_if_fail(GVR_IS_AUDIO_SYNC(as));
    if(lane_id < 0 || lane_id >= GVR_AUDIO_SYNC_LANES)
        return;
    as_lane_reset(&as->lanes[lane_id]);
    as_invalidate(as);
    as_schedule_peaks_check(as);
}

void gvr_audio_sync_set_lane_resolution(GvrAudioSync *as, gint lane_id, gdouble buckets_per_unit)
{
    g_return_if_fail(GVR_IS_AUDIO_SYNC(as));
    if(lane_id < 0 || lane_id >= GVR_AUDIO_SYNC_LANES || buckets_per_unit <= 0.0)
        return;
    as->lanes[lane_id].max_density = buckets_per_unit;
    as_schedule_peaks_check(as);
}

void gvr_audio_sync_set_peaks_status(GvrAudioSync *as, gint lane_id, gint status)
{
    AsLane *lane;

    g_return_if_fail(GVR_IS_AUDIO_SYNC(as));
    if(lane_id < 0 || lane_id >= GVR_AUDIO_SYNC_LANES)
        return;
    lane = &as->lanes[lane_id];
    if(status == GVR_AUDIO_SYNC_PEAKS_UNAVAILABLE) {
        /* ask again later, less often each time */
        lane->unavail_backoff_ms = lane->unavail_backoff_ms > 0
                                 ? MIN(AS_UNAVAIL_RETRY_MAX_MS, lane->unavail_backoff_ms * 2)
                                 : AS_UNAVAIL_RETRY_MIN_MS;
        lane->unavail_until = g_get_monotonic_time() + (gint64) lane->unavail_backoff_ms * 1000;
        lane->req_time = 0;
        as_schedule_peaks_check_at(as, lane->unavail_until);
    }
    else if(status == GVR_AUDIO_SYNC_PEAKS_NONE) {
        /* the source gave up on a pending request: ask again */
        lane->req_time = 0;
        lane->unavail_until = 0;
        lane->unavail_backoff_ms = 0;
        as_schedule_peaks_check(as);
    }
    if(lane->status == status)
        return;
    lane->status = status;
    as_invalidate(as);
}

/* ---------------------------------------------------------------------- */
/* view                                                                    */

static void as_view_clamp(GvrAudioSync *as)
{
    const gdouble lo = as_full_lo(as);
    const gdouble hi = as_full_hi(as);
    const gdouble full = hi - lo;
    gdouble span = as->view_hi - as->view_lo;

    span = CLAMP(span, MIN(AS_MIN_VIEW_FRAMES, full), full);
    if(as->view_lo < lo)
        as->view_lo = lo;
    if(as->view_lo + span > hi)
        as->view_lo = hi - span;
    as->view_hi = as->view_lo + span;
}

static void as_view_fit(GvrAudioSync *as)
{
    as->view_lo = as_full_lo(as);
    as->view_hi = as_full_hi(as);
    as_invalidate(as);
    as_schedule_peaks_check(as);
}

static void as_zoom(GvrAudioSync *as, gdouble factor, gdouble around)
{
    const gdouble old_span = as->view_hi - as->view_lo;
    gdouble span = old_span * factor;
    const gdouble full = as_full_hi(as) - as_full_lo(as);
    const gdouble rel = (around - as->view_lo) / MAX(1e-9, old_span);

    span = CLAMP(span, MIN(AS_MIN_VIEW_FRAMES, full), full);
    if(fabs(span - old_span) < 1e-9)
        return;
    as->view_lo = around - rel * span;
    as->view_hi = as->view_lo + span;
    as_view_clamp(as);
    as_invalidate(as);
    as_schedule_peaks_check(as);
}

static void as_pan(GvrAudioSync *as, gdouble frames)
{
    const gdouble span = as->view_hi - as->view_lo;

    as->view_lo += frames;
    as->view_hi = as->view_lo + span;
    as_view_clamp(as);
    as_invalidate(as);
    as_schedule_peaks_check(as);
}

/* ---------------------------------------------------------------------- */
/* anchor edits                                                            */

static void as_emit_anchor(GvrAudioSync *as, gboolean final)
{
    g_signal_emit(as, as_signals[SIGNAL_ANCHOR_CHANGED], 0,
                  as->edit_video_anchor, as->edit_wav_ms, final);
}

static void as_begin_edit(GvrAudioSync *as)
{
    if(!as->edit_active) {
        as->edit_video_anchor = as_video_anchor(as);
        as->edit_wav_ms = as_wav_anchor(as);
        as->edit_active = TRUE;
    }
}

static void as_finish_edit(GvrAudioSync *as, gboolean send)
{
    as->edit_active = FALSE;
    if(send) {
        as->hold_until = g_get_monotonic_time() + AS_HOLD_USEC;
        as_emit_anchor(as, TRUE);
    }
    as_invalidate(as);
    as_schedule_peaks_check(as);
}

static gboolean as_nudge_commit(gpointer data)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(data);

    as->nudge_timer = 0;
    if(as->edit_active && as->drag == AS_DRAG_NONE)
        as_finish_edit(as, TRUE);
    return G_SOURCE_REMOVE;
}

/* positive ms moves the WAV earlier against the video */
static void as_nudge_ms(GvrAudioSync *as, gdouble ms)
{
    gint next;

    if(!as_has_wav(as) || as->drag != AS_DRAG_NONE)
        return;

    as_begin_edit(as);
    next = as_clamp_wav_ms(as, (gdouble) as->edit_wav_ms + ms);
    if(next != as->edit_wav_ms) {
        as->edit_wav_ms = next;
        as_emit_anchor(as, FALSE);
        as_invalidate(as);
    }
    if(as->nudge_timer)
        g_source_remove(as->nudge_timer);
    as->nudge_timer = g_timeout_add(AS_NUDGE_COMMIT_MS, as_nudge_commit, as);
}

static void as_nudge_clicked(GtkButton *button, gpointer data)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(data);
    const gint which = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "as-nudge"));

    switch(which) {
        case 0: as_nudge_ms(as, -as_ms_per_frame(as)); break;
        case 1: as_nudge_ms(as, -10.0); break;
        case 2: as_nudge_ms(as, 10.0); break;
        case 3: as_nudge_ms(as, as_ms_per_frame(as)); break;
        default: break;
    }
}

/* ---------------------------------------------------------------------- */
/* drawing: static layer                                                   */

typedef struct {
    gdouble x;
    gdouble mn;
    gdouble mx;
} AsCol;

/* fill the waveform envelope of a run of columns */
static void as_fill_run(cairo_t *cr, const AsCol *cols, gint n, gdouble cy, gdouble hh)
{
    if(n <= 0)
        return;
    cairo_move_to(cr, cols[0].x, cy - cols[0].mx * hh);
    for(gint i = 1; i < n; i++)
        cairo_line_to(cr, cols[i].x, cy - cols[i].mx * hh);
    if(n == 1)
        cairo_line_to(cr, cols[0].x + 1.0, cy - cols[0].mx * hh);
    for(gint i = n - 1; i >= 0; i--)
        cairo_line_to(cr, cols[i].x + (n == 1 ? 1.0 : 0.0), cy - cols[i].mn * hh);
    cairo_close_path(cr);
}

/*
 * Build the envelope path of a lane.  map converts a column [f0, f1) in
 * frames to a range in lane units; it returns FALSE where the lane has no
 * audio (outside the WAV, past its end without loop).
 */
typedef gboolean (*AsMapFn)(const GvrAudioSync *as, gdouble f0, gdouble f1, gdouble *u0, gdouble *u1);

static gboolean as_map_original(const GvrAudioSync *as, gdouble f0, gdouble f1, gdouble *u0, gdouble *u1)
{
    if(f1 <= as_full_lo(as) || f0 >= as_full_hi(as))
        return FALSE;
    *u0 = f0;
    *u1 = f1;
    return TRUE;
}

static gboolean as_map_wav(const GvrAudioSync *as, gdouble f0, gdouble f1, gdouble *u0, gdouble *u1)
{
    const gdouble len = (gdouble) as->st.wav_length_ms;
    gdouble t0 = as_frame_to_wav_ms(as, f0);
    gdouble t1 = as_frame_to_wav_ms(as, f1);

    if(t1 <= 0.0)
        return FALSE;
    if(len > 0.0) {
        if(t0 >= len) {
            if(!as->st.wav_loop)
                return FALSE;
            {
                const gdouble k = floor(t0 / len);
                t0 -= k * len;
                t1 -= k * len;
            }
        }
        if(t1 > len)
            t1 = len;
    }
    *u0 = MAX(0.0, t0);
    *u1 = MAX(*u0 + 1e-3, t1);
    return TRUE;
}

static void as_lane_path(GvrAudioSync *as, cairo_t *cr, const AsGeom *g, const AsLane *lane, AsMapFn map,
                         gdouble cy, gdouble hh, gdouble step)
{
    const gint ncols = (gint) ceil((g->x1 - g->x0) / step) + 1;
    AsCol *cols = g_new(AsCol, ncols);
    const gdouble gain = as_lane_gain(lane);
    gint run = 0;

    for(gint i = 0; i < ncols; i++) {
        const gdouble x = g->x0 + i * step;
        const gdouble f0 = as_x2f(as, g, x);
        const gdouble f1 = as_x2f(as, g, x + step);
        gdouble u0, u1, mn, mx;

        if(map(as, f0, f1, &u0, &u1) && as_lane_get(lane, u0, u1, &mn, &mx)) {
            mn = CLAMP(mn * gain, -1.0, 1.0);
            mx = CLAMP(mx * gain, -1.0, 1.0);
            /* keep silence visible as a hairline */
            if(mx - mn < 1.0 / hh) {
                const gdouble mid = (mx + mn) * 0.5;
                mn = mid - 0.5 / hh;
                mx = mid + 0.5 / hh;
            }
            cols[run].x = x;
            cols[run].mn = mn;
            cols[run].mx = mx;
            run++;
        }
        else if(run > 0) {
            as_fill_run(cr, cols, run, cy, hh);
            run = 0;
        }
    }
    if(run > 0)
        as_fill_run(cr, cols, run, cy, hh);
    g_free(cols);
}

/* fill the envelope path within x0..x1 */
static void as_fill_wave(cairo_t *cr, cairo_path_t *wave, const GdkRGBA *c, gdouble x0, gdouble x1,
                         gdouble y, gdouble h, gdouble alpha)
{
    const gdouble cy = y + h / 2.0;
    cairo_pattern_t *p;

    if(x1 <= x0)
        return;

    p = cairo_pattern_create_linear(0, y, 0, y + h);
    cairo_pattern_add_color_stop_rgba(p, 0.0, MIN(1.0, c->red * 1.25), MIN(1.0, c->green * 1.25), MIN(1.0, c->blue * 1.25), 0.95 * alpha);
    cairo_pattern_add_color_stop_rgba(p, 0.5, c->red * 0.85, c->green * 0.85, c->blue * 0.85, 0.90 * alpha);
    cairo_pattern_add_color_stop_rgba(p, 1.0, MIN(1.0, c->red * 1.25), MIN(1.0, c->green * 1.25), MIN(1.0, c->blue * 1.25), 0.95 * alpha);

    cairo_save(cr);
    cairo_new_path(cr);
    cairo_rectangle(cr, x0, y, x1 - x0, h);
    cairo_clip(cr);
    cairo_append_path(cr, wave);
    cairo_set_source(cr, p);
    cairo_fill(cr);
    /* bright zero crossing line through the body */
    cairo_set_source_rgba(cr, MIN(1.0, c->red * 1.3), MIN(1.0, c->green * 1.3), MIN(1.0, c->blue * 1.3), 0.35 * alpha);
    cairo_rectangle(cr, x0, floor(cy), x1 - x0, 1.0);
    cairo_fill(cr);
    cairo_restore(cr);
    cairo_pattern_destroy(p);
}

static cairo_path_t *as_build_wave(GvrAudioSync *as, cairo_t *cr, const AsGeom *g, const AsLane *lane, AsMapFn map,
                                   gdouble cy, gdouble hh, gdouble step)
{
    cairo_path_t *path;

    cairo_new_path(cr);
    as_lane_path(as, cr, g, lane, map, cy, hh, step);
    path = cairo_copy_path(cr);
    cairo_new_path(cr);
    return path;
}

static void as_lane_tag(GvrAudioSync *as, cairo_t *cr, gdouble x, gdouble y, const gchar *markup,
                        const GdkRGBA *accent)
{
    PangoLayout *layout = as_layout(as->canvas, markup, TRUE, 0.72, TRUE);
    gint tw, th;

    pango_layout_get_pixel_size(layout, &tw, &th);
    as_rounded_rect(cr, x, y, tw + 14.0, th + 4.0, 3.0);
    cairo_set_source_rgba(cr, as->colors.bg.red, as->colors.bg.green, as->colors.bg.blue, 0.82);
    cairo_fill(cr);
    as_rgba(cr, accent, 1.0);
    cairo_rectangle(cr, x + 3.0, y + 3.0, 2.0, th - 2.0);
    cairo_fill(cr);
    as_rgba(cr, &as->colors.text, 0.86);
    cairo_move_to(cr, x + 9.0, y + 2.0);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
}

static void as_lane_message(GvrAudioSync *as, cairo_t *cr, const AsGeom *g, gdouble y, gdouble h, const gchar *text)
{
    as_rgba(cr, &as->colors.muted, 0.95);
    as_text(cr, as->canvas, text, FALSE, 0.86, FALSE, (g->x0 + g->x1) / 2.0, y + h / 2.0, 0.5);
}

static gdouble as_ruler_step(const GvrAudioSync *as, gdouble px_per_frame, gboolean *with_frames)
{
    const gdouble fps = as_fps(as);
    static const gdouble frame_steps[] = { 1, 2, 3, 5, 6, 10, 12, 15 };
    static const gdouble sec_steps[] = { 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1800, 3600 };

    const gint nominal = MAX(1, (gint) floor(fps + 0.5));

    /* frame steps that divide a second, so labels stay on round values */
    for(guint i = 0; i < G_N_ELEMENTS(frame_steps); i++) {
        if(frame_steps[i] < fps && nominal % (gint) frame_steps[i] == 0 &&
           frame_steps[i] * px_per_frame >= 72.0) {
            *with_frames = TRUE;
            return frame_steps[i];
        }
    }
    for(guint i = 0; i < G_N_ELEMENTS(sec_steps); i++) {
        if(sec_steps[i] * fps * px_per_frame >= 72.0) {
            *with_frames = FALSE;
            return sec_steps[i] * fps;
        }
    }
    *with_frames = FALSE;
    return 3600.0 * fps;
}

static void as_draw_ruler(GvrAudioSync *as, cairo_t *cr, const AsGeom *g)
{
    const AsColors *c = &as->colors;
    const gdouble px_per_frame = (g->x1 - g->x0) / MAX(1e-6, as->view_hi - as->view_lo);
    gboolean with_frames = FALSE;
    const gdouble step = as_ruler_step(as, px_per_frame, &with_frames);
    const gdouble minor = (step * px_per_frame >= 140.0) ? step / 10.0 : step / 5.0;
    const gdouble base = as_full_lo(as);
    const gdouble yb = g->ruler_y + g->ruler_h;
    cairo_pattern_t *p;
    gchar buf[48];

    p = cairo_pattern_create_linear(0, g->ruler_y, 0, yb);
    cairo_pattern_add_color_stop_rgb(p, 0.0, c->raised.red * 1.08, c->raised.green * 1.08, c->raised.blue * 1.08);
    cairo_pattern_add_color_stop_rgb(p, 1.0, c->raised.red * 0.92, c->raised.green * 0.92, c->raised.blue * 0.92);
    cairo_set_source(cr, p);
    cairo_rectangle(cr, g->x0, g->ruler_y, g->x1 - g->x0, g->ruler_h);
    cairo_fill(cr);
    cairo_pattern_destroy(p);

    as_rgba(cr, &c->border, 1.0);
    cairo_rectangle(cr, g->x0, yb - 1.0, g->x1 - g->x0, 1.0);
    cairo_fill(cr);

    if(!as->valid || as->st.sample_id <= 0)
        return;

    /* loop sub-range */
    if(as->st.marker_in >= 0 && as->st.marker_out > as->st.marker_in &&
       (as->st.marker_in > as->st.range_start || as->st.marker_out < as->st.range_end)) {
        const gdouble xa = as_f2x(as, g, as->st.marker_in);
        const gdouble xb = as_f2x(as, g, as->st.marker_out + 1.0);
        as_rgba(cr, &c->select, 0.95);
        cairo_rectangle(cr, xa, yb - 4.0, xb - xa, 3.0);
        cairo_fill(cr);
        cairo_rectangle(cr, xa, yb - 9.0, 1.5, 8.0);
        cairo_rectangle(cr, xb - 1.5, yb - 9.0, 1.5, 8.0);
        cairo_fill(cr);
    }

    /* ticks are placed on sample-relative time */
    {
        const gdouble first = floor((as->view_lo - base) / minor) * minor;
        for(gdouble rel = first; base + rel <= as->view_hi + minor; rel += minor) {
            const gdouble x = floor(as_f2x(as, g, base + rel)) + 0.5;
            const gboolean major = fabs(remainder(rel, step)) < minor * 0.25;

            if(x < g->x0 - 1.0 || x > g->x1 + 1.0)
                continue;
            as_rgba(cr, &c->muted, major ? 0.85 : 0.40);
            cairo_set_line_width(cr, 1.0);
            cairo_move_to(cr, x, yb - (major ? 9.0 : 4.0));
            cairo_line_to(cr, x, yb - 1.0);
            cairo_stroke(cr);

            if(major) {
                as_format_tc(as, rel, with_frames, buf, sizeof(buf));
                as_rgba(cr, &c->text, 0.70);
                as_text(cr, as->canvas, buf, FALSE, 0.70, FALSE, x + 3.0, g->ruler_y + 8.0, 0.0);
            }
        }
    }
}

static void as_draw_lane_bg(GvrAudioSync *as, cairo_t *cr, const AsGeom *g, gdouble y, gdouble h)
{
    const AsColors *c = &as->colors;
    const gdouble cy = y + h / 2.0;

    as_rgba(cr, &c->panel, 1.0);
    cairo_rectangle(cr, g->x0, y, g->x1 - g->x0, h);
    cairo_fill(cr);

    /* -6 dB guides and the centre line */
    as_rgba(cr, &c->border, 0.9);
    cairo_set_line_width(cr, 1.0);
    cairo_move_to(cr, g->x0, floor(cy) + 0.5);
    cairo_line_to(cr, g->x1, floor(cy) + 0.5);
    cairo_stroke(cr);
    as_rgba(cr, &c->border, 0.45);
    cairo_move_to(cr, g->x0, floor(cy - h * 0.25) + 0.5);
    cairo_line_to(cr, g->x1, floor(cy - h * 0.25) + 0.5);
    cairo_move_to(cr, g->x0, floor(cy + h * 0.25) + 0.5);
    cairo_line_to(cr, g->x1, floor(cy + h * 0.25) + 0.5);
    cairo_stroke(cr);
}

static void as_shade_outside_loop(GvrAudioSync *as, cairo_t *cr, const AsGeom *g, gdouble y, gdouble h)
{
    gdouble xa, xb;

    if(!(as->st.marker_in >= 0 && as->st.marker_out > as->st.marker_in &&
         (as->st.marker_in > as->st.range_start || as->st.marker_out < as->st.range_end)))
        return;
    xa = as_f2x(as, g, as->st.marker_in);
    xb = as_f2x(as, g, as->st.marker_out + 1.0);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.28);
    if(xa > g->x0)
        cairo_rectangle(cr, g->x0, y, xa - g->x0, h);
    if(xb < g->x1)
        cairo_rectangle(cr, xb, y, g->x1 - xb, h);
    cairo_fill(cr);
}

static void as_draw_original(GvrAudioSync *as, cairo_t *cr, const AsGeom *g, gdouble step)
{
    const AsColors *c = &as->colors;
    const AsLane *lane = &as->lanes[GVR_AUDIO_SYNC_LANE_ORIGINAL];
    const gdouble y = g->orig_y, h = g->orig_h;
    const gdouble cy = y + h / 2.0, hh = h / 2.0 - 3.0;

    as_draw_lane_bg(as, cr, g, y, h);

    if(!as->valid || as->st.sample_id <= 0) {
        as_lane_tag(as, cr, g->x0 + 6.0, y + 4.0, "SAMPLE AUDIO", &c->original);
        return;
    }

    cairo_save(cr);
    cairo_rectangle(cr, g->x0, y, g->x1 - g->x0, h);
    cairo_clip(cr);

    if(as_lane_has_data(lane)) {
        const gdouble xs = as_has_wav(as) ? as_f2x(as, g, as_video_anchor(as)) : g->x1 + 1.0;

        cairo_path_t *wave = as_build_wave(as, cr, g, lane, as_map_original, cy, hh, step);

        /* audible part, then the part the WAV replaces after the switch */
        as_fill_wave(cr, wave, &c->original, g->x0, MIN(xs, g->x1), y, h, 1.0);
        as_fill_wave(cr, wave, &c->original, MAX(xs, g->x0), g->x1, y, h, 0.30);
        cairo_path_destroy(wave);
    }
    else {
        as_lane_message(as, cr, g, y, h,
                        lane->status == GVR_AUDIO_SYNC_PEAKS_UNAVAILABLE ? "Waveform not available"
                                                                         : "Loading waveform\342\200\246");
    }

    as_shade_outside_loop(as, cr, g, y, h);
    cairo_restore(cr);

    as_lane_tag(as, cr, g->x0 + 6.0, y + 4.0,
                as_has_wav(as) ? "SAMPLE AUDIO  <span weight=\"normal\">until switch</span>" : "SAMPLE AUDIO",
                &c->original);
}

static void as_draw_wav(GvrAudioSync *as, cairo_t *cr, const AsGeom *g, gdouble step)
{
    const AsColors *c = &as->colors;
    const AsLane *lane = &as->lanes[GVR_AUDIO_SYNC_LANE_WAV];
    const gdouble y = g->wav_y, h = g->wav_h;
    const gdouble cy = y + h / 2.0, hh = h / 2.0 - 3.0;
    const gdouble len = (gdouble) as->st.wav_length_ms;
    gchar tag[384];

    as_draw_lane_bg(as, cr, g, y, h);

    if(!as->valid || as->st.sample_id <= 0) {
        as_lane_tag(as, cr, g->x0 + 6.0, y + 4.0, "WAV", &c->wav);
        as_lane_message(as, cr, g, g->orig_y, g->wav_y + g->wav_h - g->orig_y, "No sample playing");
        return;
    }

    if(!as_has_wav(as)) {
        as_lane_tag(as, cr, g->x0 + 6.0, y + 4.0, "WAV", &c->wav);
        as_lane_message(as, cr, g, y, h,
                        "No WAV route \342\200\224 choose a WAV slot, then set Sample source to WAV profile");
        return;
    }

    cairo_save(cr);
    cairo_rectangle(cr, g->x0, y, g->x1 - g->x0, h);
    cairo_clip(cr);

    {
        const gdouble xs = as_f2x(as, g, as_video_anchor(as));
        const gdouble f_end = (len > 0.0) ? as_wav_ms_to_frame(as, len) : G_MAXDOUBLE;
        const gdouble xe = (len > 0.0) ? as_f2x(as, g, f_end) : g->x1 + 1.0;
        const gdouble xz = as_f2x(as, g, as_wav_ms_to_frame(as, 0.0));

        /* the WAV's own span, before the end */
        if(xe > xz) {
            as_rgba(cr, &c->wav, 0.06);
            cairo_rectangle(cr, MAX(g->x0, xz), y, MIN(g->x1, xe) - MAX(g->x0, xz), h);
            cairo_fill(cr);
        }

        if(as_lane_has_data(lane)) {
            cairo_path_t *wave = as_build_wave(as, cr, g, lane, as_map_wav, cy, hh, step);

            /* not heard: the sample's own audio plays before the switch */
            as_fill_wave(cr, wave, &c->wav, g->x0, MIN(xs, g->x1), y, h, 0.26);
            /* heard, first pass */
            as_fill_wave(cr, wave, &c->wav, MAX(g->x0, xs), MIN(g->x1, xe), y, h, 1.0);
            /* loop repeats */
            if(as->st.wav_loop)
                as_fill_wave(cr, wave, &c->wav, MAX(g->x0, MAX(xe, xs)), g->x1, y, h, 0.55);
            cairo_path_destroy(wave);
        }
        else {
            as_lane_message(as, cr, g, y, h,
                            lane->status == GVR_AUDIO_SYNC_PEAKS_UNAVAILABLE ? "Waveform not available"
                                                                             : "Loading waveform\342\200\246");
        }

        /* end of the WAV, or each loop boundary */
        if(len > 0.0) {
            if(!as->st.wav_loop) {
                if(xe < g->x1) {
                    const double dash[] = { 3.0, 3.0 };
                    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.22);
                    cairo_rectangle(cr, MAX(g->x0, xe), y, g->x1 - MAX(g->x0, xe), h);
                    cairo_fill(cr);
                    as_rgba(cr, &c->wav, 0.9);
                    cairo_set_line_width(cr, 1.0);
                    cairo_set_dash(cr, dash, 2, 0.0);
                    cairo_move_to(cr, floor(xe) + 0.5, y);
                    cairo_line_to(cr, floor(xe) + 0.5, y + h);
                    cairo_stroke(cr);
                    cairo_set_dash(cr, NULL, 0, 0.0);
                    as_rgba(cr, &c->wav, 0.95);
                    as_text(cr, as->canvas, "END", FALSE, 0.66, TRUE, xe + 4.0, y + h - 9.0, 0.0);
                }
            }
            else {
                const gdouble span_frames = len / as_ms_per_frame(as);
                if(span_frames * (g->x1 - g->x0) / MAX(1e-6, as->view_hi - as->view_lo) > 6.0) {
                    const gdouble k0 = ceil(as_frame_to_wav_ms(as, as->view_lo) / len);
                    const double dash[] = { 2.0, 3.0 };
                    as_rgba(cr, &c->wav, 0.6);
                    cairo_set_line_width(cr, 1.0);
                    cairo_set_dash(cr, dash, 2, 0.0);
                    for(gdouble k = MAX(1.0, k0); ; k += 1.0) {
                        const gdouble xl = as_f2x(as, g, as_wav_ms_to_frame(as, k * len));
                        if(xl > g->x1)
                            break;
                        cairo_move_to(cr, floor(xl) + 0.5, y);
                        cairo_line_to(cr, floor(xl) + 0.5, y + h);
                    }
                    cairo_stroke(cr);
                    cairo_set_dash(cr, NULL, 0, 0.0);
                }
            }
        }

        as_shade_outside_loop(as, cr, g, y, h);
    }
    cairo_restore(cr);

    {
        gchar len_txt[32] = "";
        gchar *esc = g_markup_escape_text(as->slot_title ? as->slot_title : "", -1);
        if(len > 0.0)
            as_format_ms((gint) len, len_txt, sizeof(len_txt));
        g_snprintf(tag, sizeof(tag), "WAV %d  <span weight=\"normal\">%s%s%s%s</span>%s",
                   as->st.profile,
                   esc,
                   esc[0] ? "  " : "",
                   len_txt,
                   as->st.wav_loop ? "  loop" : "",
                   as->slot_playable ? "" : "  <span foreground=\"#ff6b5e\">NOT PLAYABLE</span>");
        g_free(esc);
        as_lane_tag(as, cr, g->x0 + 6.0, y + 4.0, tag, &c->wav);
    }
}

static void as_draw_switch_handle(GvrAudioSync *as, cairo_t *cr, const AsGeom *g)
{
    const AsColors *c = &as->colors;
    const gdouble x = floor(as_f2x(as, g, as_video_anchor(as))) + 0.5;
    const gboolean active = as->drag == AS_DRAG_SWITCH;
    const gdouble top = g->orig_y;
    const gdouble bottom = g->wav_y + g->wav_h;

    if(!as_has_wav(as) || x < g->x0 - 8.0 || x > g->x1 + 8.0)
        return;

    as_rgba(cr, &c->wav, active ? 1.0 : 0.85);
    cairo_set_line_width(cr, active ? 2.0 : 1.0);
    cairo_move_to(cr, x, top);
    cairo_line_to(cr, x, bottom);
    cairo_stroke(cr);

    /* grip tab in the middle of the WAV lane, clear of the lane tag */
    const gdouble grip_y = floor(g->wav_y + g->wav_h / 2.0 - 9.0);
    as_rounded_rect(cr, x - 5.0, grip_y, 10.0, 18.0, 2.5);
    as_rgba(cr, &c->wav, active ? 1.0 : 0.92);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.45);
    cairo_set_line_width(cr, 1.0);
    for(gint i = 0; i < 3; i++) {
        cairo_move_to(cr, x - 2.5, grip_y + 5.5 + i * 3.0);
        cairo_line_to(cr, x + 2.5, grip_y + 5.5 + i * 3.0);
    }
    cairo_stroke(cr);

    /* switch marker on the lane boundary */
    cairo_move_to(cr, x - 5.0, g->orig_y + g->orig_h);
    cairo_line_to(cr, x + 5.0, g->orig_y + g->orig_h);
    cairo_line_to(cr, x, g->orig_y + g->orig_h + 5.0);
    cairo_close_path(cr);
    as_rgba(cr, &c->wav, 1.0);
    cairo_fill(cr);
}

static void as_render_layer(GvrAudioSync *as, cairo_t *cr, const AsGeom *g, gdouble step)
{
    const AsColors *c = &as->colors;

    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    as_rgba(cr, &c->bg, 1.0);
    cairo_paint(cr);
    cairo_restore(cr);

    as_draw_ruler(as, cr, g);
    as_draw_original(as, cr, g, step);
    as_draw_wav(as, cr, g, step);
    as_draw_switch_handle(as, cr, g);

    /* lane separators */
    as_rgba(cr, &c->border, 1.0);
    cairo_rectangle(cr, g->x0, g->orig_y + g->orig_h, g->x1 - g->x0, AS_LANE_GAP);
    cairo_rectangle(cr, g->x0, g->wav_y + g->wav_h, g->x1 - g->x0, AS_LANE_GAP);
    cairo_fill(cr);
}

/* ---------------------------------------------------------------------- */
/* drawing: overlays at status rate                                        */

static void as_vline(cairo_t *cr, gdouble x, gdouble y0, gdouble y1, gdouble width)
{
    cairo_set_line_width(cr, width);
    cairo_move_to(cr, floor(x) + (((gint) width) % 2 ? 0.5 : 0.0), y0);
    cairo_line_to(cr, floor(x) + (((gint) width) % 2 ? 0.5 : 0.0), y1);
    cairo_stroke(cr);
}

static void as_cap(cairo_t *cr, gdouble x, gdouble y, gdouble size, gboolean down)
{
    cairo_move_to(cr, x - size, y);
    cairo_line_to(cr, x + size, y);
    cairo_line_to(cr, x, y + (down ? size * 1.2 : -size * 1.2));
    cairo_close_path(cr);
    cairo_fill(cr);
}

static void as_draw_grid(GvrAudioSync *as, cairo_t *cr, const AsGeom *g)
{
    const gdouble period = as_fps(as) * 600.0 / (gdouble) as->st.bpm_x10;
    const gdouble px = period * (g->x1 - g->x0) / MAX(1e-6, as->view_hi - as->view_lo);
    const gdouble alpha = as->st.grid_locked ? 1.0 : 0.6;
    gdouble k;

    if(as->st.bpm_x10 <= 0 || !as->grid_valid || px < 5.0)
        return;

    k = ceil((as->view_lo - as->grid_origin) / period);
    for(gdouble f = as->grid_origin + k * period; f <= as->view_hi; f += period) {
        const gdouble x = as_f2x(as, g, f);
        const gboolean bar = ((gint64) llround((f - as->grid_origin) / period) % 4) == 0;

        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, (bar ? 0.10 : 0.05) * alpha);
        as_vline(cr, x, g->orig_y, g->wav_y + g->wav_h, 1.0);
        as_rgba(cr, &as->colors.text, (bar ? 0.75 : 0.40) * alpha);
        cairo_rectangle(cr, floor(x), g->ruler_y + g->ruler_h - (bar ? 6.0 : 3.0), 1.0, bar ? 5.0 : 2.0);
        cairo_fill(cr);
    }
}

static void as_draw_hits(GvrAudioSync *as, cairo_t *cr, const AsGeom *g)
{
    const gint64 now = g_get_monotonic_time();

    for(gint i = 0; i < as->hit_count; i++) {
        const AsHit *hit = &as->hits[(as->hit_head - 1 - i + AS_HITS) % AS_HITS];
        const gdouble age = (gdouble) (now - hit->when) / AS_HIT_LIFE_USEC;
        const GdkRGBA *col;
        gdouble x, len, row;

        if(age >= 1.0)
            continue;
        if(hit->frame < as->view_lo || hit->frame > as->view_hi)
            continue;
        switch(hit->kind) {
            case GVR_AUDIO_SYNC_HIT_KICK:  col = &as->colors.kick;  row = 0.0; break;
            case GVR_AUDIO_SYNC_HIT_SNARE: col = &as->colors.snare; row = 1.0; break;
            default:                       col = &as->colors.hat;   row = 2.0; break;
        }
        x = as_f2x(as, g, hit->frame + 0.5);
        len = 3.0 + 5.0 * CLAMP(hit->strength, 0, 100) / 100.0;
        as_rgba(cr, col, 0.95 * (1.0 - age * age));
        cairo_rectangle(cr, floor(x) - 1.0, g->orig_y + g->orig_h - 2.0 - row * 3.0 - len, 2.0, len);
        cairo_fill(cr);
    }
}

static void as_pill(GvrAudioSync *as, cairo_t *cr, gdouble *right, gdouble cy, const gchar *markup,
                    const GdkRGBA *accent, gdouble fill_alpha)
{
    PangoLayout *layout = as_layout(as->canvas, markup, TRUE, 0.76, TRUE);
    gint tw, th;
    gdouble x;

    pango_layout_get_pixel_size(layout, &tw, &th);
    x = *right - (tw + 14.0);
    as_rounded_rect(cr, x, cy - (th + 4.0) / 2.0, tw + 14.0, th + 4.0, (th + 4.0) / 2.0);
    as_rgba(cr, accent, fill_alpha);
    cairo_fill_preserve(cr);
    as_rgba(cr, accent, 0.65);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
    cairo_move_to(cr, x + 7.0, cy - th / 2.0);
    as_rgba(cr, &as->colors.text, 1.0);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
    *right = x - 6.0;
}

static void as_draw_footer(GvrAudioSync *as, cairo_t *cr, const AsGeom *g)
{
    const AsColors *c = &as->colors;
    const gdouble cy = g->foot_y + g->foot_h / 2.0;
    gchar muted[16], markup[512], a[48], b[48], d[48];
    gdouble right = g->x1 - 6.0;
    gdouble left_w = 0.0;

    as_rgba(cr, &c->raised, 1.0);
    cairo_rectangle(cr, g->x0, g->foot_y, g->x1 - g->x0, g->foot_h);
    cairo_fill(cr);
    as_rgba(cr, &c->border, 1.0);
    cairo_rectangle(cr, g->x0, g->foot_y, g->x1 - g->x0, 1.0);
    cairo_fill(cr);

    as_hex(&c->muted, muted, sizeof(muted));

    if(!as->valid || as->st.sample_id <= 0) {
        g_snprintf(markup, sizeof(markup), "<span foreground=\"%s\">WAV sync \302\267 no sample playing</span>", muted);
        as_rgba(cr, &c->text, 1.0);
        as_text(cr, as->canvas, markup, TRUE, 0.80, FALSE, g->x0 + 8.0, cy, 0.0);
        return;
    }

    /* right side: lock, drift, WAV playhead */
    if(as->st.lock_delta_frames != 0 || as->st.lock_confidence > 0) {
        g_snprintf(markup, sizeof(markup), "LOCK %+d fr \302\267 %d%%",
                   as->st.lock_delta_frames, CLAMP(as->st.lock_confidence, 0, 100));
        as_pill(as, cr, &right, cy, markup, &c->select, 0.35);
    }
    else {
        g_snprintf(markup, sizeof(markup), "<span foreground=\"%s\">NO LOCK</span>", muted);
        as_pill(as, cr, &right, cy, markup, &c->border, 0.6);
    }

    if(as_has_wav(as)) {
        if(as->st.wav_pos_ms >= 0) {
            /* steady within half a frame: locked, whatever the output
             * latency adds; moving: settling; far off: really out */
            const gdouble frame_ms = as_ms_per_frame(as);
            const gint drift = as->st.wav_drift_ms;
            static const GdkRGBA ok = { 0.25, 0.80, 0.42, 1.0 };
            static const GdkRGBA warn = { 0.95, 0.70, 0.20, 1.0 };
            static const GdkRGBA bad = { 0.95, 0.27, 0.23, 1.0 };
            const gboolean steady = as->drift_valid && as->drift_jitter <= frame_ms * 0.5;
            const GdkRGBA *col = ABS(drift) > 500 ? &bad : (steady ? &ok : &warn);

            g_snprintf(markup, sizeof(markup), "A/V %+d ms <span weight=\"normal\">%s</span>", drift,
                       steady ? "steady" : "settling");
            as_pill(as, cr, &right, cy, markup, col, 0.30);
            as_format_ms(as->st.wav_pos_ms, a, sizeof(a));
            g_snprintf(markup, sizeof(markup), "\342\226\266 %s", a);
            as_pill(as, cr, &right, cy, markup, &c->wav, 0.25);
        }
        else {
            g_snprintf(markup, sizeof(markup), "<span foreground=\"%s\">A/V \342\200\224</span>", muted);
            as_pill(as, cr, &right, cy, markup, &c->border, 0.6);
            g_snprintf(markup, sizeof(markup), "<span foreground=\"%s\">WAV idle</span>", muted);
            as_pill(as, cr, &right, cy, markup, &c->border, 0.6);
        }
    }

    /* left side: the anchor pair */
    cairo_save(cr);
    cairo_rectangle(cr, g->x0, g->foot_y, MAX(0.0, right - g->x0), g->foot_h);
    cairo_clip(cr);
    if(as_has_wav(as)) {
        const gint va = as_video_anchor(as);
        as_format_tc(as, (gdouble) (va - as->st.range_start), TRUE, a, sizeof(a));
        as_format_ms(as_wav_anchor(as), b, sizeof(b));
        if(as->st.wav_length_ms > 0)
            as_format_ms(as->st.wav_length_ms, d, sizeof(d));
        else
            g_strlcpy(d, "?", sizeof(d));
        g_snprintf(markup, sizeof(markup),
                   "<span foreground=\"%s\">SWITCH</span> <b>%s</b> <span foreground=\"%s\">fr %d</span>"
                   "   <span foreground=\"%s\">WAV AT SWITCH</span> <b>%s</b> <span foreground=\"%s\">/ %s%s</span>%s",
                   muted, a, muted, va,
                   muted, b, muted, d, as->st.wav_loop ? "  loop" : "",
                   as_holding(as) ? "  <span foreground=\"#f2b33d\">\342\227\217</span>" : "");
    }
    else {
        as_format_tc(as, (gdouble) (as->st.sample_pos - as->st.range_start), TRUE, a, sizeof(a));
        g_snprintf(markup, sizeof(markup),
                   "<span foreground=\"%s\">SAMPLE %d</span>  <b>%s</b>  <span foreground=\"%s\">original audio only</span>",
                   muted, as->st.sample_id, a, muted);
    }
    as_rgba(cr, &c->text, 1.0);
    left_w = as_text(cr, as->canvas, markup, TRUE, 0.80, FALSE, g->x0 + 8.0, cy, 0.0);
    (void) left_w;
    cairo_restore(cr);
}

static void as_draw_overlays(GvrAudioSync *as, cairo_t *cr, const AsGeom *g)
{
    const AsColors *c = &as->colors;
    const gdouble lanes_top = g->orig_y;
    const gdouble lanes_bottom = g->wav_y + g->wav_h;

    if(!as->valid || as->st.sample_id <= 0) {
        as_draw_footer(as, cr, g);
        return;
    }

    cairo_save(cr);
    cairo_rectangle(cr, g->x0, g->ruler_y, g->x1 - g->x0, lanes_bottom - g->ruler_y);
    cairo_clip(cr);

    as_draw_grid(as, cr, g);
    as_draw_hits(as, cr, g);

    /* FX transport cursor */
    if(as->st.fx_cursor >= 0) {
        const gdouble x = as_f2x(as, g, as->st.fx_cursor);
        as_rgba(cr, &c->fx, as->st.fx_free ? 0.95 : 0.40);
        as_vline(cr, x, lanes_top, lanes_bottom, 1.0);
        as_cap(cr, x, g->ruler_y + g->ruler_h - 6.0, 4.0, FALSE);
    }

    /* hover position */
    if(as->hover && as->drag == AS_DRAG_NONE) {
        as_rgba(cr, &c->text, 0.22);
        as_vline(cr, as->hover_x, g->ruler_y, lanes_bottom, 1.0);
    }

    /* video playhead */
    {
        const gdouble x = as_f2x(as, g, as->st.sample_pos);
        as_rgba(cr, &c->playhead, 1.0);
        as_vline(cr, x, g->ruler_y + 2.0, lanes_bottom, 2.0);
        as_cap(cr, x, g->ruler_y + 1.0, 5.0, TRUE);
    }

    /* playhead of the WAV that is audible now, nearest pass to the video;
     * drawn over the video playhead so drift shows as a gap in the WAV lane */
    if(as_has_wav(as) && as->st.wav_pos_ms >= 0) {
        gdouble f = as_wav_ms_to_frame(as, (gdouble) as->st.wav_pos_ms);
        if(as->st.wav_loop && as->st.wav_length_ms > 0) {
            const gdouble period = (gdouble) as->st.wav_length_ms / as_ms_per_frame(as);
            f += period * floor((as->st.sample_pos - f) / period + 0.5);
        }
        {
            const gdouble x = as_f2x(as, g, f);
            as_rgba(cr, &c->wav_head, 1.0);
            as_vline(cr, x, g->wav_y, lanes_bottom, 2.0);
            as_cap(cr, x, g->wav_y, 4.5, TRUE);
        }
    }

    /* hover readout in the ruler */
    if(as->hover) {
        const gdouble f = as_x2f(as, g, as->hover_x);
        gchar tc[48], txt[96];
        PangoLayout *layout;
        gint tw, th;
        gdouble bx;

        as_format_tc(as, f - as->st.range_start, TRUE, tc, sizeof(tc));
        g_snprintf(txt, sizeof(txt), "%s  fr %d", tc, (gint) floor(f));
        layout = as_layout(as->canvas, txt, FALSE, 0.70, TRUE);
        pango_layout_get_pixel_size(layout, &tw, &th);
        bx = CLAMP(as->hover_x + 6.0, g->x0 + 2.0, g->x1 - tw - 10.0);
        as_rounded_rect(cr, bx, g->ruler_y + 2.0, tw + 8.0, th + 2.0, 3.0);
        as_rgba(cr, &c->bg, 0.92);
        cairo_fill(cr);
        as_rgba(cr, &c->text, 0.95);
        cairo_move_to(cr, bx + 4.0, g->ruler_y + 3.0);
        pango_cairo_show_layout(cr, layout);
        g_object_unref(layout);
    }

    cairo_restore(cr);

    as_draw_footer(as, cr, g);
}

static gboolean as_canvas_draw(GtkWidget *canvas, cairo_t *cr, gpointer data)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(data);
    const gint w = gtk_widget_get_allocated_width(canvas);
    const gint h = gtk_widget_get_allocated_height(canvas);
    AsGeom g;
    double sx = 1.0, sy = 1.0;

    if(w <= 2 || h <= 2)
        return FALSE;
    if(!as->colors.valid)
        as_load_colors(as);

    as_geom(as, w, h, &g);

    if(as->layer && (as->layer_w != w || as->layer_h != h)) {
        cairo_surface_destroy(as->layer);
        as->layer = NULL;
    }
    if(!as->layer) {
        as->layer = cairo_surface_create_similar(cairo_get_target(cr), CAIRO_CONTENT_COLOR_ALPHA, w, h);
        as->layer_w = w;
        as->layer_h = h;
        as->layer_dirty = TRUE;
    }
    cairo_surface_get_device_scale(as->layer, &sx, &sy);
    if(sx != as->device_scale) {
        as->device_scale = sx;
        as_schedule_peaks_check(as);
    }

    if(as->layer_dirty) {
        cairo_t *lc = cairo_create(as->layer);
        as_render_layer(as, lc, &g, 1.0 / MAX(1.0, sx));
        cairo_destroy(lc);
        as->layer_dirty = FALSE;
    }

    cairo_set_source_surface(cr, as->layer, 0, 0);
    cairo_paint(cr);

    as_draw_overlays(as, cr, &g);

    if(gtk_widget_has_focus(canvas)) {
        GtkStyleContext *ctx = gtk_widget_get_style_context(canvas);
        gtk_render_focus(ctx, cr, 1, 1, w - 2, h - 2);
    }
    return FALSE;
}

/* ---------------------------------------------------------------------- */
/* input                                                                   */

static void as_canvas_geom(GvrAudioSync *as, AsGeom *g)
{
    as_geom(as, gtk_widget_get_allocated_width(as->canvas), gtk_widget_get_allocated_height(as->canvas), g);
}

static void as_set_cursor(GvrAudioSync *as, const gchar *name)
{
    GdkWindow *win = gtk_widget_get_window(as->canvas);
    GdkCursor *cursor = NULL;

    if(!win || g_strcmp0(as->cursor_name, name) == 0)
        return;
    as->cursor_name = name;
    if(name)
        cursor = gdk_cursor_new_from_name(gdk_window_get_display(win), name);
    gdk_window_set_cursor(win, cursor);
    if(cursor)
        g_object_unref(cursor);
}

static gboolean as_near_switch(GvrAudioSync *as, const AsGeom *g, gdouble x, gdouble y)
{
    if(!as_has_wav(as))
        return FALSE;
    if(y < g->orig_y || y > g->wav_y + g->wav_h)
        return FALSE;
    return fabs(x - as_f2x(as, g, as_video_anchor(as))) <= AS_HANDLE_GRAB;
}

static void as_emit_seek(GvrAudioSync *as, const AsGeom *g, gdouble x)
{
    const gint frame = as_clamp_frame(as, floor(as_x2f(as, g, x)));

    if(frame == as->last_seek)
        return;
    as->last_seek = frame;
    g_signal_emit(as, as_signals[SIGNAL_SEEK_REQUESTED], 0, frame);
}

static void as_cancel_drag(GvrAudioSync *as)
{
    if(as->drag == AS_DRAG_WAV || as->drag == AS_DRAG_SWITCH) {
        as->edit_video_anchor = as->drag_base_video;
        as->edit_wav_ms = as->drag_base_wav;
        as_emit_anchor(as, FALSE);
        as->edit_active = FALSE;
    }
    as->drag = AS_DRAG_NONE;
    as->cursor_name = "?";
    as_set_cursor(as, NULL);
    as_invalidate(as);
}

static gboolean as_canvas_press(GtkWidget *canvas, GdkEventButton *ev, gpointer data)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(data);
    AsGeom g;

    gtk_widget_grab_focus(canvas);
    if(!as->valid || as->st.sample_id <= 0)
        return FALSE;

    as_canvas_geom(as, &g);

    if(ev->type == GDK_2BUTTON_PRESS && ev->button == 1) {
        if(ev->y < g.ruler_y + g.ruler_h) {
            as_view_fit(as);
        }
        else if(as_has_wav(as) && ev->y >= g.wav_y && ev->y < g.wav_y + g.wav_h &&
                !as_near_switch(as, &g, ev->x, ev->y)) {
            /* bring the WAV under the pointer to the video playhead */
            const gdouble t = as_frame_to_wav_ms(as, as_x2f(as, &g, ev->x));
            as->drag = AS_DRAG_NONE;
            as_begin_edit(as);
            as->edit_wav_ms = as_clamp_wav_ms(as, t - (as->st.sample_pos - as->edit_video_anchor) * as_ms_per_frame(as));
            as_finish_edit(as, TRUE);
        }
        return TRUE;
    }
    if(ev->type != GDK_BUTTON_PRESS)
        return FALSE;

    if(ev->button == 2) {
        as->drag = AS_DRAG_PAN;
        as->drag_x0 = ev->x;
        as->drag_view_lo = as->view_lo;
        as->drag_view_hi = as->view_hi;
        as_set_cursor(as, "grabbing");
        return TRUE;
    }
    if(ev->button == 3 && as->drag != AS_DRAG_NONE) {
        /* cancel an anchor drag */
        as_cancel_drag(as);
        return TRUE;
    }
    if(ev->button != 1)
        return FALSE;

    as->drag_x0 = ev->x;
    as->drag_moved = FALSE;

    if(ev->y < g.ruler_y + g.ruler_h) {
        as->drag = AS_DRAG_SEEK;
        as->last_seek = G_MININT;
        as_emit_seek(as, &g, ev->x);
        return TRUE;
    }

    if(as_near_switch(as, &g, ev->x, ev->y)) {
        if(as->nudge_timer) {
            g_source_remove(as->nudge_timer);
            as->nudge_timer = 0;
        }
        as_begin_edit(as);
        as->drag = AS_DRAG_SWITCH;
        as->drag_base_video = as->edit_video_anchor;
        as->drag_base_wav = as->edit_wav_ms;
        as->drag_keep_wav = (ev->state & GDK_SHIFT_MASK) != 0;
        as_set_cursor(as, "col-resize");
        as_invalidate(as);
        return TRUE;
    }

    if(as_has_wav(as) && ev->y >= g.wav_y && ev->y < g.wav_y + g.wav_h) {
        if(as->nudge_timer) {
            g_source_remove(as->nudge_timer);
            as->nudge_timer = 0;
        }
        as_begin_edit(as);
        as->drag = AS_DRAG_WAV;
        as->drag_base_video = as->edit_video_anchor;
        as->drag_base_wav = as->edit_wav_ms;
        as_set_cursor(as, "grabbing");
        return TRUE;
    }

    if(ev->y >= g.orig_y && ev->y < g.orig_y + g.orig_h) {
        as->drag = AS_DRAG_SEEK;
        as->last_seek = G_MININT;
        as_emit_seek(as, &g, ev->x);
        return TRUE;
    }
    return FALSE;
}

static const gchar *as_hover_cursor(GvrAudioSync *as, const AsGeom *g, gdouble x, gdouble y)
{
    if(!as->valid || as->st.sample_id <= 0)
        return NULL;
    if(as_near_switch(as, g, x, y))
        return "col-resize";
    if(as_has_wav(as) && y >= g->wav_y && y < g->wav_y + g->wav_h)
        return "grab";
    if(y < g->ruler_y + g->ruler_h || (y >= g->orig_y && y < g->orig_y + g->orig_h))
        return "pointer";
    return NULL;
}

static gboolean as_canvas_motion(GtkWidget *canvas, GdkEventMotion *ev, gpointer data)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(data);
    AsGeom g;
    const gdouble px_per_frame_inv = MAX(1e-6, as->view_hi - as->view_lo) /
                                     MAX(1.0, (gdouble) gtk_widget_get_allocated_width(canvas));

    as_canvas_geom(as, &g);

    as->hover = (ev->y < g.wav_y + g.wav_h);
    as->hover_x = ev->x;

    switch(as->drag) {
        case AS_DRAG_SEEK:
            as_emit_seek(as, &g, ev->x);
            break;

        case AS_DRAG_PAN: {
            const gdouble span = as->drag_view_hi - as->drag_view_lo;
            as->view_lo = as->drag_view_lo - (ev->x - as->drag_x0) * px_per_frame_inv;
            as->view_hi = as->view_lo + span;
            as_view_clamp(as);
            as_invalidate(as);
            as_schedule_peaks_check(as);
            break;
        }

        case AS_DRAG_WAV: {
            const gdouble df = (ev->x - as->drag_x0) * px_per_frame_inv;
            const gint next = as_clamp_wav_ms(as, as->drag_base_wav - df * as_ms_per_frame(as));
            if(next != as->edit_wav_ms) {
                as->edit_wav_ms = next;
                as->drag_moved = TRUE;
                as_emit_anchor(as, FALSE);
                as_invalidate(as);
            }
            break;
        }

        case AS_DRAG_SWITCH: {
            const gdouble df = (ev->x - as->drag_x0) * px_per_frame_inv;
            const gint video = as_clamp_frame(as, as->drag_base_video + df);
            gint wav = as->drag_base_wav;
            if(!as->drag_keep_wav)
                wav = as_clamp_wav_ms(as, as->drag_base_wav + (video - as->drag_base_video) * as_ms_per_frame(as));
            if(video != as->edit_video_anchor || wav != as->edit_wav_ms) {
                as->edit_video_anchor = video;
                as->edit_wav_ms = wav;
                as->drag_moved = TRUE;
                as_emit_anchor(as, FALSE);
                as_invalidate(as);
            }
            break;
        }

        default:
            as_set_cursor(as, as_hover_cursor(as, &g, ev->x, ev->y));
            break;
    }

    gtk_widget_queue_draw(canvas);
    return TRUE;
}

static gboolean as_canvas_release(GtkWidget *canvas, GdkEventButton *ev, gpointer data)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(data);
    const gint drag = as->drag;
    AsGeom g;

    if(drag == AS_DRAG_NONE)
        return FALSE;
    if((drag == AS_DRAG_PAN && ev->button != 2) || (drag != AS_DRAG_PAN && ev->button != 1))
        return FALSE;

    as->drag = AS_DRAG_NONE;
    if(drag == AS_DRAG_WAV || drag == AS_DRAG_SWITCH) {
        const gboolean changed = as->edit_video_anchor != as->drag_base_video ||
                                 as->edit_wav_ms != as->drag_base_wav;
        as_finish_edit(as, changed);
    }
    else {
        as_invalidate(as);
    }

    as_canvas_geom(as, &g);
    as->cursor_name = "?";
    as_set_cursor(as, as_hover_cursor(as, &g, ev->x, ev->y));
    gtk_widget_queue_draw(canvas);
    return TRUE;
}

static gboolean as_canvas_scroll(GtkWidget *canvas, GdkEventScroll *ev, gpointer data)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(data);
    AsGeom g;
    gdouble dx = 0.0, dy = 0.0;
    const gdouble span = as->view_hi - as->view_lo;

    (void) canvas;
    if(!as->valid || as->st.sample_id <= 0)
        return FALSE;
    as_canvas_geom(as, &g);

    switch(ev->direction) {
        case GDK_SCROLL_UP:    dy = -1.0; break;
        case GDK_SCROLL_DOWN:  dy = 1.0; break;
        case GDK_SCROLL_LEFT:  dx = -1.0; break;
        case GDK_SCROLL_RIGHT: dx = 1.0; break;
        case GDK_SCROLL_SMOOTH:
            dx = ev->delta_x;
            dy = ev->delta_y;
            break;
        default:
            break;
    }

    if(ev->state & GDK_SHIFT_MASK) {
        dx += dy;
        dy = 0.0;
    }
    if(dx != 0.0)
        as_pan(as, dx * span * 0.1);
    if(dy != 0.0)
        as_zoom(as, pow(1.25, dy), as_x2f(as, &g, ev->x));
    return TRUE;
}

static gboolean as_canvas_key(GtkWidget *canvas, GdkEventKey *ev, gpointer data)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(data);
    const gboolean shift = (ev->state & GDK_SHIFT_MASK) != 0;
    const gdouble step = shift ? as_ms_per_frame(as) : 10.0;

    (void) canvas;
    if(!as->valid || as->st.sample_id <= 0)
        return FALSE;

    switch(ev->keyval) {
        case GDK_KEY_Left:
        case GDK_KEY_KP_Left:
            as_nudge_ms(as, step);
            return TRUE;
        case GDK_KEY_Right:
        case GDK_KEY_KP_Right:
            as_nudge_ms(as, -step);
            return TRUE;
        case GDK_KEY_Home:
            as_view_fit(as);
            return TRUE;
        case GDK_KEY_plus:
        case GDK_KEY_equal:
        case GDK_KEY_KP_Add:
            as_zoom(as, 0.5, (gdouble) as->st.sample_pos);
            return TRUE;
        case GDK_KEY_minus:
        case GDK_KEY_KP_Subtract:
            as_zoom(as, 2.0, (gdouble) as->st.sample_pos);
            return TRUE;
        case GDK_KEY_Escape:
            if(as->drag == AS_DRAG_WAV || as->drag == AS_DRAG_SWITCH) {
                as_cancel_drag(as);
                return TRUE;
            }
            return FALSE;
        default:
            return FALSE;
    }
}

/* the button release went elsewhere (grab taken, page hidden): an
 * anchor drag goes back to where it started */
static gboolean as_canvas_grab_broken(GtkWidget *canvas, GdkEventGrabBroken *ev, gpointer data)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(data);

    (void) canvas;
    (void) ev;
    if(as->drag != AS_DRAG_NONE)
        as_cancel_drag(as);
    return FALSE;
}

static gboolean as_canvas_leave(GtkWidget *canvas, GdkEventCrossing *ev, gpointer data)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(data);

    (void) ev;
    as->hover = FALSE;
    gtk_widget_queue_draw(canvas);
    return FALSE;
}

static void as_canvas_size_allocate(GtkWidget *canvas, GdkRectangle *alloc, gpointer data)
{
    (void) canvas;
    (void) alloc;
    as_schedule_peaks_check(GVR_AUDIO_SYNC(data));
}

static void as_fit_clicked(GtkButton *b, gpointer data)
{
    (void) b;
    as_view_fit(GVR_AUDIO_SYNC(data));
}

static void as_zoom_clicked(GtkButton *b, gpointer data)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(data);
    const gboolean in = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "as-zoom-in"));
    const gdouble centre = (as->st.sample_pos >= as->view_lo && as->st.sample_pos <= as->view_hi)
                         ? (gdouble) as->st.sample_pos : (as->view_lo + as->view_hi) / 2.0;

    if(as->valid && as->st.sample_id > 0)
        as_zoom(as, in ? 0.5 : 2.0, centre);
}

static void as_apply_lock_clicked(GtkButton *b, gpointer data)
{
    (void) b;
    g_signal_emit(GVR_AUDIO_SYNC(data), as_signals[SIGNAL_APPLY_LOCK_REQUESTED], 0);
}

/* ---------------------------------------------------------------------- */
/* state                                                                   */

static void as_sync_buttons(GvrAudioSync *as)
{
    const gboolean wav = as_has_wav(as);

    for(gint i = 0; i < 4; i++)
        gtk_widget_set_sensitive(as->nudge_buttons[i], wav);
    gtk_widget_set_sensitive(as->nudge_label, wav);
    /* the engine folds a lock only where it applies one: Track Align
     * with a confident lock */
    const gboolean lock_live = wav && as->st.mode == SAMPLE_AUDIO_SYNC_TRACK_ALIGN &&
                               as->st.lock_confidence > 0;
    gtk_widget_set_sensitive(as->apply_lock_button,
                             as->valid && as->st.sample_id > 0 && as->st.lock_delta_frames != 0 && lock_live);
    gtk_widget_set_sensitive(as->fit_button, as->valid && as->st.sample_id > 0);
    gtk_widget_set_sensitive(as->zoom_in_button, as->valid && as->st.sample_id > 0);
    gtk_widget_set_sensitive(as->zoom_out_button, as->valid && as->st.sample_id > 0);

    {
        gchar tip[224];
        gchar *cur;
        if(as->st.lock_delta_frames != 0) {
            g_snprintf(tip, sizeof(tip),
                       "Fold the stored Track Align lock (%+d frames, %d%% confidence) into the anchor pair and clear it",
                       as->st.lock_delta_frames, CLAMP(as->st.lock_confidence, 0, 100));
            if(!lock_live)
                g_strlcat(tip, " (only in Track Align mode with a confident lock)", sizeof(tip));
        }
        else {
            g_strlcpy(tip, "Fold the stored Track Align lock into the anchor pair; this sample has no stored lock",
                      sizeof(tip));
        }
        /* setting the same text again would reset a tooltip on screen */
        cur = gtk_widget_get_tooltip_text(as->apply_lock_button);
        if(g_strcmp0(cur, tip) != 0)
            gtk_widget_set_tooltip_text(as->apply_lock_button, tip);
        g_free(cur);
    }
}

static void as_hits_clear(GvrAudioSync *as)
{
    as->hit_head = 0;
    as->hit_count = 0;
}

void gvr_audio_sync_set_state(GvrAudioSync *as, const GvrAudioSyncState *state)
{
    GvrAudioSyncState old;
    gint old_va, old_wav;
    gboolean was_valid, identity, wav_identity, layer, hold_expired = FALSE;

    g_return_if_fail(GVR_IS_AUDIO_SYNC(as));
    g_return_if_fail(state != NULL);

    /* a hold that ran out without the engine taking the edit: the layer
     * still shows the edited pair */
    if(!as->edit_active && as->hold_until != 0 && g_get_monotonic_time() >= as->hold_until) {
        hold_expired = as->st.video_anchor != as->edit_video_anchor ||
                       as->st.wav_anchor_ms != as->edit_wav_ms;
        as->hold_until = 0;
    }

    old = as->st;
    was_valid = as->valid;
    old_va = as_video_anchor(as);
    old_wav = as_wav_anchor(as);

    as->st = *state;
    if(as->st.range_end < as->st.range_start)
        as->st.range_end = as->st.range_start;
    as->valid = TRUE;

    identity = !was_valid || old.sample_id != as->st.sample_id ||
               old.range_start != as->st.range_start || old.range_end != as->st.range_end;
    wav_identity = !was_valid || old.profile != as->st.profile || old.wav_route != as->st.wav_route;

    if(identity) {
        as_lane_reset(&as->lanes[GVR_AUDIO_SYNC_LANE_ORIGINAL]);
        as_hits_clear(as);
        as->grid_valid = FALSE;
        as->view_lo = as_full_lo(as);
        as->view_hi = as_full_hi(as);
        as->edit_active = FALSE;
        as->hold_until = 0;
        as->drag = AS_DRAG_NONE;
    }
    if(wav_identity)
        as_lane_reset(&as->lanes[GVR_AUDIO_SYNC_LANE_WAV]);
    if(old.wav_length_ms != as->st.wav_length_ms && !wav_identity) {
        /* overview classification depends on the length; a new length
         * also earns an unavailable lane another try */
        AsLane *wl = &as->lanes[GVR_AUDIO_SYNC_LANE_WAV];
        wl->req_time = 0;
        wl->unavail_until = 0;
        wl->unavail_backoff_ms = 0;
    }

    if(!as_has_wav(as) || as->st.wav_pos_ms < 0 || identity ||
       old.video_anchor != as->st.video_anchor || old.wav_anchor_ms != as->st.wav_anchor_ms) {
        as->drift_valid = FALSE;
    }
    if(as_has_wav(as) && as->st.wav_pos_ms >= 0) {
        const gdouble d = (gdouble) as->st.wav_drift_ms;
        if(!as->drift_valid) {
            as->drift_base = d;
            as->drift_jitter = as_ms_per_frame(as);
            as->drift_valid = TRUE;
        }
        else {
            as->drift_base += (d - as->drift_base) * 0.08;
            as->drift_jitter += (fabs(d - as->drift_base) - as->drift_jitter) * 0.15;
        }
    }

    /* the engine caught up with what was sent */
    if(!as->edit_active && as->hold_until != 0 &&
       as->st.video_anchor == as->edit_video_anchor && as->st.wav_anchor_ms == as->edit_wav_ms)
        as->hold_until = 0;

    as_view_clamp(as);

    /* beat grid origin, kept steady while it agrees with the new phase */
    if(as->st.bpm_x10 > 0 && as->st.phase_pct >= 0) {
        const gdouble period = as_fps(as) * 600.0 / (gdouble) as->st.bpm_x10;
        const gdouble origin = as->st.sample_pos - CLAMP(as->st.phase_pct, 0, 100) / 100.0 * period;
        if(!as->grid_valid || fabs(remainder(origin - as->grid_origin, period)) > period * 0.12)
            as->grid_origin = origin;
        as->grid_valid = TRUE;
    }
    else if(as->st.bpm_x10 > 0) {
        /* tempo without phase: hang the grid on the last kick */
        if(!as->grid_valid) {
            as->grid_origin = as->st.range_start;
            as->grid_valid = TRUE;
        }
    }
    else {
        as->grid_valid = FALSE;
    }

    layer = identity || wav_identity || hold_expired ||
            old.marker_in != as->st.marker_in || old.marker_out != as->st.marker_out ||
            old.wav_length_ms != as->st.wav_length_ms || old.wav_loop != as->st.wav_loop ||
            old.fps != as->st.fps || old.mode != as->st.mode ||
            old_va != as_video_anchor(as) || old_wav != as_wav_anchor(as);

    if(layer) {
        as->layer_dirty = TRUE;
        as_schedule_peaks_check(as);
    }
    as_sync_buttons(as);
    gtk_widget_queue_draw(as->canvas);
}

void gvr_audio_sync_set_idle(GvrAudioSync *as)
{
    g_return_if_fail(GVR_IS_AUDIO_SYNC(as));

    if(!as->valid)
        return;
    as->valid = FALSE;
    as->drag = AS_DRAG_NONE;
    as->edit_active = FALSE;
    as->hold_until = 0;
    memset(&as->st, 0, sizeof(as->st));
    as->st.fps = 25.0;
    as->view_lo = 0.0;
    as->view_hi = 1.0;
    as_lane_reset(&as->lanes[0]);
    as_lane_reset(&as->lanes[1]);
    as_hits_clear(as);
    as_sync_buttons(as);
    as_invalidate(as);
}

void gvr_audio_sync_set_slot_info(GvrAudioSync *as, const gchar *title, gboolean playable)
{
    g_return_if_fail(GVR_IS_AUDIO_SYNC(as));

    if(g_strcmp0(as->slot_title, title) == 0 && as->slot_playable == playable)
        return;
    g_free(as->slot_title);
    as->slot_title = g_strdup(title);
    as->slot_playable = playable;
    as_invalidate(as);
}

void gvr_audio_sync_add_hit(GvrAudioSync *as, gint frame, gint kind, gint strength)
{
    AsHit *hit;

    g_return_if_fail(GVR_IS_AUDIO_SYNC(as));
    if(!as->valid)
        return;

    hit = &as->hits[as->hit_head];
    hit->frame = frame;
    hit->kind = CLAMP(kind, GVR_AUDIO_SYNC_HIT_KICK, GVR_AUDIO_SYNC_HIT_HAT);
    hit->strength = strength;
    hit->when = g_get_monotonic_time();
    if(hit->kind == GVR_AUDIO_SYNC_HIT_KICK && as->st.phase_pct < 0)
        as->grid_origin = frame;
    as->hit_head = (as->hit_head + 1) % AS_HITS;
    if(as->hit_count < AS_HITS)
        as->hit_count++;
    gtk_widget_queue_draw(as->canvas);
}

/* ---------------------------------------------------------------------- */
/* object                                                                  */

static void as_style_updated(GtkWidget *widget)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(widget);

    GTK_WIDGET_CLASS(gvr_audio_sync_parent_class)->style_updated(widget);
    as->colors.valid = FALSE;
    as_invalidate(as);
}

static void as_map(GtkWidget *widget)
{
    GTK_WIDGET_CLASS(gvr_audio_sync_parent_class)->map(widget);
    as_schedule_peaks_check(GVR_AUDIO_SYNC(widget));
}

static void as_unmap(GtkWidget *widget)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(widget);

    /* no release reaches a hidden canvas */
    if(as->drag != AS_DRAG_NONE)
        as_cancel_drag(as);
    if(as->nudge_timer) {
        g_source_remove(as->nudge_timer);
        as->nudge_timer = 0;
        if(as->edit_active)
            as_finish_edit(as, TRUE);
    }
    as->edit_active = FALSE;
    as->hover = FALSE;
    GTK_WIDGET_CLASS(gvr_audio_sync_parent_class)->unmap(widget);
    as_cancel_peaks_check(as);
}

static void as_dispose(GObject *object)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(object);

    if(as->peaks_check_id) {
        g_source_remove(as->peaks_check_id);
        as->peaks_check_id = 0;
    }
    if(as->nudge_timer) {
        g_source_remove(as->nudge_timer);
        as->nudge_timer = 0;
    }
    if(as->layer) {
        cairo_surface_destroy(as->layer);
        as->layer = NULL;
    }
    G_OBJECT_CLASS(gvr_audio_sync_parent_class)->dispose(object);
}

static void as_finalize(GObject *object)
{
    GvrAudioSync *as = GVR_AUDIO_SYNC(object);

    as_lane_reset(&as->lanes[0]);
    as_lane_reset(&as->lanes[1]);
    g_free(as->slot_title);
    G_OBJECT_CLASS(gvr_audio_sync_parent_class)->finalize(object);
}

static void gvr_audio_sync_class_init(GvrAudioSyncClass *klass)
{
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    GtkWidgetClass *wc = GTK_WIDGET_CLASS(klass);

    oc->dispose = as_dispose;
    oc->finalize = as_finalize;
    wc->style_updated = as_style_updated;
    wc->map = as_map;
    wc->unmap = as_unmap;

    as_signals[SIGNAL_ANCHOR_CHANGED] =
        g_signal_new("anchor-changed", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
                     NULL, NULL, NULL, G_TYPE_NONE, 3, G_TYPE_INT, G_TYPE_INT, G_TYPE_BOOLEAN);
    as_signals[SIGNAL_SEEK_REQUESTED] =
        g_signal_new("seek-requested", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
                     NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_INT);
    as_signals[SIGNAL_PEAKS_REQUESTED] =
        g_signal_new("peaks-requested", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
                     NULL, NULL, NULL, G_TYPE_NONE, 4, G_TYPE_INT, G_TYPE_INT, G_TYPE_INT, G_TYPE_INT);
    as_signals[SIGNAL_APPLY_LOCK_REQUESTED] =
        g_signal_new("apply-lock-requested", G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0,
                     NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static GtkWidget *as_button(const gchar *label, const gchar *tip)
{
    GtkWidget *b = gtk_button_new_with_label(label);
    gtk_widget_set_tooltip_text(b, tip);
    gtk_button_set_focus_on_click(GTK_BUTTON(b), FALSE);
    return b;
}

static void gvr_audio_sync_init(GvrAudioSync *as)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *sep;
    static const gchar *nudge_labels[4] = {
        "\342\227\200 1 fr", "\342\227\200 10 ms", "10 ms \342\226\266", "1 fr \342\226\266"
    };
    static const gchar *nudge_tips[4] = {
        "Move the WAV one frame earlier against the video (Shift+Left)",
        "Move the WAV 10 ms earlier against the video (Left)",
        "Move the WAV 10 ms later against the video (Right)",
        "Move the WAV one frame later against the video (Shift+Right)"
    };

    gtk_orientable_set_orientation(GTK_ORIENTABLE(as), GTK_ORIENTATION_VERTICAL);
    gtk_box_set_spacing(GTK_BOX(as), 4);
    gtk_style_context_add_class(gtk_widget_get_style_context(GTK_WIDGET(as)), "audio-sync");

    memset(&as->st, 0, sizeof(as->st));
    as->st.fps = 25.0;
    as->view_lo = 0.0;
    as->view_hi = 1.0;
    as->slot_playable = TRUE;
    as->drag = AS_DRAG_NONE;
    as->last_seek = G_MININT;
    as->device_scale = 1.0;
    as->lanes[GVR_AUDIO_SYNC_LANE_ORIGINAL].max_density = 8.0;
    as->lanes[GVR_AUDIO_SYNC_LANE_WAV].max_density = 0.2;

    as->canvas = gtk_drawing_area_new();
    gtk_widget_set_size_request(as->canvas, 360, AS_CANVAS_MIN_H);
    gtk_widget_set_hexpand(as->canvas, TRUE);
    gtk_widget_set_vexpand(as->canvas, TRUE);
    gtk_widget_set_can_focus(as->canvas, TRUE);
    gtk_widget_add_events(as->canvas, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                      GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK |
                                      GDK_SMOOTH_SCROLL_MASK | GDK_KEY_PRESS_MASK |
                                      GDK_LEAVE_NOTIFY_MASK);
    gtk_widget_set_tooltip_text(as->canvas,
        "WAV sync: drag the WAV waveform to slide it against the video; drag the switch handle to move "
        "where the WAV takes over (Shift keeps the WAV time at the handle); double click the WAV to line up "
        "the point under the pointer with the playhead. Click the ruler to seek, double click it to fit. "
        "Scroll to zoom, Shift+scroll or middle drag to pan. Left/Right nudge 10 ms, Shift one frame. "
        "Orange: video playhead; light violet: WAV playhead; cyan: FX cursor.");
    g_signal_connect(as->canvas, "draw", G_CALLBACK(as_canvas_draw), as);
    g_signal_connect(as->canvas, "button-press-event", G_CALLBACK(as_canvas_press), as);
    g_signal_connect(as->canvas, "button-release-event", G_CALLBACK(as_canvas_release), as);
    g_signal_connect(as->canvas, "motion-notify-event", G_CALLBACK(as_canvas_motion), as);
    g_signal_connect(as->canvas, "scroll-event", G_CALLBACK(as_canvas_scroll), as);
    g_signal_connect(as->canvas, "key-press-event", G_CALLBACK(as_canvas_key), as);
    g_signal_connect(as->canvas, "leave-notify-event", G_CALLBACK(as_canvas_leave), as);
    g_signal_connect(as->canvas, "grab-broken-event", G_CALLBACK(as_canvas_grab_broken), as);
    g_signal_connect(as->canvas, "size-allocate", G_CALLBACK(as_canvas_size_allocate), as);

    as->fit_button = as_button("Fit", "Show the whole sample (Home, or double click the ruler)");
    g_signal_connect(as->fit_button, "clicked", G_CALLBACK(as_fit_clicked), as);
    as->zoom_out_button = as_button("\342\210\222", "Zoom out (scroll down, or minus)");
    g_object_set_data(G_OBJECT(as->zoom_out_button), "as-zoom-in", GINT_TO_POINTER(0));
    g_signal_connect(as->zoom_out_button, "clicked", G_CALLBACK(as_zoom_clicked), as);
    as->zoom_in_button = as_button("+", "Zoom in around the playhead (scroll up, or plus)");
    g_object_set_data(G_OBJECT(as->zoom_in_button), "as-zoom-in", GINT_TO_POINTER(1));
    g_signal_connect(as->zoom_in_button, "clicked", G_CALLBACK(as_zoom_clicked), as);

    gtk_box_pack_start(GTK_BOX(row), as->fit_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), as->zoom_out_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), as->zoom_in_button, FALSE, FALSE, 0);

    sep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
    gtk_box_pack_start(GTK_BOX(row), sep, FALSE, FALSE, 6);

    as->nudge_label = gtk_label_new("Nudge WAV");
    gtk_box_pack_start(GTK_BOX(row), as->nudge_label, FALSE, FALSE, 2);
    for(gint i = 0; i < 4; i++) {
        as->nudge_buttons[i] = as_button(nudge_labels[i], nudge_tips[i]);
        g_object_set_data(G_OBJECT(as->nudge_buttons[i]), "as-nudge", GINT_TO_POINTER(i));
        g_signal_connect(as->nudge_buttons[i], "clicked", G_CALLBACK(as_nudge_clicked), as);
        gtk_box_pack_start(GTK_BOX(row), as->nudge_buttons[i], FALSE, FALSE, 0);
    }

    as->apply_lock_button = as_button("Apply lock", "");
    g_signal_connect(as->apply_lock_button, "clicked", G_CALLBACK(as_apply_lock_clicked), as);
    gtk_box_pack_end(GTK_BOX(row), as->apply_lock_button, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(as), as->canvas, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(as), row, FALSE, FALSE, 0);

    as_sync_buttons(as);
}

GtkWidget *gvr_audio_sync_new(void)
{
    return GTK_WIDGET(g_object_new(GVR_TYPE_AUDIO_SYNC, NULL));
}
