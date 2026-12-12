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
#ifndef VJ_GEOMETRY_H
#define VJ_GEOMETRY_H

#include <veejaycore/vj-msg.h>

/*
 * Group geometry: a set of points, from motion blobs found in the output
 * frame and/or from an external tracker, reduced to a few control signals
 * (count, centroid, spread, convex hull area, circularity, elongation and a
 * left/center/right majority vote).  Coordinates are 0..1000 across the frame.
 */

#define VJ_GEOMETRY_SOURCE_OFF      0
#define VJ_GEOMETRY_SOURCE_BLOBS    1
#define VJ_GEOMETRY_SOURCE_EXTERNAL 2
#define VJ_GEOMETRY_SOURCE_BOTH     3

#define VJ_GEOMETRY_MAX_POINTS     64

typedef struct {
    int source;
    int count;
    int cx;
    int cy;
    int spread;
    int hull_area;
    int circularity;
    int elongation;
    int zone;
} vj_geometry_result_t;

/* configure: source mode, motion threshold (1..255), minimum blob size in grid cells (1..100) */
int vj_geometry_configure(int source, int threshold, int min_size);
/* external points: "x y x y ...", 0..1000; an empty string clears them */
int vj_geometry_set_points(const char *text);
/* analyse one output frame (luma plane) */
void vj_geometry_process(const uint8_t *luma, int width, int height, int stride);
void vj_geometry_get(vj_geometry_result_t *dst);

#endif
