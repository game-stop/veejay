/* veejay - Linux VeeJay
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
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <veejaycore/atomic.h>
#include <libveejay/vj-geometry.h>

/* motion analysis grid */
#define GEO_GW 64
#define GEO_GH 36
#define GEO_CELLS (GEO_GW * GEO_GH)
/* external points expire when not refreshed */
#define GEO_EXTERNAL_TIMEOUT_MS 1000

typedef struct {
    float x;
    float y;
} geo_pt_t;

/*
 * The analysis and the VIMS handlers run on the video producer thread; the
 * status writer reads the published results from another thread, field by
 * field, through atomics.
 */
static int geo_source = VJ_GEOMETRY_SOURCE_OFF;
static int geo_threshold = 24;
static int geo_min_size = 3;

static uint8_t geo_prev[GEO_CELLS];
static uint8_t geo_cur[GEO_CELLS];
static int geo_prev_valid = 0;
static int geo_prev_w = 0;
static int geo_prev_h = 0;

static geo_pt_t geo_external[VJ_GEOMETRY_MAX_POINTS];
static int geo_external_n = 0;
static long long geo_external_ms = 0;

static volatile int geo_out[9];

static long long geo_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long) ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static int geo_clampi(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

int vj_geometry_configure(int source, int threshold, int min_size)
{
    if(source < VJ_GEOMETRY_SOURCE_OFF || source > VJ_GEOMETRY_SOURCE_BOTH)
        return 0;
    if(threshold < 1 || threshold > 255 || min_size < 1 || min_size > 100)
        return 0;

    geo_source = source;
    geo_threshold = threshold;
    geo_min_size = min_size;
    geo_prev_valid = 0;

    if(source == VJ_GEOMETRY_SOURCE_OFF) {
        for(int i = 0; i < 9; i++)
            atomic_store_int(&geo_out[i], 0);
    }
    return 1;
}

int vj_geometry_set_points(const char *text)
{
    const char *p = text;
    char *end = NULL;
    int n = 0;

    while(p && *p && n < VJ_GEOMETRY_MAX_POINTS) {
        long x = strtol(p, &end, 10);
        if(end == p)
            break;
        p = end;
        long y = strtol(p, &end, 10);
        if(end == p)
            break;
        p = end;
        geo_external[n].x = (float) geo_clampi((int) x, 0, 1000);
        geo_external[n].y = (float) geo_clampi((int) y, 0, 1000);
        n++;
    }

    geo_external_n = n;
    geo_external_ms = geo_now_ms();
    return n;
}

/* downsample luma to the grid */
static void geo_downsample(const uint8_t *luma, int width, int height, int stride)
{
    for(int gy = 0; gy < GEO_GH; gy++) {
        const int y0 = (gy * height) / GEO_GH;
        const int y1 = ((gy + 1) * height) / GEO_GH;
        for(int gx = 0; gx < GEO_GW; gx++) {
            const int x0 = (gx * width) / GEO_GW;
            const int x1 = ((gx + 1) * width) / GEO_GW;
            /* sample a 2x2 lattice inside the cell */
            const int xa = x0 + (x1 - x0) / 4;
            const int xb = x0 + (3 * (x1 - x0)) / 4;
            const int ya = y0 + (y1 - y0) / 4;
            const int yb = y0 + (3 * (y1 - y0)) / 4;
            const int sum = luma[ya * stride + xa] + luma[ya * stride + xb] +
                            luma[yb * stride + xa] + luma[yb * stride + xb];
            geo_cur[gy * GEO_GW + gx] = (uint8_t) (sum >> 2);
        }
    }
}

/* connected motion regions on the grid -> centroids */
static int geo_find_blobs(geo_pt_t *pts, int max_pts)
{
    static uint8_t mask[GEO_CELLS];
    static int stack[GEO_CELLS];
    int n = 0;

    for(int i = 0; i < GEO_CELLS; i++) {
        const int d = abs((int) geo_cur[i] - (int) geo_prev[i]);
        mask[i] = (d >= geo_threshold) ? 1 : 0;
    }

    for(int i = 0; i < GEO_CELLS && n < max_pts; i++) {
        long sx = 0, sy = 0;
        int size = 0, top = 0;

        if(!mask[i])
            continue;

        mask[i] = 0;
        stack[top++] = i;

        while(top > 0) {
            const int c = stack[--top];
            const int cx = c % GEO_GW;
            const int cy = c / GEO_GW;
            sx += cx;
            sy += cy;
            size++;

            if(cx > 0 && mask[c - 1]) { mask[c - 1] = 0; stack[top++] = c - 1; }
            if(cx < GEO_GW - 1 && mask[c + 1]) { mask[c + 1] = 0; stack[top++] = c + 1; }
            if(cy > 0 && mask[c - GEO_GW]) { mask[c - GEO_GW] = 0; stack[top++] = c - GEO_GW; }
            if(cy < GEO_GH - 1 && mask[c + GEO_GW]) { mask[c + GEO_GW] = 0; stack[top++] = c + GEO_GW; }
        }

        if(size < geo_min_size)
            continue;

        pts[n].x = (float) (((double) sx / size + 0.5) * 1000.0 / GEO_GW);
        pts[n].y = (float) (((double) sy / size + 0.5) * 1000.0 / GEO_GH);
        n++;
    }

    return n;
}

static double geo_cross(const geo_pt_t *o, const geo_pt_t *a, const geo_pt_t *b)
{
    return (double) (a->x - o->x) * (b->y - o->y) - (double) (a->y - o->y) * (b->x - o->x);
}

static int geo_cmp(const void *a, const void *b)
{
    const geo_pt_t *p = a, *q = b;
    if(p->x != q->x)
        return p->x < q->x ? -1 : 1;
    if(p->y != q->y)
        return p->y < q->y ? -1 : 1;
    return 0;
}

/* convex hull (monotone chain); returns area and perimeter */
static void geo_hull(geo_pt_t *pts, int n, double *area, double *perimeter)
{
    geo_pt_t hull[2 * VJ_GEOMETRY_MAX_POINTS + 2];
    int k = 0;

    *area = 0.0;
    *perimeter = 0.0;
    if(n < 3)
        return;

    qsort(pts, (size_t) n, sizeof(geo_pt_t), geo_cmp);

    for(int i = 0; i < n; i++) {
        while(k >= 2 && geo_cross(&hull[k - 2], &hull[k - 1], &pts[i]) <= 0.0)
            k--;
        hull[k++] = pts[i];
    }
    for(int i = n - 2, t = k + 1; i >= 0; i--) {
        while(k >= t && geo_cross(&hull[k - 2], &hull[k - 1], &pts[i]) <= 0.0)
            k--;
        hull[k++] = pts[i];
    }

    for(int i = 0; i < k - 1; i++) {
        *area += (double) hull[i].x * hull[i + 1].y - (double) hull[i + 1].x * hull[i].y;
        *perimeter += hypot(hull[i + 1].x - hull[i].x, hull[i + 1].y - hull[i].y);
    }
    *area = fabs(*area) * 0.5;
}

static void geo_publish(int count, geo_pt_t *pts)
{
    double cx = 0.0, cy = 0.0, sxx = 0.0, syy = 0.0, sxy = 0.0;
    double area = 0.0, perimeter = 0.0;
    int votes[3] = { 0, 0, 0 };
    int zone = -1;
    int spread = 0, circularity = 0, elongation = 0;

    for(int i = 0; i < count; i++) {
        cx += pts[i].x;
        cy += pts[i].y;
        votes[geo_clampi((int) (pts[i].x * 3.0f / 1000.0f), 0, 2)]++;
    }

    if(count > 0) {
        cx /= count;
        cy /= count;

        for(int i = 0; i < count; i++) {
            const double dx = pts[i].x - cx;
            const double dy = pts[i].y - cy;
            sxx += dx * dx;
            syy += dy * dy;
            sxy += dx * dy;
        }
        sxx /= count;
        syy /= count;
        sxy /= count;
        spread = (int) lround(sqrt(sxx + syy));

        if(count >= 2) {
            /* eigenvalues of the covariance: 1 - minor/major */
            const double tr = sxx + syy;
            const double det = sxx * syy - sxy * sxy;
            const double disc = sqrt(fmax(0.0, tr * tr * 0.25 - det));
            const double l1 = tr * 0.5 + disc;
            const double l2 = tr * 0.5 - disc;
            if(l1 > 1e-9)
                elongation = (int) lround(1000.0 * (1.0 - fmax(0.0, l2) / l1));
        }

        zone = 0;
        if(votes[1] > votes[zone]) zone = 1;
        if(votes[2] > votes[zone]) zone = 2;

        geo_hull(pts, count, &area, &perimeter);
        if(perimeter > 1e-9)
            circularity = (int) lround(1000.0 * 4.0 * M_PI * area / (perimeter * perimeter));
    }

    atomic_store_int(&geo_out[0], geo_source);
    atomic_store_int(&geo_out[1], count);
    atomic_store_int(&geo_out[2], count ? (int) lround(cx) : 0);
    atomic_store_int(&geo_out[3], count ? (int) lround(cy) : 0);
    atomic_store_int(&geo_out[4], spread);
    atomic_store_int(&geo_out[5], (int) lround(area / 1000.0));
    atomic_store_int(&geo_out[6], geo_clampi(circularity, 0, 1000));
    atomic_store_int(&geo_out[7], geo_clampi(elongation, 0, 1000));
    atomic_store_int(&geo_out[8], zone);
}

void vj_geometry_process(const uint8_t *luma, int width, int height, int stride)
{
    geo_pt_t pts[VJ_GEOMETRY_MAX_POINTS];
    int n = 0;

    if(geo_source == VJ_GEOMETRY_SOURCE_OFF)
        return;

    if((geo_source & VJ_GEOMETRY_SOURCE_BLOBS) && luma &&
       width >= GEO_GW && height >= GEO_GH && stride >= width)
    {
        geo_downsample(luma, width, height, stride);
        if(geo_prev_valid && geo_prev_w == width && geo_prev_h == height)
            n = geo_find_blobs(pts, VJ_GEOMETRY_MAX_POINTS);
        memcpy(geo_prev, geo_cur, sizeof(geo_prev));
        geo_prev_valid = 1;
        geo_prev_w = width;
        geo_prev_h = height;
    }

    if(geo_source & VJ_GEOMETRY_SOURCE_EXTERNAL) {
        if(geo_external_n > 0 && geo_now_ms() - geo_external_ms > GEO_EXTERNAL_TIMEOUT_MS)
            geo_external_n = 0;
        for(int i = 0; i < geo_external_n && n < VJ_GEOMETRY_MAX_POINTS; i++)
            pts[n++] = geo_external[i];
    }

    geo_publish(n, pts);
}

void vj_geometry_get(vj_geometry_result_t *dst)
{
    dst->source      = atomic_load_int(&geo_out[0]);
    dst->count       = atomic_load_int(&geo_out[1]);
    dst->cx          = atomic_load_int(&geo_out[2]);
    dst->cy          = atomic_load_int(&geo_out[3]);
    dst->spread      = atomic_load_int(&geo_out[4]);
    dst->hull_area   = atomic_load_int(&geo_out[5]);
    dst->circularity = atomic_load_int(&geo_out[6]);
    dst->elongation  = atomic_load_int(&geo_out[7]);
    dst->zone        = atomic_load_int(&geo_out[8]);
}
