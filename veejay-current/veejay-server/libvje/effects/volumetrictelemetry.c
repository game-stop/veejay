/* 
 * Linux VeeJay
 *
 * Copyright(C)2026 Niels Elburg <nwelburg@gmail.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License , or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307 , USA.
 */

#include "common.h"
#include "volumetrictelemetry.h"
#include <math.h>
#include <stdint.h>
#include <veejaycore/vjmem.h>

#define VOLUMETRICPARAMS 13

#define P_FEEDBACK_MIX     0  
#define P_YAW_SPEED        1  
#define P_PITCH            2  
#define P_ZOOM             3  
#define P_INTERVAL         4  
#define P_THICKNESS        5  
#define P_Z_SCALE          6  
#define P_DEPOSIT          7  
#define P_MEMORY           8  
#define P_EROSION          9  
#define P_CHROMA           10 
#define P_COLOR_SHIFT      11 
#define P_GRID_DENSITY     12 

#define VT_MAX_RADIUS 16 /* P_THICKNESS max 32 */

typedef struct {
    int16_t sx;
    int16_t sy;
    int16_t u;
    int16_t v;
    float amp;
} vt_splat_t;

typedef struct {
    int w;
    int h;
    int len;

    int seeded;
    int frame;
    int eff_ready;

    double lfo_yaw;

    uint8_t *prev_y;
    uint8_t *height;
    uint8_t *height_next;

    uint8_t *trail_y;
    uint8_t *trail_u;
    uint8_t *trail_v;

    vt_splat_t *splat;   /* projected points, one slice of w entries per grid row */
    int *row_count;      /* valid points per grid row */
    int *bucket_start;   /* per screen-row bucket offsets into order[] */
    int *bucket_cur;
    int *order;          /* splat indices sorted by screen row, grid order within */

    // Smoothed parameters
    float eff_feedback_mix;
    float eff_yaw_speed;
    float eff_pitch;
    float eff_zoom;
    float eff_interval;
    float eff_thickness;
    float eff_z_scale;
    float eff_deposit;
    float eff_memory;
    float eff_erosion;
    float eff_chroma;
    float eff_color_shift;
    float eff_grid_density;
} volumetrictelemetry_t;

static inline int clampi(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline uint8_t sf_u8(int v) {
    return (uint8_t) clampi(v, 0, 255);
}

static inline int sf_abs_i(int v) {
    return v < 0 ? -v : v;
}

static inline int sf_blend(int oldv, int newv, int alpha) {
    return (oldv * (256 - alpha) + newv * alpha) >> 8;
}

static inline int sf_smooth_i(float *state, int target, float attack, float release) {
    float cur = *state;
    float diff = (float) target - cur;
    float step = diff >= 0.0f ? attack : release;
    float out = cur + diff * step;
    *state = out;
    return (int) (out + (out >= 0.0f ? 0.5f : -0.5f));
}

vj_effect *volumetrictelemetry_init(int w, int h)
{
    vj_effect *ve = (vj_effect *) vj_calloc(sizeof(vj_effect));
    if (!ve) return NULL;

    ve->num_params = VOLUMETRICPARAMS;
    ve->defaults = (int *) vj_calloc(sizeof(int) * ve->num_params);
    ve->limits[0] = (int *) vj_calloc(sizeof(int) * ve->num_params);
    ve->limits[1] = (int *) vj_calloc(sizeof(int) * ve->num_params);

    if (!ve->defaults || !ve->limits[0] || !ve->limits[1]) {
        free(ve->defaults);
        free(ve->limits[0]);
        free(ve->limits[1]);
        free(ve);
        return NULL;
    }

    ve->description = "Phosphor Hologram";
    ve->sub_format = 1;
    ve->extra_frame = 0;
    ve->has_user = 0;

    ve->defaults[P_FEEDBACK_MIX]   = 85;  
    ve->defaults[P_YAW_SPEED]      = 0; 
    ve->defaults[P_PITCH]          = 650; 
    ve->defaults[P_ZOOM]           = 60;  
    ve->defaults[P_INTERVAL]       = 16;  
    ve->defaults[P_THICKNESS]      = 4;   
    ve->defaults[P_Z_SCALE]        = 300; 
    ve->defaults[P_DEPOSIT]        = 62;  
    ve->defaults[P_MEMORY]         = 66;  
    ve->defaults[P_EROSION]        = 22;  
    ve->defaults[P_CHROMA]         = 80;   
    ve->defaults[P_COLOR_SHIFT]    = 500; 
    ve->defaults[P_GRID_DENSITY]   = 2;   

    ve->limits[0][P_FEEDBACK_MIX]   = 0;    ve->limits[1][P_FEEDBACK_MIX]   = 100;
    ve->limits[0][P_YAW_SPEED]      = 0;    ve->limits[1][P_YAW_SPEED]      = 1000;
    ve->limits[0][P_PITCH]          = 0;    ve->limits[1][P_PITCH]          = 1000;
    ve->limits[0][P_ZOOM]           = 0;    ve->limits[1][P_ZOOM]           = 100;
    ve->limits[0][P_INTERVAL]       = 4;    ve->limits[1][P_INTERVAL]       = 64;
    ve->limits[0][P_THICKNESS]      = 1;    ve->limits[1][P_THICKNESS]      = 32;
    ve->limits[0][P_Z_SCALE]        = 0;    ve->limits[1][P_Z_SCALE]        = 1000;
    ve->limits[0][P_DEPOSIT]        = 0;    ve->limits[1][P_DEPOSIT]        = 100;
    ve->limits[0][P_MEMORY]         = 0;    ve->limits[1][P_MEMORY]         = 100;
    ve->limits[0][P_EROSION]        = 0;    ve->limits[1][P_EROSION]        = 100;
    ve->limits[0][P_CHROMA]         = 0;    ve->limits[1][P_CHROMA]         = 100;
    ve->limits[0][P_COLOR_SHIFT]    = 0;    ve->limits[1][P_COLOR_SHIFT]    = 1000;
    ve->limits[0][P_GRID_DENSITY]   = 1;    ve->limits[1][P_GRID_DENSITY]   = 16;

    ve->param_description = vje_build_param_list(
        ve->num_params,
        "Phosphor Decay", "Rotational LFO", "Camera Pitch", "Hologram Scale",
        "Contour Interval", "Particle Size", "Elevation Scale", "Source Deposit",
        "Terrain Memory", "Erosion", "Chroma Saturation", "Depth Color Shift", "Cloud Density"
    );


    const vj_beat_param_hint_t beat_hints[] = {
        VJ_BEAT_HINT_V2(VJ_BEAT_MEMORY, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_ENVELOPE, VJ_BEAT_OP_MAP_RANGE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_SMOOTHSTEP, 40, 95, 68, 94, 220, 1400, 0, 1, 0, VJ_BEAT_COST_CHEAP, 72, 0, 0, VJ_BEAT_GROUP_NONE, 0),
        
        VJ_BEAT_HINT_V2(VJ_BEAT_SPEED, VJ_BEAT_F_REJECT | VJ_BEAT_F_STRUCTURAL, VJ_BEAT_SRC_NONE, VJ_BEAT_OP_NONE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_LINEAR, 0, 1000, 100, 100, 0, 0, 0, 0, 0, VJ_BEAT_COST_STRUCTURAL, 0, 0, 0, VJ_BEAT_GROUP_NONE, 0),
        
        VJ_BEAT_HINT_V2(VJ_BEAT_DRIFT, VJ_BEAT_F_REJECT | VJ_BEAT_F_STRUCTURAL, VJ_BEAT_SRC_NONE, VJ_BEAT_OP_NONE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_LINEAR, 0, 1000, 100, 100, 0, 0, 0, 0, 0, VJ_BEAT_COST_STRUCTURAL, 0, 0, 0, VJ_BEAT_GROUP_NONE, 0),
        
        VJ_BEAT_HINT_V2(VJ_BEAT_GEOMETRY_AMPLITUDE, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_LOW_ACTIVITY, VJ_BEAT_OP_MAP_RANGE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_SMOOTHSTEP, 30, 90, 58, 88, 120, 900, 0, 1, 0, VJ_BEAT_COST_CHEAP, 58, 0, 0, VJ_BEAT_GROUP_NONE, 0),
        
        VJ_BEAT_HINT_V2(VJ_BEAT_GRID_SIZE, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_ACTIVITY, VJ_BEAT_OP_MAP_RANGE, VJ_BEAT_POLARITY_NEGATIVE, VJ_BEAT_CURVE_EASE_OUT, 4, 32, 82, 100, 8, 520, 0, 2, 0, VJ_BEAT_COST_CHEAP, 84, 0, 0, VJ_BEAT_GROUP_NONE, 0),
        
        VJ_BEAT_HINT_V2(VJ_BEAT_DETAIL, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_HIGH_ACTIVITY, VJ_BEAT_OP_MAP_RANGE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_EASE_OUT, 1, 16, 92, 100, 8, 420, 0, 1, 0, VJ_BEAT_COST_CHEAP, 100, 0, 0, VJ_BEAT_GROUP_NONE, 0),
        
        VJ_BEAT_HINT_V2(VJ_BEAT_GEOMETRY_AMPLITUDE, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_SCRATCH_VELOCITY, VJ_BEAT_OP_OFFSET_BASE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_PUNCH, 300, 1000, 88, 100, 6, 260, 0, 2, 0, VJ_BEAT_COST_CHEAP, 96, 0, 0, VJ_BEAT_GROUP_NONE, 0),
        
        VJ_BEAT_HINT_V2(VJ_BEAT_SOURCE_MIX, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_SIGN_LOCK | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_ACTIVITY, VJ_BEAT_OP_OFFSET_BASE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_LINEAR, 30, 90, 72, 96, 40, 520, 0, 1, 0, VJ_BEAT_COST_CHEAP, 76, 0, 0, VJ_BEAT_GROUP_NONE, 0),
        
        VJ_BEAT_HINT_V2(VJ_BEAT_MEMORY, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_ENVELOPE, VJ_BEAT_OP_MAP_RANGE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_SMOOTHSTEP, 44, 96, 86, 100, 6, 440, 24, 1, 0, VJ_BEAT_COST_CHEAP, 86, 0, 0, VJ_BEAT_GROUP_NONE, 0),
        
        VJ_BEAT_HINT_V2(VJ_BEAT_TURBULENCE, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_ACTIVITY, VJ_BEAT_OP_MAP_RANGE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_SMOOTHSTEP, 10, 60, 70, 94, 100, 820, 0, 1, 0, VJ_BEAT_COST_CHEAP, 66, 0, 0, VJ_BEAT_GROUP_NONE, 0),
        
        VJ_BEAT_HINT_V2(VJ_BEAT_COLOR_AMOUNT, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_ENVELOPE, VJ_BEAT_OP_MAP_RANGE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_SMOOTHSTEP, 44, 100, 72, 96, 260, 1800, 0, 1, 0, VJ_BEAT_COST_CHEAP, 64, 0, 0, VJ_BEAT_GROUP_NONE, 0),
        
        VJ_BEAT_HINT_V2(VJ_BEAT_COLOR_PHASE, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_HIGH_ACTIVITY, VJ_BEAT_OP_MAP_RANGE, VJ_BEAT_POLARITY_POSITIVE, VJ_BEAT_CURVE_SMOOTHSTEP, 250, 750, 72, 96, 100, 820, 0, 2, 0, VJ_BEAT_COST_CHEAP, 62, 0, 0, VJ_BEAT_GROUP_NONE, 0),
        
        VJ_BEAT_HINT_V2(VJ_BEAT_DENSITY, VJ_BEAT_F_CONTINUOUS | VJ_BEAT_F_NO_ZERO_CROSS, VJ_BEAT_SRC_ACTIVITY, VJ_BEAT_OP_MAP_RANGE, VJ_BEAT_POLARITY_NEGATIVE, VJ_BEAT_CURVE_SMOOTHSTEP, 1, 8, 68, 94, 120, 900, 0, 1, 0, VJ_BEAT_COST_CHEAP, 60, 0, 0, VJ_BEAT_GROUP_NONE, 0)
    };

    ve->beat_hints = vje_build_beat_hint_list_v2(ve->num_params, beat_hints);

    return ve;
}

void *volumetrictelemetry_malloc(int w, int h)
{
    volumetrictelemetry_t *c = (volumetrictelemetry_t *) vj_calloc(sizeof(volumetrictelemetry_t));
    if (!c) return NULL;

    c->w = w;
    c->h = h;
    c->len = w * h;
    c->seeded = 0;
    c->frame = 0;
    c->eff_ready = 0;
    c->lfo_yaw = 0.0;

    size_t total_u8 = (size_t) c->len * 6;
    c->prev_y = (uint8_t *) vj_malloc(total_u8);
    c->splat = (vt_splat_t *) vj_malloc(sizeof(vt_splat_t) * (size_t) c->len);
    c->order = (int *) vj_malloc(sizeof(int) * (size_t) c->len);
    c->row_count = (int *) vj_calloc(sizeof(int) * (size_t) h);
    c->bucket_start = (int *) vj_calloc(sizeof(int) * (size_t) (h + 2 * VT_MAX_RADIUS + 2));
    c->bucket_cur = (int *) vj_calloc(sizeof(int) * (size_t) (h + 2 * VT_MAX_RADIUS + 2));
    if (!c->prev_y || !c->splat || !c->order || !c->row_count || !c->bucket_start || !c->bucket_cur) {
        volumetrictelemetry_free(c);
        return NULL;
    }

    c->height       = c->prev_y + (size_t) c->len;
    c->height_next  = c->prev_y + (size_t) c->len * 2;
    c->trail_y      = c->prev_y + (size_t) c->len * 3;
    c->trail_u      = c->prev_y + (size_t) c->len * 4;
    c->trail_v      = c->prev_y + (size_t) c->len * 5;

    for (int i = 0; i < c->len; i++) {
        c->prev_y[i] = c->trail_y[i] = 16;
        c->height[i] = c->height_next[i] = 96;
        c->trail_u[i] = c->trail_v[i] = 128;
    }

    return (void *) c;
}

void volumetrictelemetry_free(void *ptr)
{
    volumetrictelemetry_t *c = (volumetrictelemetry_t *) ptr;
    free(c->prev_y);
    free(c->splat);
    free(c->order);
    free(c->row_count);
    free(c->bucket_start);
    free(c->bucket_cur);
    free(c);
}

void volumetrictelemetry_apply(void *ptr, VJFrame *frame, int *args)
{
    volumetrictelemetry_t *c = (volumetrictelemetry_t *) ptr;

    int w = c->w;
    int h = c->h;
    int len = c->len;

    uint8_t *restrict Y = frame->data[0];
    uint8_t *restrict U = frame->data[1];
    uint8_t *restrict V = frame->data[2];

    uint8_t *restrict py = c->prev_y;
    uint8_t *restrict old_ht = c->height;
    uint8_t *restrict new_ht = c->height_next;
    uint8_t *restrict tr_y = c->trail_y;
    uint8_t *restrict tr_u = c->trail_u;
    uint8_t *restrict tr_v = c->trail_v;

    #pragma omp single
    {
        if (!c->eff_ready) {
            c->eff_feedback_mix = (float)args[P_FEEDBACK_MIX];
            c->eff_yaw_speed    = (float)args[P_YAW_SPEED];
            c->eff_pitch        = (float)args[P_PITCH];
            c->eff_zoom         = (float)args[P_ZOOM];
            c->eff_interval     = (float)args[P_INTERVAL];
            c->eff_thickness    = (float)args[P_THICKNESS];
            c->eff_z_scale      = (float)args[P_Z_SCALE];
            c->eff_deposit      = (float)args[P_DEPOSIT];
            c->eff_memory       = (float)args[P_MEMORY];
            c->eff_erosion      = (float)args[P_EROSION];
            c->eff_chroma       = (float)args[P_CHROMA];
            c->eff_color_shift  = (float)args[P_COLOR_SHIFT];
            c->eff_grid_density = (float)args[P_GRID_DENSITY];
            c->eff_ready = 1;
        } else {
            sf_smooth_i(&c->eff_feedback_mix, args[P_FEEDBACK_MIX], 0.150f, 0.110f);
            sf_smooth_i(&c->eff_yaw_speed,    args[P_YAW_SPEED],    0.050f, 0.050f);
            sf_smooth_i(&c->eff_pitch,        args[P_PITCH],        0.080f, 0.060f);
            sf_smooth_i(&c->eff_zoom,         args[P_ZOOM],         0.140f, 0.095f);
            sf_smooth_i(&c->eff_interval,     args[P_INTERVAL],     0.200f, 0.200f);
            sf_smooth_i(&c->eff_thickness,    args[P_THICKNESS],    0.200f, 0.200f);
            sf_smooth_i(&c->eff_z_scale,      args[P_Z_SCALE],      0.120f, 0.080f);
            sf_smooth_i(&c->eff_deposit,      args[P_DEPOSIT],      0.090f, 0.060f);
            sf_smooth_i(&c->eff_memory,       args[P_MEMORY],       0.060f, 0.045f);
            sf_smooth_i(&c->eff_erosion,      args[P_EROSION],      0.085f, 0.060f);
            sf_smooth_i(&c->eff_chroma,       args[P_CHROMA],       0.120f, 0.080f);
            sf_smooth_i(&c->eff_color_shift,  args[P_COLOR_SHIFT],  0.150f, 0.110f);
            sf_smooth_i(&c->eff_grid_density, args[P_GRID_DENSITY], 0.500f, 0.500f);
        }

        double yaw_step = (c->eff_yaw_speed / 1000.0) * 0.05;
        c->lfo_yaw = fmod(c->lfo_yaw + yaw_step, 2.0 * M_PI);
    }

    int deposit = (int)(c->eff_deposit + 0.5f);
    int memory = (int)(c->eff_memory + 0.5f);
    int erosion = (int)(c->eff_erosion + 0.5f);
    
    int ridge_gain = 48 + deposit;
    int upheaval_gain = 32 + deposit;
    int smooth_gain = 4 + ((erosion * 82) / 100);
    int feed = clampi(8 + ((deposit * (150 - (memory >> 1))) / 100), 0, 180);
    int settle = erosion >> 3;

    int fb_alpha = (int)(c->eff_feedback_mix * 2.56f);
    int interval = clampi((int)(c->eff_interval + 0.5f), 1, 64);
    int step_size = clampi((int)(c->eff_grid_density + 0.5f), 1, 16);
    
    int t_rad = (int)(c->eff_thickness + 0.5f) / 2;
    if (t_rad < 1) t_rad = 1;
    if (t_rad > VT_MAX_RADIUS) t_rad = VT_MAX_RADIUS;
    float max_r = (float)t_rad + 0.5f;

    float f_pitch = (c->eff_pitch / 1000.0f) * M_PI;
    
    float aspect = (float)w / (float)h;
    float fov = (c->eff_zoom / 100.0f) * 2.5f; 
    float z_mult = (c->eff_z_scale / 1000.0f) * 1.5f;
    
    float cos_y = cosf((float)c->lfo_yaw);
    float sin_y = sinf((float)c->lfo_yaw);
    float cos_p = cosf(f_pitch);
    float sin_p = sinf(f_pitch);
    
    int chroma_q = (int)(c->eff_chroma * 2.56f);
    float shift_rad = (c->eff_color_shift / 1000.0f) * M_PI * 2.0f;

    float scan_z = sinf((float)c->frame * 0.03f) * 0.8f * z_mult + (0.8f * z_mult);
    float time_f = (float)c->frame * 0.1f;

    #pragma omp for schedule(static)
    for (int y = 0; y < h; y++) {
        int row = y * w;
        int row_u = (y > 0 ? y - 1 : h - 1) * w;
        int row_d = (y < h - 1 ? y + 1 : 0) * w;
        int sy_row_u = (y > 0 ? y - 1 : y) * w;
        int sy_row_d = (y < h - 1 ? y + 1 : y) * w;

        for (int x = 0; x < w; x++) {
            int i = row + x;
            int hx_l = x > 0 ? x - 1 : w - 1;
            int hx_r = x < w - 1 ? x + 1 : 0;
            int sx_l = x > 0 ? x - 1 : x;
            int sx_r = x < w - 1 ? x + 1 : x;

            int old_h = old_ht[i];
            int avg_h = ((int)old_ht[row + hx_l] + (int)old_ht[row + hx_r] + 
                         (int)old_ht[row_u + x] + (int)old_ht[row_d + x]) >> 2;

            int edge = sf_abs_i((int)Y[row + sx_r] - (int)Y[row + sx_l]) +
                       sf_abs_i((int)Y[sy_row_d + x] - (int)Y[sy_row_u + x]);
            int motion = sf_abs_i((int)Y[i] - (int)py[i]);

            if (edge > 255) edge = 255;

            int ridge = (edge * ridge_gain) >> 7;
            int upheaval = (motion * upheaval_gain) >> 7;

            int target = clampi((int)Y[i] + ridge + upheaval - 24, 0, 255);
            int smoothed = old_h + (((avg_h - old_h) * smooth_gain) >> 8);
            int new_h_val = smoothed + (((target - smoothed) * feed) >> 8);

            if (settle > 0) new_h_val += ((128 - new_h_val) * settle) >> 8;

            new_ht[i] = sf_u8(new_h_val);
            py[i] = Y[i];
        }
    }

    #pragma omp single
    {
        uint8_t *tmp = c->height;
        c->height = c->height_next;
        c->height_next = tmp;
    }

    #pragma omp for schedule(static)
    for (int i = 0; i < len; i++) {
        tr_y[i] = sf_u8((tr_y[i] * fb_alpha) >> 8);
        tr_u[i] = sf_u8(128 + (((tr_u[i] - 128) * fb_alpha) >> 8));
        tr_v[i] = sf_u8(128 + (((tr_v[i] - 128) * fb_alpha) >> 8));
        
        Y[i] = 16;
        U[i] = 128;
        V[i] = 128;
    }

    /* Splatting runs in three phases so that every output pixel is written by
       exactly one thread, in an order that does not depend on the team size:
       1. project each grid row into its own slice of c->splat (disjoint),
       2. bucket the projected points by screen row (serial, sparse),
       3. each thread renders the output rows it owns from the buckets. */
    const int grid_rows = (h - 2 * step_size > 0) ? ((h - 2 * step_size - 1) / step_size) + 1 : 0;
    const int nbuckets = h + 2 * t_rad;
    vt_splat_t *restrict splat = c->splat;
    int *restrict row_count = c->row_count;
    int *restrict bucket_start = c->bucket_start;
    int *restrict bucket_cur = c->bucket_cur;
    int *restrict order = c->order;

    #pragma omp for schedule(dynamic, 8)
    for (int gy = 0; gy < grid_rows; gy++) {
        const int y = step_size + gy * step_size;
        float cy = ((float)y / h) - 0.5f;
        vt_splat_t *out = splat + (size_t)gy * w;
        int n = 0;

        for (int x = step_size; x < w - step_size; x += step_size) {
            int i = y * w + x;
            int z_int = c->height[i];

            if (z_int > 24) {
                int z_l = c->height[i - 1];
                int z_u = c->height[(y - 1) * w + x];
                int c_curr = z_int / interval;

                if (c_curr != (z_l / interval) || c_curr != (z_u / interval)) {

                    float cx = (((float)x / w) - 0.5f) * aspect;
                    float orig_z = ((float)z_int / 255.0f) * z_mult;

                    float rx = cx * cos_y - cy * sin_y;
                    float ry = cx * sin_y + cy * cos_y;
                    float rz = orig_z;

                    float px = rx;
                    float proj_y = ry * cos_p - rz * sin_p;
                    float pz = ry * sin_p + rz * cos_p;

                    float cam_dist = 1.8f;
                    float final_z = pz + cam_dist;

                    if (final_z < 0.05f)
                        continue;

                    int sx = (int)(((px * fov) / final_z) * w) + (w / 2);
                    int sy = (int)(((proj_y * fov) / final_z) * h) + (h / 2);

                    float dist_to_scan = fabsf(orig_z - scan_z);
                    float scan_intensity = fmaxf(0.0f, 1.0f - (dist_to_scan / 0.15f));

                    if (scan_intensity > 0.05f) {
                        float jitter = sinf(orig_z * 300.0f + time_f * 5.0f);
                        sx += (int)(jitter * scan_intensity * 14.0f); // Max 14px horizontal tear
                    }

                    if (sx + t_rad < 0 || sx - t_rad >= w || sy + t_rad < 0 || sy - t_rad >= h)
                        continue;

                    float shimmer = 0.6f + 0.4f * sinf(orig_z * 40.0f - time_f * 2.0f + px * 20.0f);
                    float depth_fade = fmaxf(0.0f, 1.0f - ((final_z - 0.5f) / 2.5f));
                    float hue = ((float)z_int / 255.0f) * M_PI * 4.0f + shift_rad;

                    out[n].sx = (int16_t) sx;
                    out[n].sy = (int16_t) sy;
                    out[n].u = (int16_t) (128 + (int)(cosf(hue) * chroma_q));
                    out[n].v = (int16_t) (128 + (int)(sinf(hue) * chroma_q));
                    out[n].amp = ((0.4f * shimmer) + (scan_intensity * 0.7f)) * depth_fade;
                    n++;
                }
            }
        }
        row_count[gy] = n;
    }

    #pragma omp single
    {
        memset(bucket_start, 0, sizeof(int) * (size_t)(nbuckets + 1));
        for (int gy = 0; gy < grid_rows; gy++) {
            const vt_splat_t *in = splat + (size_t)gy * w;
            for (int n = 0; n < row_count[gy]; n++)
                bucket_start[in[n].sy + t_rad + 1]++;
        }
        for (int b = 0; b < nbuckets; b++) {
            bucket_start[b + 1] += bucket_start[b];
            bucket_cur[b] = bucket_start[b];
        }
        for (int gy = 0; gy < grid_rows; gy++) {
            const vt_splat_t *in = splat + (size_t)gy * w;
            for (int n = 0; n < row_count[gy]; n++)
                order[bucket_cur[in[n].sy + t_rad]++] = gy * w + n;
        }
    }

    #pragma omp for schedule(dynamic, 8)
    for (int r = 0; r < h; r++) {
        uint8_t *ry_out = tr_y + (size_t)r * w;
        uint8_t *ru_out = tr_u + (size_t)r * w;
        uint8_t *rv_out = tr_v + (size_t)r * w;
        const int b_hi = (r + 2 * t_rad < nbuckets - 1) ? r + 2 * t_rad : nbuckets - 1;

        /* merge the buckets touching this row by grid index, so the splats
           land in the same order as a plain serial scan of the grid */
        int cur[2 * VT_MAX_RADIUS + 1];
        int end[2 * VT_MAX_RADIUS + 1];
        int dys[2 * VT_MAX_RADIUS + 1];
        int nlist = 0;

        for (int b = r; b <= b_hi; b++) {
            if (bucket_start[b] < bucket_start[b + 1]) {
                cur[nlist] = bucket_start[b];
                end[nlist] = bucket_start[b + 1];
                dys[nlist] = r - (b - t_rad);
                nlist++;
            }
        }

        while (nlist > 0) {
            int sel = 0;
            for (int j = 1; j < nlist; j++) {
                if (order[cur[j]] < order[cur[sel]])
                    sel = j;
            }

            const vt_splat_t *sp = &splat[order[cur[sel]]];
            const int dy = dys[sel];

            if (++cur[sel] == end[sel]) {
                nlist--;
                cur[sel] = cur[nlist];
                end[sel] = end[nlist];
                dys[sel] = dys[nlist];
            }

            {
                for (int dx = -t_rad; dx <= t_rad; dx++) {
                    float dist = sqrtf((float)(dx*dx + dy*dy));

                    if (dist <= max_r) {
                        int draw_x = sp->sx + dx;

                        if (draw_x >= 0 && draw_x < w) {
                            float dot_falloff = 1.0f - (dist / max_r);
                            int plot_luma = (int)(sp->amp * dot_falloff * 255.0f);

                            if (plot_luma > 0) {
                                ry_out[draw_x] = sf_u8(ry_out[draw_x] + plot_luma);
                                ru_out[draw_x] = sf_u8( sf_blend(ru_out[draw_x], sp->u, plot_luma) );
                                rv_out[draw_x] = sf_u8( sf_blend(rv_out[draw_x], sp->v, plot_luma) );
                            }
                        }
                    }
                }
            }
        }
    }

    #pragma omp for schedule(static)
    for (int i = 0; i < len; i++) {
        Y[i] = tr_y[i];
        U[i] = tr_u[i];
        V[i] = tr_v[i];
    }

    #pragma omp single
    c->frame++;
}