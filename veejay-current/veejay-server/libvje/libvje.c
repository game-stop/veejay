/* 
 * veejay  
 *
 * Copyright (C) 2000-2019 Niels Elburg <nwelburg@gmail.com>
 * 
 * This program is free software you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or at your option) any later version.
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
#include <config.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <veejaycore/vj-msg.h>
#include <veejaycore/defs.h>
#include <libvje/vje.h>
#include <libvje/libvje.h>

#include <libvje/internal.h>
#include <libavutil/pixfmt.h>
#include <veejaycore/avcommon.h>
#include <veejaycore/vjmem.h>
#include <veejaycore/yuvconv.h>
#include "effects/common.h"
#include <libplugger/plugload.h>
#include <veejaycore/vims.h>

#ifdef _OPENMP
#include <omp.h>
#endif

#ifdef STRICT_CHECKING
#include <assert.h>
#endif

#define MAX_EFFECTS 1024
#define NUM_CHAINS 2
#define MAX_ENTRY_PER_CHAIN 20

#define CHECK_BOUNDS(id) {\
    if( id < 0 || id >= MAX_EFFECTS )\
        return 0;\
}


#define VJE_SUMMARY_VERSION 2
#define VJE_SUMMARY_BEAT_HINT_WIDTH 61
#define VJ_BEAT_CLASS_COUNT (VJ_BEAT_LAST + 1)

typedef struct {
    void  (*fx_request_set_private)(void *ptr, void *priv);
    int fx_id;
    void *ptr;
    void *priv;
} used_by;

typedef struct {
    int fx_id;
    void *priv;
    used_by used[MAX_ENTRY_PER_CHAIN];
} vj_fx_priv_map_t;

static struct {
    vj_effect* (*fx_init)(int w, int h);
    void* (*fx_malloc)(int w, int h);
    void  (*fx_free)(void *ptr);
    int   (*prepare)(void *ptr, VJFrame *frame);
    uint8_t* (*get_bg)(void *ptr, unsigned int plane);
    void  (*fx_filter)(void *ptr, VJFrame *frame, int *args);
    void  (*fx_process)(void *ptr, VJFrame *A, VJFrame *B, int *args);
    int   (*fx_transition_ready)(void *ptr, int w, int h );
    int   (*fx_request_fx)(void);
    void  (*fx_request_set_private)(void *ptr, void *priv);
    int   fx_id;
} vj_fx[] = {
    { motionmap_init,motionmap_malloc,motionmap_free,motionmap_prepare,NULL,motionmap_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_MOTIONMAP },
    { zoom_init, zoom_malloc, zoom_free, NULL, NULL, zoom_apply, NULL, NULL,NULL,NULL,VJ_IMAGE_EFFECT_ZOOM },
    { widthmirror_init, widthmirror_malloc, widthmirror_free, NULL, NULL, widthmirror_apply, NULL, NULL, NULL,NULL,VJ_IMAGE_EFFECT_WIDTHMIRROR },
    { mirror_init, mirror_malloc,mirror_free,NULL,NULL, mirror_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_MIRRORREFLECT },
    { bathroom_init, bathroom_malloc, bathroom_free, NULL, NULL, bathroom_apply, NULL, NULL, NULL, NULL, VJ_IMAGE_EFFECT_BATHROOM },
    { whiteframe_init, whiteframe_malloc, whiteframe_free, NULL,NULL, NULL, whiteframe_apply,NULL, NULL,NULL,VJ_VIDEO_EFFECT_WHITEFRAME },
    { waterrippletv_init, waterrippletv_malloc, waterrippletv_free,NULL,NULL,waterrippletv_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_RIPPLETV },
    { water_init,water_malloc,water_free,NULL,NULL,NULL,water_apply, NULL,NULL,NULL, VJ_VIDEO_EFFECT_RIPPLETV },
    { videowall_init,videowall_malloc,videowall_free,NULL,NULL,NULL,videowall_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_VIDEOWALL },
    { videoplay_init,videoplay_malloc,videoplay_free,NULL,NULL,NULL,videoplay_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_VIDEOPLAY },
    { uvcorrect_init,uvcorrect_malloc,uvcorrect_free,NULL,NULL,uvcorrect_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_UVCORRECT},
    { tripplicity_init,tripplicity_malloc,tripplicity_free,NULL,NULL,NULL,tripplicity_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_TRIPPLICITY},
    { travelmatte_init,travelmatte_malloc,travelmatte_free,NULL,NULL,NULL,travelmatte_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_TRAVELMATTE},
    { transform_init,transform_malloc,transform_free,NULL,NULL,transform_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_TRANSFORM},
    { tracer_init,tracer_malloc,tracer_free,NULL, NULL,NULL,tracer_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_TRACER},
    { echotrace_init,echotrace_malloc,echotrace_free,NULL,NULL,echotrace_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_ECHOTRACE},
    { toalpha_init,toalpha_malloc,toalpha_free,NULL,NULL,toalpha_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_TOALPHA},
    { timedistort_init,timedistort_malloc,timedistort_free,NULL,NULL,timedistort_apply,NULL,NULL,timedistort_request_fx,timedistort_set_motionmap, VJ_IMAGE_EFFECT_TIMEDISTORT },
    { threshold_init,threshold_malloc,threshold_free,NULL,NULL,NULL,threshold_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_THRESHOLD },
    { swirl_init,swirl_malloc,swirl_free,NULL,NULL,swirl_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_SWIRL },
    { stretch_init,stretch_malloc,stretch_free,NULL,NULL,stretch_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_CREATIVESTRETCH },
    { squares_init,squares_malloc,squares_free,NULL,NULL,squares_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_SQUARES},
    { split_init,split_malloc,split_free,NULL,NULL,NULL,split_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_SPLIT},
    { solarize_init,solarize_malloc,solarize_free,NULL,NULL,solarize_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_SOLARIZE},
    { softblur_init,softblur_malloc,softblur_free,NULL,NULL,softblur_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_SOFTBLUR },
    { smuck_init,smuck_malloc,smuck_free,NULL,NULL,smuck_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_SMUCK },
    { smear_init,smear_malloc,smear_free,NULL,NULL,smear_apply,NULL,NULL,smear_request_fx,smear_set_motionmap, VJ_IMAGE_EFFECT_PIXELSMEAR },
    { slicer_init,slicer_malloc,slicer_free,NULL,NULL,NULL,slicer_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_SLICER },
    { slice_init,slice_malloc,slice_free,NULL,NULL,slice_apply,NULL,NULL,slice_request_fx, slice_set_motionmap, VJ_IMAGE_EFFECT_SLICE },
    { sinoids_init,sinoids_malloc,sinoids_free,NULL,NULL,sinoids_apply,NULL,NULL,sinoids_request_fx,sinoids_set_motionmap, VJ_IMAGE_EFFECT_SINOIDS },
    { scratcher_init,scratcher_malloc,scratcher_free,NULL,NULL,scratcher_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_SCRATCHER},
    { rotozoom_init,rotozoom_malloc,rotozoom_free,NULL,NULL,rotozoom_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_ROTOZOOM },
    { rotate_init,rotate_malloc,rotate_free,NULL,NULL,rotate_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_ROTATE },
    { ripple_init,ripple_malloc,ripple_free,NULL,NULL,ripple_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_RIPPLE },
    { fractalkaleido_init, fractalkaleido_malloc, fractalkaleido_free, NULL, NULL, fractalkaleido_apply, NULL, NULL, NULL, NULL, VJ_IMAGE_EFFECT_FRACTALKALEIDO},
    { tunnel_init,tunnel_malloc,tunnel_free,NULL,NULL,tunnel_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_TUNNEL },
    { escherdroste_init,escherdroste_malloc,escherdroste_free,NULL,NULL,escherdroste_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_EDROSTE },
    { topomorph_init,topomorph_malloc,topomorph_free,NULL,NULL,topomorph_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_TOPOMORPH },
    { edgefold_init,edgefold_malloc,edgefold_free,NULL,NULL,edgefold_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_EDGEFOLD },
    { virtualcamera_init,virtualcamera_malloc,virtualcamera_free,NULL,NULL,virtualcamera_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_VIRTUALCAMERA },
    { strobo_init,strobo_malloc,strobo_free,NULL,NULL,strobo_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_STROBOTSU },
    { spectralmotion_init,spectralmotion_malloc,spectralmotion_free,NULL,NULL,spectralmotion_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_SPECTRALMOTION},
    { falsecolors_init, falsecolors_malloc,falsecolors_free, NULL,NULL, falsecolors_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_FALSECOLORS },
    { chronofold_init, chronofold_malloc,chronofold_free, NULL,NULL, chronofold_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CHRONOFOLD },
    { chronocortex_init, chronocortex_malloc,chronocortex_free, NULL,NULL, chronocortex_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CHRONOCORTEX }, 
    { chronorain_init, chronorain_malloc,chronorain_free, NULL,NULL, chronorain_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CHRONORAIN },
    { chronovein_init, chronovein_malloc,chronovein_free, NULL,NULL, chronovein_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CHRONOVEIN },
    { chronoglass_init, chronoglass_malloc,chronoglass_free, NULL,NULL, chronoglass_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CHRONOGLASS },
    { chronomirror_init, chronomirror_malloc,chronomirror_free, NULL,NULL, chronomirror_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CHRONOMIRROR },
    { chronotesselation_init, chronotesselation_malloc,chronotesselation_free, NULL,NULL, chronotesselation_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CHRONOTESSELATION },
    { volumetrictelemetry_init, volumetrictelemetry_malloc,volumetrictelemetry_free, NULL,NULL, volumetrictelemetry_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_VOLUMETRICTELEMETRY },
    { shatter_init, shatter_malloc, shatter_free, NULL,NULL, shatter_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_SHATTER },
    { chronoetch_init, chronoetch_malloc,chronoetch_free, NULL,NULL, chronoetch_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CHRONOETCH },
    { radiantfissure_init, radiantfissure_malloc, radiantfissure_free, NULL,NULL, radiantfissure_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_RADIANTFISSURE },
    { meteorvector_init, meteorvector_malloc, meteorvector_free, NULL,NULL, meteorvector_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_METEORVECTOR },
    { blackhole_init, blackhole_malloc,blackhole_free, NULL,NULL, blackhole_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_BLACKHOLE },
    { pressurewave_init, pressurewave_malloc,pressurewave_free, NULL,NULL, pressurewave_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_PRESSUREWAVE},
    { tessaractslide_init, tessaractslide_malloc,tessaractslide_free, NULL,NULL, tessaractslide_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_TESSARACT},
    { bowshock_init, bowshock_malloc,bowshock_free, NULL,NULL, bowshock_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_BOWSHOCK},
    { darkmatter_init, darkmatter_malloc,darkmatter_free,NULL,NULL,darkmatter_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_DARKMATTER },
    { hyperfluid_init,hyperfluid_malloc,hyperfluid_free,NULL,NULL,hyperfluid_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_HYPERFLUID },
    { xraysolarization_init,xraysolarization_malloc,xraysolarization_free,NULL,NULL,xraysolarization_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_XRAYSOLARIZATION },
    { fractalbiome_init,fractalbiome_malloc,fractalbiome_free,NULL,NULL,fractalbiome_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_FRACTALBIOME },
    { fractalcrystal_init,fractalcrystal_malloc,fractalcrystal_free,NULL,NULL,fractalcrystal_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_FRACTALCRYSTAL },
    { fractalorganism_init,fractalorganism_malloc,fractalorganism_free,NULL,NULL,fractalorganism_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_FRACTALORGANISM },
    { livingsignalcolony_init, livingsignalcolony_malloc,livingsignalcolony_free, NULL,NULL,NULL,livingsignalcolony_apply,NULL,NULL,NULL, VJ_VIDEO_EFFECT_LIVINGSIGNALCOLONY },
    { shocksilk_init, shocksilk_malloc,shocksilk_free, NULL,NULL,shocksilk_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_SHOCKSILK },
    { eventhorizon_init, eventhorizon_malloc,eventhorizon_free, NULL,NULL, eventhorizon_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_EVENTHORIZON },
    { edgefoldtide_init, edgefoldtide_malloc,edgefoldtide_free, NULL,NULL, edgefoldtide_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_EDGEFOLDTIDE },
    { hyperfold_init, hyperfold_malloc,hyperfold_free, NULL,NULL, hyperfold_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_HYPERFOLD },
    { datamosh_init, datamosh_malloc,datamosh_free, NULL,NULL, datamosh_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_DATAMOSH },
    { slitscan_init, slitscan_malloc,slitscan_free, NULL,NULL, slitscan_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_SLITSCAN },
    { tomolight_init, tomolight_malloc,tomolight_free, NULL,NULL, tomolight_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_TOMOLIGHT },
    { kineticdisplay_init,kineticdisplay_malloc,kineticdisplay_free, NULL,NULL, kineticdisplay_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_KINETICDISPLAY },
    { mechanicalpixels_init,mechanicalpixels_malloc,mechanicalpixels_free, NULL,NULL, mechanicalpixels_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_MECHANICALPIXELS },
    { chromadrift_init, chromadrift_malloc,chromadrift_free, NULL,NULL, chromadrift_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CHROMADRIFT },
    { strataflight_init, strataflight_malloc,strataflight_free, NULL,NULL, strataflight_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_STRATAFLIGHT },
    { rgbkeysmooth_init,rgbkeysmooth_malloc,rgbkeysmooth_free,NULL,NULL,NULL,rgbkeysmooth_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_RGBKEYSMOOTH },
    { rgbkey_init,NULL,NULL,NULL,NULL,NULL,rgbkey_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_RGBKEY },
    { rgbchannel_init,NULL,NULL,NULL,NULL,rgbchannel_apply,NULL, NULL,NULL,NULL, VJ_IMAGE_EFFECT_RGBCHANNEL},
    { revtv_init,revtv_malloc,revtv_free,NULL,NULL,revtv_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_REVTV },
    { reflection_init, reflection_malloc,reflection_free,NULL,NULL, reflection_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_REFLECTION },
    { rawval_init,NULL,NULL,NULL,NULL,rawval_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_RAWVAL },
    { rawman_init,NULL,NULL,NULL,NULL,rawman_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_RAWMAN },
    { raster_init,NULL,NULL,NULL,NULL,raster_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_RASTER },
    { randnoise_init,NULL,NULL,NULL,NULL,randnoise_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_RANDNOISE },
    { radioactivetv_init,radioactivetv_malloc,radioactivetv_free,NULL,NULL,NULL,radioactivetv_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_RADIOACTIVE },
    { radialblur_init,radialblur_malloc,radialblur_free,NULL,NULL,radialblur_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_RADIALBLUR },
    { radcor_init,radcor_malloc,radcor_free,NULL,NULL,radcor_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_LENSCORRECTION },
   // { cali_init,cali_malloc,cali_free,NULL,NULL,cali_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_CALI },
    { posterize_init,NULL,NULL,NULL,NULL,posterize_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_POSTERIZE },
    { posterize2_init,NULL,NULL,NULL,NULL,posterize2_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_POSTERIZE2 },
    { porterduff_init,NULL,NULL,NULL,NULL,NULL,porterduff_apply,NULL,NULL,NULL, VJ_VIDEO_EFFECT_PORTERDUFF },
    { pixelsort_init,pixelsort_malloc,pixelsort_free,NULL,NULL,pixelsort_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_PIXELSORT },
    { pixelsortalpha_init,pixelsortalpha_malloc,pixelsortalpha_free,NULL,NULL,pixelsortalpha_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_PIXELSORTALPHA },
    { pixelate_init,NULL,NULL,NULL,NULL,pixelate_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_PIXELATE },
    { picinpic_init,picinpic_malloc,picinpic_free,NULL,NULL,NULL,picinpic_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_PICINPIC },
    { photoplay_init,photoplay_malloc,photoplay_free,NULL,NULL,photoplay_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_PHOTOPLAY },
    { pencilsketch_init,NULL,NULL,NULL,NULL,pencilsketch_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_PENCILSKETCH },
    { pencilsketch2_init,pencilsketch2_malloc,pencilsketch2_free,NULL,NULL,pencilsketch2_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_PENCILSKETCH2 },
    { overclock_init,overclock_malloc,overclock_free,NULL,NULL,overclock_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_OVERCLOCK },
    { opacitythreshold_init,opacitythreshold_malloc,opacitythreshold_free,NULL,NULL,NULL,opacitythreshold_apply,NULL,NULL,NULL, VJ_VIDEO_EFFECT_THRESHOLDSMOOTH },
    { opacity_init,NULL,NULL,NULL,NULL,NULL,opacity_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_OPACITY },
    { opacityadv_init,NULL,NULL,NULL,NULL,NULL,opacityadv_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_OPACITYADV },
    { noisepencil_init,noisepencil_malloc,noisepencil_free,NULL,NULL,noisepencil_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_NOISEPENCIL },
    { noiseadd_init,noiseadd_malloc,noiseadd_free,NULL,NULL,noiseadd_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_NOISEADD },
    { nervous_init,nervous_malloc,nervous_free,NULL,NULL,nervous_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_NERVOUS },
    { neighbours_init,neighbours_malloc,neighbours_free,NULL,NULL,neighbours_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_NEIGHBOUR },
    { neighbours2_init,neighbours2_malloc,neighbours2_free,NULL,NULL,neighbours2_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_NEIGHBOUR2 },
    { neighbours3_init,neighbours3_malloc,neighbours3_free,NULL,NULL,neighbours3_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_NEIGHBOUR3 },
    { neighbours4_init,neighbours4_malloc,neighbours4_free,NULL,NULL,neighbours4_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_NEIGHBOUR4 },
    { neighbours5_init,neighbours5_malloc,neighbours5_free,NULL,NULL,neighbours5_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_NEIGHBOUR5 },
    { tiler_init,tiler_malloc,tiler_free,NULL,NULL,tiler_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_TILER },
    { boxfit_init,boxfit_malloc,boxfit_free,NULL,NULL,boxfit_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_BOXFIT },
    { alienchromaflow_init,alienchromaflow_malloc,alienchromaflow_free,NULL,NULL,alienchromaflow_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_CIRCLEFIT },
    { chromaticdrift_init,chromaticdrift_malloc,chromaticdrift_free,NULL,NULL,chromaticdrift_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CHROMATICDRIFT },
    { chromawarp_init,chromawarp_malloc,chromawarp_free,NULL,NULL,chromawarp_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_BALLOONFIT },
    { warppers_init,warppers_malloc,warppers_free,NULL,NULL,warppers_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_WARPPERS },
    { spherize_init,spherize_malloc,spherize_free,NULL,NULL,spherize_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_SPHERIZE },
    { aquatex_init,aquatex_malloc,aquatex_free,NULL,NULL,aquatex_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_AQUATEX },
    { flower_init,flower_malloc,flower_free,NULL,NULL,flower_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_FLOWER },
    { negation_init,NULL,NULL,NULL,NULL,negation_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_NEGATION },
    { scanline_init,scanline_malloc,scanline_free,NULL,NULL,scanline_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_SCANLINE },
    { glitch_init,glitch_malloc,glitch_free,NULL,NULL,glitch_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_GLITCH },
    { sobel_init, sobel_malloc,sobel_free,NULL,NULL,sobel_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_SOBEL },
    { edgeglow_init,edgeglow_malloc,edgeglow_free,NULL,NULL, edgeglow_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_EDGEGLOW },
    { colortap_init,colortap_malloc,colortap_free,NULL,NULL,colortap_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_COLORTAP },
    { colortemp_init,NULL,NULL,NULL,NULL,colortemp_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_COLORTEMP },
    { cosmichue_init,NULL,NULL,NULL,NULL,cosmichue_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_COSMICHUE },
    { rainbowshift_init, NULL,NULL,NULL,NULL, rainbowshift_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_RAINBOWSHIFT },
    { vintagefilm_init,vintagefilm_malloc,vintagefilm_free,NULL,NULL, vintagefilm_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_VINTAGEFILM },
    { fragmenttv_init,fragmenttv_malloc,fragmenttv_free,NULL,NULL,fragmenttv_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_FRAGMENTTV },
    { mirrordistortion_init,mirrordistortion_malloc,mirrordistortion_free,NULL,NULL,mirrordistortion_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_MIRRORDISTORTION },
    { trimirror_init,trimirror_malloc,trimirror_free,NULL,NULL,trimirror_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_TRIMIRROR  },
    { hexmirror_init,hexmirror_malloc,hexmirror_free,NULL,NULL,hexmirror_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_HEXMIRROR },
    { shutterdrag_init,shutterdrag_malloc,shutterdrag_free,NULL,NULL,shutterdrag_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_SHUTTERDRAG },
    { pointilism_init,pointilism_malloc,pointilism_free,NULL,NULL,pointilism_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_POINTILISM },
    { smartblur_init,smartblur_malloc,smartblur_free,NULL,NULL,smartblur_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_SMARTBLUR },
    { wave_init,wave_malloc,wave_free,NULL,NULL,wave_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_WAVE },
    { ripplewave_init,ripplewave_malloc,ripplewave_free,NULL,NULL,ripplewave_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_RIPPLEWAVE },
    { luminouswave_init,luminouswave_malloc,luminouswave_free,NULL,NULL,luminouswave_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_LUMINOUSWAVE },
    { negatechannel_init,NULL,NULL,NULL,NULL,negatechannel_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_NEGATECHANNEL },
    { mtracer_init,mtracer_malloc,mtracer_free,NULL,NULL,NULL,mtracer_apply,NULL,NULL,NULL, VJ_VIDEO_EFFECT_MTRACER },
    { overlaymagic_init,NULL,NULL,NULL,NULL,NULL,overlaymagic_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_OVERLAYMAGIC },
    { melt_init, melt_malloc,melt_free,NULL,NULL, melt_apply, NULL, NULL, NULL, NULL,VJ_IMAGE_EFFECT_MELT },
    { meanfilter_init,meanfilter_malloc,meanfilter_free,NULL,NULL, meanfilter_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_MEANFILTER},
    { motionblur_init,motionblur_malloc,motionblur_free,NULL,NULL,motionblur_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_MOTIONBLUR },
    { camerabounce_init,camerabounce_malloc,camerabounce_free,NULL,NULL,camerabounce_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CAMERABOUNCE },
    { morphology_init,morphology_malloc,morphology_free,NULL,NULL,morphology_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_MORPHOLOGY },
    { mixtoalpha_init,NULL,NULL,NULL,NULL,NULL,mixtoalpha_apply,NULL,NULL,NULL, VJ_VIDEO_EFFECT_MIXTOALPHA }, 
    { mirrors_init,mirrors_malloc,mirrors_free,NULL,NULL,mirrors_apply,NULL,NULL,mirrors_request_fx,mirrors_set_motionmap, VJ_IMAGE_EFFECT_MIRRORS },
    { mirrors2_init,NULL,NULL,NULL,NULL,mirrors2_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_MIRROR },
    { medianfilter_init,medianfilter_malloc,medianfilter_free,NULL,NULL,medianfilter_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_MEDIANFILTER},
    { masktransition_init,NULL,NULL,NULL,NULL,NULL,masktransition_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_MASKTRANSITION },
    { maskstop_init,maskstop_malloc,maskstop_free,NULL,NULL,maskstop_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_MASKSTOP },
    { simplemask_init,NULL,NULL,NULL,NULL,NULL,simplemask_apply,NULL,NULL,NULL, VJ_VIDEO_EFFECT_MASK },
    { histomatch_init,histomatch_malloc,histomatch_free, NULL,NULL,NULL,histomatch_apply,NULL,NULL,NULL, VJ_VIDEO_EFFECT_HISTOMATCH },
    { shapewipe_init,shapewipe_malloc,shapewipe_free,NULL,NULL,NULL,shapewipe_apply,shapewipe_ready,NULL,NULL,VJ_VIDEO_EFFECT_SHAPEWIPE },
    { magicmirror_init,magicmirror_malloc,magicmirror_free,NULL,NULL,magicmirror_apply,NULL,NULL,magicmirror_request_fx,magicmirror_set_motionmap,VJ_IMAGE_EFFECT_MAGICMIRROR },
    { magicscratcher_init,magicscratcher_malloc,magicscratcher_free,NULL,NULL,magicscratcher_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_MAGICSCRATCHER },
    { lumamask_init,lumamask_malloc,lumamask_free,NULL,NULL,NULL,lumamask_apply,NULL,lumamask_requests_fx, lumamask_set_motionmap, VJ_VIDEO_EFFECT_LUMAMASK },
    { lumamagick_init,lumamagick_malloc,lumamagick_free,NULL,NULL,NULL,lumamagick_apply,NULL,NULL,NULL, VJ_VIDEO_EFFECT_LUMAMAGICK },
    { lumakey_init,NULL,NULL,NULL,NULL,NULL,lumakey_apply,NULL,NULL,NULL, VJ_VIDEO_EFFECT_LUMAKEY },
    { lumablend_init,NULL,NULL,NULL,NULL,NULL, lumablend_apply, NULL,NULL,NULL, VJ_VIDEO_EFFECT_LUMABLEND },
    { levelcorrection_init,levelcorrection_malloc,levelcorrection_free,NULL,NULL,levelcorrection_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_LEVELCORRECTION },
    { killchroma_init,NULL,NULL,NULL,NULL,killchroma_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_KILLCHROMA },
    { keyselect_init,keyselect_malloc,keyselect_free,NULL,NULL,NULL,keyselect_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_KEYSELECT },
    { isolate_init,isolate_malloc,isolate_free,NULL,NULL, isolate_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_ISOLATE },
    { iris_init, NULL,NULL,NULL,NULL,NULL, iris_apply,NULL,NULL,NULL, VJ_VIDEO_EFFECT_IRIS },
    { halftone_init,halftone_malloc,halftone_free,NULL,NULL,halftone_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_HALFTONE },
    { greyselect_init, greyselect_malloc,greyselect_free,NULL,NULL, greyselect_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_GREYSELECT },
    { ghost_init,ghost_malloc,ghost_free,NULL,NULL,ghost_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_GHOST },
    { gaussblur_init,gaussblur_malloc,gaussblur_free,NULL,NULL, gaussblur_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CHOKEMATTE },
    { gammacompr_init,gammacompr_malloc,gammacompr_free,NULL,NULL,gammacompr_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_GAMMACOMPR },
    { gamma_init,gamma_malloc,gamma_free,NULL,NULL,gamma_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_GAMMA },
    { frameborder_init,NULL,NULL,NULL,NULL,NULL,frameborder_apply,NULL,NULL,NULL, VJ_VIDEO_EFFECT_FRAMEBORDER },
    { flip_init,NULL,NULL,NULL,NULL,flip_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_FLIP },
    { flare_init, flare_malloc,flare_free,NULL,NULL,flare_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_FLARE },
    { fisheye_init, fisheye_malloc, fisheye_free,NULL,NULL,fisheye_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_FISHEYE },
    { fibdownscale_init, NULL,NULL,NULL,NULL, fibdownscale_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_FIBDOWNSCALE },
    { feathermask_init, feathermask_malloc, feathermask_free,NULL,NULL, feathermask_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_ALPHAFEATHERMASK },
    { integralblur_init, integralblur_malloc, integralblur_free,NULL,NULL, integralblur_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_INTEGRALBLUR },
    { enhancemask_init, enhancemask_malloc, enhancemask_free, NULL,NULL, enhancemask_apply,NULL,NULL, NULL,NULL, VJ_IMAGE_EFFECT_ENHANCEMASK },
    { emboss_init, emboss_malloc, emboss_free, NULL, NULL, emboss_apply, NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_EMBOSS },
    { dupmagic_init, NULL, NULL, NULL, NULL, NULL, dupmagic_apply, NULL, NULL, NULL, VJ_VIDEO_EFFECT_DUPMAGIC },
    { dotillism_init, dotillism_malloc, dotillism_free, NULL,NULL, dotillism_apply, NULL,NULL,NULL, NULL, VJ_IMAGE_EFFECT_DOTILLISM },
    { ghostwash_init, ghostwash_malloc, ghostwash_free, NULL,NULL, ghostwash_apply, NULL,NULL,NULL, NULL, VJ_IMAGE_EFFECT_GHOSTWASH },
    { plasmafeedback_init, plasmafeedback_malloc, plasmafeedback_free, NULL,NULL, plasmafeedback_apply, NULL,NULL,NULL, NULL, VJ_IMAGE_EFFECT_PLASMAFEEDBACK },
    { dither_init, dither_malloc, dither_free, NULL,NULL, dither_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_DITHER },
    { distortion_init, distortion_malloc, distortion_free, NULL, NULL, distortion_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_DISTORTION },
    { dissolve_init, NULL, NULL, NULL, NULL, NULL, dissolve_apply, NULL, NULL, NULL, VJ_VIDEO_EFFECT_DISSOLVE },
    { differencemap_init,differencemap_malloc,differencemap_free,NULL,NULL,NULL,differencemap_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_EXTDIFF },
    { diffimg_init,NULL,NULL,NULL,NULL,diffimg_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_DIFF },
    { diff_init,diff_malloc,diff_free,diff_prepare,NULL,NULL,diff_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_DIFF },
    { dices_init,dices_malloc,dices_free,NULL,NULL,dices_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_DICES },
    { gradientfield_init,gradientfield_malloc,gradientfield_free,NULL,NULL,gradientfield_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_GRADIENTFIELD },
    { deinterlace_init,NULL,NULL,NULL,NULL,deinterlace_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_DEINTERLACE },
    { cutstop_init,cutstop_malloc,cutstop_free,NULL,NULL,cutstop_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CUTSTOP },
    { crosspixel_init,crosspixel_malloc,crosspixel_free,NULL,NULL,crosspixel_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_CROSSPIXEL },
    { contrast_init,NULL,NULL,NULL,NULL,contrast_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_CONTRAST },
    { constantblend_init,NULL,NULL,NULL,NULL,constantblend_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CONSTANTBLEND },
    { complexthreshold_init,complexthreshold_malloc,complexthreshold_free,NULL,NULL,NULL,complexthreshold_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_COMPLEXTHRESHOLD },
    { complexsync_init,complexsync_malloc,complexsync_free,NULL,NULL,NULL,complexsync_apply,complexsync_ready,NULL,NULL,VJ_VIDEO_EFFECT_COMPLEXSYNC },
    { complexsaturation_init,NULL,NULL,NULL,NULL,complexsaturation_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_COMPLEXSATURATE },
    { complexopacity_init,NULL,NULL,NULL,NULL,NULL,complexopacity_apply,NULL,NULL,NULL, VJ_VIDEO_EFFECT_COMPLEXOPACITY },
    { complexinvert_init,NULL,NULL,NULL,NULL,complexinvert_apply,NULL,NULL,NULL,NULL,  VJ_IMAGE_EFFECT_COMPLEXINVERT },
    { colorshift_init,NULL,NULL,NULL,NULL,colorshift_apply, NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_COLORSHIFT },
    { colormap_init,NULL,NULL,NULL,NULL,colormap_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_COLORMAP },
    { colorhis_init,colorhis_malloc,colorhis_free,NULL,NULL,colorhis_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_COLORHIS },
    { color_init,NULL,NULL,NULL,NULL,color_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_COLORTEST },
    { coloradjust_init,NULL,NULL, NULL,NULL,coloradjust_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_COLORADJUST },
    { colmorphology_init,colmorphology_malloc,colmorphology_free,NULL,NULL,colmorphology_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_COLMORPH },
    { colflash_init,colflash_malloc,colflash_free,NULL,NULL,colflash_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_COLFLASH },
    { chromium_init,NULL,NULL,NULL,NULL,chromium_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_CHROMIUM },
    { chromascratcher_init,chromascratcher_malloc,chromascratcher_free,NULL,NULL,chromascratcher_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_CHROMASCRATCHER},
    { chromapalette_init,chromapalette_malloc,chromapalette_free,NULL,NULL,chromapalette_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_CHROMAPALETTE },
    { chromamagick_init,NULL,NULL,NULL,NULL,NULL,chromamagick_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_CHROMAMAGICK },
    { chameleon_init, chameleon_malloc,chameleon_free,chameleon_prepare,NULL,chameleon_apply,NULL,NULL,chameleon_request_fx,chameleon_set_motionmap,VJ_IMAGE_EFFECT_CHAMELEON},
    { chameleonblend_init, chameleonblend_malloc,chameleonblend_free, chameleonblend_prepare,NULL,NULL,chameleonblend_apply,NULL,chameleonblend_request_fx,chameleonblend_set_motionmap,VJ_VIDEO_EFFECT_CHAMBLEND},
    { cartonize_init,NULL,NULL,NULL,NULL,cartonize_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_CARTONIZE},
    { charcoalsketch_init,charcoalsketch_malloc,charcoalsketch_free,NULL,NULL,charcoalsketch_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_CHARCOAL},
    { bwselect_init,bwselect_malloc,bwselect_free,NULL,NULL,bwselect_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_BWSELECT },
    { bwotsu_init,bwotsu_malloc,bwotsu_free,NULL,NULL,bwotsu_apply,NULL,NULL,NULL,NULL, VJ_IMAGE_EFFECT_BWOTSU },
    { borders_init,NULL,NULL,NULL,NULL,borders_apply,NULL,NULL,NULL,NULL,VJ_VIDEO_EFFECT_BORDERS }, 
    { boids_init,boids_malloc,boids_free,NULL,NULL,boids_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_VIDBOIDS },
    { bloom_init,bloom_malloc,bloom_free,NULL,NULL,bloom_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_BLOOM },
    { blob_init,blob_malloc,blob_free,NULL,NULL,blob_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_VIDBLOB },
    { binaryoverlay_init,NULL,NULL,NULL,NULL,NULL,binaryoverlay_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_BINARYOVERLAY },
    { bgsubtractgauss_init,bgsubtractgauss_malloc,bgsubtractgauss_free,bgsubtractgauss_prepare,bgsubtractgauss_get_bg_frame,bgsubtractgauss_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_BGSUBTRACTGAUSS},
    { bgsubtract_init,bgsubtract_malloc,bgsubtract_free,bgsubtract_prepare,bgsubtract_get_bg_frame,bgsubtract_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_BGSUBTRACT},
    { bgpush_init,bgpush_malloc,bgpush_free,bgpush_prepare,bgpush_get_bg_frame,bgpush_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_BGPUSH},
    { baltantv_init,baltantv_malloc,baltantv_free,NULL,NULL,baltantv_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_BALTANTV},
    { average_init,average_malloc,average_free,NULL,NULL,average_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_AVERAGE},
    { average_blend_init,average_blend_malloc,average_blend_free,NULL,NULL,NULL,average_blend_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_AVERAGEBLEND },
    { autoeq_init,autoeq_malloc,autoeq_free,NULL,NULL,autoeq_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_AUTOEQ },
    { alphatransition_init, NULL,NULL,NULL,NULL,NULL,alphatransition_apply, NULL,NULL,NULL,VJ_VIDEO_EFFECT_ALPHATRANSITION },
    { alphaselect_init,NULL,NULL,NULL,NULL,alphaselect_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_ALPHASELECT },
    { alphanegate_init, NULL,NULL,NULL,NULL, alphanegate_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_ALPHANEGATE },
    { alphaflatten_init,NULL,NULL,NULL,NULL,alphaflatten_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_ALPHAFLATTEN },
    { alphafill_init,NULL,NULL,NULL,NULL,alphafill_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_ALPHAFILL },
    { alphadampen_init,NULL,NULL,NULL,NULL,alphadampen_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_ALPHADAMPEN },
    { alphablend_init,NULL,NULL,NULL,NULL,NULL,alphablend_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_ALPHABLEND },
    { alpha2img_init,NULL,NULL,NULL,NULL,alpha2img_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_ALPHA2IMG },
    { wipe_init,wipe_malloc,wipe_free,NULL,NULL,NULL,wipe_apply,wipe_ready,NULL,NULL,VJ_VIDEO_EFFECT_WIPE },
    { vbar_init,vbar_malloc,vbar_free,NULL,NULL,NULL,vbar_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_VBAR },
    { transop_init,transop_malloc,transop_free,NULL,NULL,NULL,transop_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_TRANSOP },
    { transline_init,transline_malloc,transline_free,NULL,NULL,NULL,transline_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_LINE },
    { transcarot_init,transcarot_malloc,transcarot_free,NULL,NULL,NULL,transcarot_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_CAROT },
    { transblend_init,transblend_malloc,transblend_free,NULL,NULL,NULL,transblend_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_TRANSBLEND },
    { channeloverlay_init,NULL,NULL,NULL,NULL,NULL,channeloverlay_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_CHANNELOVERLAY },
    { fadecolorrgb_init,fadecolorrgb_malloc,fadecolorrgb_free,NULL,NULL,fadecolorrgb_apply,NULL,NULL,NULL,NULL,VJ_VIDEO_EFFECT_FADECOLORRGB },
    { fadecolor_init,fadecolor_malloc,fadecolor_free,NULL,NULL,fadecolor_apply,NULL,NULL,NULL,NULL,VJ_VIDEO_EFFECT_FADECOLOR },
    { bar_init,bar_malloc,bar_free,NULL,NULL,NULL,bar_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_3BAR },
    { flashopacity_init,flashopacity_malloc,flashopacity_free,NULL,NULL,NULL,flashopacity_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_FLASHOPACITY },
    { buffer_init,buffer_malloc,buffer_free,NULL,NULL,buffer_apply,NULL, NULL,NULL,NULL,VJ_IMAGE_EFFECT_BUFFER },
    { blackreplace_init,NULL,NULL,NULL,NULL,blackreplace_apply,NULL,NULL,NULL,NULL,VJ_IMAGE_EFFECT_BLACKREPLACE },
    { darkreplace_init,darkreplace_malloc,darkreplace_free,NULL,NULL,NULL,darkreplace_apply,NULL,NULL,NULL,VJ_VIDEO_EFFECT_DARKREPLACEMIX },
    { morphologymixer_init, morphologymixer_malloc, morphologymixer_free, NULL,NULL,NULL, morphologymixer_apply, NULL,NULL,NULL, VJ_VIDEO_EFFECT_MORPHOLOGY },
    { shattermix_init, shattermix_malloc, shattermix_free, NULL,NULL,NULL, shattermix_apply, NULL,NULL,NULL, VJ_VIDEO_EFFECT_SHATTERMIX },
    { NULL,NULL,NULL,NULL,NULL, NULL,NULL,NULL,NULL,NULL, 0},

};

static int *vj_fx_map = NULL;
static vj_effect **vj_effect_map = NULL;
static vj_fx_priv_map_t **vj_fx_priv_chain = NULL;
static int num_fx = 0;
static int VJ_INTERNAL = 0;
static int LAST_ID = 0;
static VJFrame *vj_fx_bg = NULL;

uint8_t  pixel_Y_hi_ = 235;
uint8_t  pixel_U_hi_ = 240;
uint8_t  pixel_Y_lo_ = 16;
uint8_t  pixel_U_lo_ = 16;

static int  vje_quality_ = 0;

static void vje_global_store(int chain_id, int entry, int fx_id, void *ptr);
static int vje_global_couple(int chain_id, int ref_id, int fx_id, void *ptr);
static void vje_global_uncouple(void *ptr);
static void vje_global_clear(void *ptr);

void    vje_set_quality(int quality) {
    switch( quality ) {
        case 0:
            vje_quality_ = quality;
        break;
        case 1:
            vje_quality_ = quality;
        break;
    }
}

int     vje_get_quality(void) {
    return vje_quality_;
}

void    vje_set_bg(VJFrame *bg)
{
    if(vj_fx_bg == NULL) {
        vj_fx_bg = vj_calloc(sizeof(VJFrame));
    }
    else {
        if(vj_fx_bg->data[0]) {
            free(vj_fx_bg->data[0]);
            vj_fx_bg->data[0] = NULL;
        }
    }

    veejay_memcpy(vj_fx_bg, bg, sizeof(VJFrame));
    
    vj_fx_bg->data[0] = (uint8_t*) vj_malloc( sizeof(uint8_t) * ( bg->len * 3 ) ); // enough space to hold 4:4:4
    vj_fx_bg->data[1] = vj_fx_bg->data[0] + bg->len;
    vj_fx_bg->data[2] = vj_fx_bg->data[1] + bg->len;
    vj_fx_bg->data[3] = NULL;

    veejay_memcpy( vj_fx_bg->data[0], bg->data[0], bg->len );
    veejay_memcpy( vj_fx_bg->data[1], bg->data[1], bg->uv_len );
    veejay_memcpy( vj_fx_bg->data[2], bg->data[2], bg->uv_len );

    veejay_msg(VEEJAY_MSG_DEBUG, "Frame stored in FX process chain as background frame");
}

unsigned int	get_pixel_range_min_Y(void) {
	return pixel_Y_lo_;
}
unsigned int	get_pixel_range_min_UV(void) {
	return pixel_U_lo_;
}

static int rgb_parameter_conversion_type_ = GIMP_RGB;

void vje_set_rgb_parameter_conversion_type( int full_range ) 
{
    if(full_range) {
        rgb_parameter_conversion_type_ = GIMP_RGB;
    }
    else {
        rgb_parameter_conversion_type_ = CCIR601_RGB;
    }
}

int vje_get_rgb_parameter_conversion_type(void) {
    return rgb_parameter_conversion_type_;
}

void	vje_set_pixel_range(uint8_t Yhi,uint8_t Uhi, uint8_t Ylo, uint8_t Ulo)
{
	pixel_Y_hi_ = Yhi;
	pixel_U_hi_ = Uhi;
	pixel_U_lo_ = Ylo;
	pixel_Y_lo_ = Ulo;
}

int vje_init(int w, int h)
{   
    int i;
    vj_fx_map = (int*) vj_malloc( sizeof(int) * MAX_EFFECTS );
    if(vj_fx_map == NULL)
        return 0;
    vj_effect_map = (vj_effect**) vj_calloc(sizeof(vj_effect*) * MAX_EFFECTS);
    if(!vj_effect_map)
        return 0;
    vj_fx_priv_chain = (vj_fx_priv_map_t**) vj_calloc(sizeof(vj_fx_priv_map_t*) * NUM_CHAINS * MAX_ENTRY_PER_CHAIN );
    if(!vj_fx_priv_chain) 
        return 0;
    
    for( i = 0; i < MAX_EFFECTS; i ++ )
        vj_fx_map[i] = -1;

    for( i = 0; vj_fx[i].fx_id != 0; i ++ ) {
        vj_fx_map[ vj_fx[i].fx_id ] = i;
        vj_effect_map[ i ] = vj_fx[i].fx_init(w,h);
        num_fx ++;
        if( vj_fx[i].fx_id > LAST_ID ) {
            LAST_ID = vj_fx[i].fx_id;
        }
    }

    for( i = 0; i < (NUM_CHAINS * MAX_ENTRY_PER_CHAIN); i ++ ) {
        vj_fx_priv_chain[i] = vj_calloc(sizeof(vj_fx_priv_map_t));
    } 

    VJ_INTERNAL = num_fx;

    int n_plugs = plug_sys_detect_plugins();
    const int p_stop = num_fx + n_plugs;
    int offset = num_fx;
    for( i = num_fx; i < p_stop; i ++ ) {
        vj_effect_map[i] = plug_get_plugin( i - offset );
        vj_effect_map[i]->is_plugin = 1;
        vj_fx_map[ VJ_PLUGIN + (i - offset) ] = VJ_INTERNAL + (i - offset);
        LAST_ID = VJ_PLUGIN + ( i - offset );
        num_fx ++;
    }   


#ifdef _OPENMP
    //omp_set_dynamic(0);
    //omp_set_max_active_levels(1);
#endif

    init_sqrt_map_pixel_values();

    plug_sys_init( PIX_FMT_YUVA444P, w,h, 0 );

    veejay_msg(VEEJAY_MSG_DEBUG, "[PRODUCER] Have %d FX", num_fx);

    return 1;
}

int vje_get_plugin_id(int fx_id)
{
    return (vj_fx_map[ fx_id ] - VJ_INTERNAL);
}

void *vje_fx_malloc(int fx_id, int chain_id, int entry, int w, int h, int *error )
{
    if( fx_id >= VJ_PLUGIN )
        return plug_activate( vj_fx_map[ fx_id  ] );
   
    int idx = vj_fx_map[ fx_id ];
    if( vj_fx[ idx ].fx_malloc == NULL ) {
        *error = 0;
        return NULL;
    }

    void *ptr = vj_fx[ idx ].fx_malloc( w, h );
    if( ptr == NULL ) {
        *error = 1;
        return NULL;
    }
    
    if( vj_effect_map[ idx ]->global ) {
        vje_global_store( chain_id, entry, fx_id, ptr );
    }
    else {
        if( vj_fx[ idx ].fx_request_fx != NULL ) {
            int req_fx_id = vj_fx[ idx ].fx_request_fx();
            vje_global_couple( chain_id, req_fx_id, fx_id, ptr ); //FIXME: design error in coupling
        }
    }

    *error = 0;
    return ptr;
}

void vje_fx_free( int fx_id, int chain_id, int entry, void *ptr )
{
    if( fx_id >= VJ_PLUGIN ) {
        plug_deactivate( ptr );
    }
    else {
        int idx = vj_fx_map[ fx_id ];
        const int is_global = (vj_effect_map[idx] && vj_effect_map[idx]->global);

        if(is_global)
            vje_global_clear( ptr );
        else
            vje_global_uncouple( ptr );

        if( vj_fx[ idx ].fx_free != NULL )
            vj_fx[ idx ].fx_free( ptr );
    }
}

static void vje_fx_plugin_apply( int plug_id, void *ptr, VJFrame *A, VJFrame *B, int *args, vj_effect *fx )
{
    int n = plug_get_num_input_channels( plug_id );
    int i;

    if( plug_is_frei0r( ptr ) ) {
        plug_set_parameters( ptr, fx->num_params, args );
    }
    else {
        for( i = 0; i < fx->num_params; i ++ ) {
            plug_set_parameter( ptr, i, 1, &(args[i]));
        }
    }

    if( n >= 1 )
        plug_push_frame( ptr, 0, 0, A );
    if( n >= 2 )
        plug_push_frame( ptr, 0, 1, B );

    if( plug_get_num_output_channels( plug_id ) > 0 )
        plug_push_frame( ptr, 1, 0, A );

    plug_process( ptr, A->timecode );
}

int vje_fx_needs_instance(int fx_id)
{
    if(fx_id <= 0 || fx_id >= MAX_EFFECTS)
        return 0;

    const int idx = vj_fx_map[ fx_id ];
    if(idx < 0 || idx >= MAX_EFFECTS)
        return 0;

    return vj_fx[idx].fx_malloc != NULL;
}

void vje_fx_apply_collective( int fx_id, void *ptr, VJFrame *A, VJFrame *B, int *args )
{
    vje_fx_apply(fx_id, ptr, A, B, args);
}

#ifdef _OPENMP
typedef struct {
    int fx_id;
    void *instance;
    int args[16];
} vje_benchmark_fx_t;

static double vje_benchmark_now(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double) ts.tv_sec + ((double) ts.tv_nsec * 1.0e-9);
}

static double vje_benchmark_sample(VJFrame *frame, vje_benchmark_fx_t *chain,
                                   int chain_len, int threads, int frames)
{
    double started = 0.0;
    double elapsed = 0.0;

#pragma omp parallel num_threads(threads) shared(started, elapsed)
    {
        for(int warmup = 0; warmup < 3; warmup++) {
            for(int effect = 0; effect < chain_len; effect++)
                vje_fx_apply_collective(chain[effect].fx_id, chain[effect].instance,
                                        frame, NULL, chain[effect].args);
        }

#pragma omp single
        started = vje_benchmark_now();

        for(int frame_num = 0; frame_num < frames; frame_num++) {
            for(int effect = 0; effect < chain_len; effect++)
                vje_fx_apply_collective(chain[effect].fx_id, chain[effect].instance,
                                        frame, NULL, chain[effect].args);
        }

#pragma omp single
        elapsed = vje_benchmark_now() - started;
    }

    return elapsed;
}
#endif

int vje_benchmark_threads(int width, int height)
{
#ifndef _OPENMP
    veejay_msg(VEEJAY_MSG_WARNING,
               "FX thread benchmark skipped: this build has no OpenMP support");
    return 0;
#else
    static const int effect_ids[] = {
        VJ_IMAGE_EFFECT_EMBOSS,
        VJ_IMAGE_EFFECT_SOFTBLUR,
        VJ_IMAGE_EFFECT_SOBEL
    };
    enum { CHAIN_LEN = 3, SAMPLES = 3, FRAMES = 12 };
    vje_benchmark_fx_t chain[CHAIN_LEN];
    double results[3] = { 0.0, 0.0, 0.0 };
    int candidates[3];
    int candidate_count = 0;
    int cpu_count = omp_get_num_procs();
    int recommended = -1;
    VJFrame *frame = NULL;
    uint8_t *pixels = NULL;
    int initialized = 0;

    if(width < 64)
        width = 64;
    if(height < 64)
        height = 64;
    if(cpu_count < 1)
        cpu_count = 1;

    const int requested[] = { 6, cpu_count / 2, cpu_count - 1 };
    for(int index = 0; index < 3; index++) {
        int threads = requested[index];
        if(threads < 1)
            threads = 1;
        if(threads > cpu_count)
            threads = cpu_count;

        int duplicate = 0;
        for(int seen = 0; seen < candidate_count; seen++) {
            if(candidates[seen] == threads)
                duplicate = 1;
        }
        if(!duplicate)
            candidates[candidate_count++] = threads;
    }

    memset(chain, 0, sizeof(chain));
    if(!vje_init(width, height)) {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to initialize effects for benchmark");
        return 0;
    }

    frame = yuv_yuv_template(NULL, NULL, NULL, width, height, PIX_FMT_YUVJ422P);
    if(!frame)
        goto cleanup;

    const size_t pixel_bytes = (size_t) frame->len + ((size_t) frame->uv_len * 2u);
    pixels = (uint8_t *) vj_malloc(pixel_bytes);
    if(!pixels)
        goto cleanup;

    frame->data[0] = pixels;
    frame->data[1] = pixels + frame->len;
    frame->data[2] = frame->data[1] + frame->uv_len;
    for(int pixel = 0; pixel < frame->len; pixel++)
        frame->data[0][pixel] = (uint8_t) ((pixel * 13 + pixel / width) & 0xff);
    memset(frame->data[1], 96, (size_t) frame->uv_len);
    memset(frame->data[2], 160, (size_t) frame->uv_len);

    for(int effect = 0; effect < CHAIN_LEN; effect++) {
        int error = 0;
        chain[effect].fx_id = effect_ids[effect];
        chain[effect].instance = vje_fx_malloc(effect_ids[effect], 0, effect,
                                                width, height, &error);
        if(error || !chain[effect].instance)
            goto cleanup;
        initialized++;

        const int parameters = vje_get_num_params(effect_ids[effect]);
        if(parameters > (int) (sizeof(chain[effect].args) / sizeof(chain[effect].args[0])))
            goto cleanup;
        for(int parameter = 0; parameter < parameters; parameter++)
            chain[effect].args[parameter] = vje_get_param_default(effect_ids[effect], parameter);
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "FX thread benchmark %dx%d: Emboss, Soft Blur, Sobel (%d frames, %d samples)",
               width, height, FRAMES, SAMPLES);

    for(int candidate = 0; candidate < candidate_count; candidate++) {
        double samples[SAMPLES];
        for(int sample = 0; sample < SAMPLES; sample++)
            samples[sample] = vje_benchmark_sample(frame, chain, CHAIN_LEN,
                                                   candidates[candidate], FRAMES);

        if(samples[0] > samples[1]) { double swap = samples[0]; samples[0] = samples[1]; samples[1] = swap; }
        if(samples[1] > samples[2]) { double swap = samples[1]; samples[1] = samples[2]; samples[2] = swap; }
        if(samples[0] > samples[1]) { double swap = samples[0]; samples[0] = samples[1]; samples[1] = swap; }
        results[candidate] = samples[1];

        veejay_msg(VEEJAY_MSG_INFO,
                   "  %2d threads: %7.2f ms/frame, %7.2f frames/s",
                   candidates[candidate],
                   results[candidate] * 1000.0 / FRAMES,
                   FRAMES / results[candidate]);
    }

    int fastest = 0;
    for(int candidate = 1; candidate < candidate_count; candidate++) {
        if(results[candidate] < results[fastest])
            fastest = candidate;
    }

    recommended = fastest;
    const double near_fastest = results[fastest] * 1.03;
    for(int candidate = 0; candidate < candidate_count; candidate++) {
        if(results[candidate] <= near_fastest &&
           candidates[candidate] < candidates[recommended])
            recommended = candidate;
    }

    veejay_msg(VEEJAY_MSG_INFO,
               "Recommended maximum: VEEJAY_MULTITHREAD_TASKS=%d%s",
               candidates[recommended],
               recommended != fastest ? " (within 3% of fastest, using fewer CPUs)" : "");

cleanup:
    for(int effect = 0; effect < initialized; effect++)
        vje_fx_free(chain[effect].fx_id, 0, effect, chain[effect].instance);
    free(pixels);
    free(frame);

    if(initialized != CHAIN_LEN || recommended < 0) {
        veejay_msg(VEEJAY_MSG_ERROR, "Unable to prepare FX thread benchmark chain");
        return 0;
    }
    return candidates[recommended];
#endif
}

void vje_fx_apply( int fx_id, void *ptr, VJFrame *A, VJFrame *B, int *args )
{
    int idx = vj_fx_map[ fx_id ];
    vj_effect *fx = vj_effect_map [ idx ];

#ifdef STRICT_CHECKING
    assert( args != NULL );
#endif

    if(fx_id >= VJ_PLUGIN) {
        vje_fx_plugin_apply( idx, ptr, A, B, args, fx );
    }
    else {
        if(fx->extra_frame) {
#ifdef STRICT_CHECKING
            assert( vj_fx[ idx ].fx_process != NULL );
#endif
            vj_fx[ idx ].fx_process( ptr, A, B, args );
        } else {
#ifdef STRICT_CHECKING
            assert( vj_fx[ idx ].fx_filter != NULL );
#endif
            vj_fx[ idx ].fx_filter( ptr, A, args );
        }
    }
}

void vje_fx_prepare( int fx_id, void *ptr, VJFrame *A )
{
    int idx = vj_fx_map[ fx_id ];

    VJFrame *bg = A;

    //FX that are tagged with static_bg = 1 get a pointer to stored VJFrame
    //other FX, get A passed in
    if( vj_effect_map[ idx ] != NULL ) {
        if( vj_effect_map[idx]->static_bg && vj_fx_bg != NULL ) {
            bg = vj_fx_bg;
            veejay_msg(VEEJAY_MSG_DEBUG, "Using background frame stored in FX process chain");
        }
    }

    if( vj_fx[ idx ].prepare != NULL ) {
        vj_fx[ idx ].prepare( ptr, bg );
    }
}

//FIXME: add method to signal start/end of chain processing


int vje_fx_is_transition_ready( int fx_id, void *ptr, int w, int h )
{
    int idx = vj_fx_map[ fx_id ];
    if( vj_fx[ idx ].fx_transition_ready == NULL )
        return 0;

    return vj_fx[ idx ].fx_transition_ready( ptr, w, h );
}

uint8_t *vje_fx_get_bg( int fx_id, void *ptr, unsigned int plane)
{
    int idx = vj_fx_map[ fx_id ];
    if( vj_fx[ idx ].get_bg == NULL )
        return NULL;

    return vj_fx[ idx ].get_bg( ptr, plane );
}

int vje_get_last_id(void) {
    return LAST_ID;
}

int vje_max_effects(void)
{
    return num_fx;
}

int vje_max_space(void)
{
    return MAX_EFFECTS;
}

int vje_is_plugin( int fx_id ) 
{
    return ( fx_id >= VJ_PLUGIN );
}

int vje_get_num_params( int fx_id ) 
{
    if( fx_id < 0 || fx_id >= MAX_EFFECTS)
        return 0;

    int idx = vj_fx_map[ fx_id ];
    if( idx < 0 )
        return 0;
    return vj_effect_map[ idx ]->num_params;
}

const char *vje_get_description( int fx_id )
{
    CHECK_BOUNDS(fx_id)

    int idx = vj_fx_map[ fx_id ];
    if( idx < 0 )
        return NULL;
    return vj_effect_map[ idx ]->description;
}

const char *vje_get_param_description( int fx_id, int param_nr )
{
    if( param_nr < 0 || param_nr >= vje_get_num_params(fx_id) )
        return NULL;
    int idx = vj_fx_map[ fx_id ];
    return vj_effect_map[ idx ]->param_description[ param_nr ];
}

int vje_get_param_default( int fx_id, int param_nr )
{
    if( param_nr < 0 || param_nr >= vje_get_num_params(fx_id) )
        return 0;
    int idx = vj_fx_map[ fx_id ];
    return vj_effect_map[ idx ]->defaults[ param_nr ];
}

int vje_get_param_min_limit( int fx_id, int param_nr )
{
    if( param_nr < 0 || param_nr >= vje_get_num_params(fx_id) )
        return 0;
    int idx = vj_fx_map[ fx_id ];
    return vj_effect_map[ idx ]->limits[0][ param_nr ];
}

int vje_get_param_max_limit( int fx_id, int param_nr )
{
    if( param_nr < 0 || param_nr >= vje_get_num_params(fx_id) )
        return 0;
    int idx = vj_fx_map[ fx_id ];
    return vj_effect_map [ idx ]->limits[1][ param_nr ];
}

int vje_get_extra_frame( int fx_id )
{
    int idx = vj_fx_map[ fx_id ];
    return vj_effect_map [ idx ]->extra_frame;
}

int vje_get_alpha_flags( int fx_id )
{
    CHECK_BOUNDS(fx_id)

    int idx = vj_fx_map[ fx_id ];
    if(idx < 0)
        return FLAG_ALPHA_NONE;

    return vj_effect_map[ idx ]->alpha;
}

int vje_is_param_value_valid( int fx_id, int param_nr, int value )
{
    if( param_nr < 0 || param_nr >= vje_get_num_params(fx_id) )
       return 0;
    int idx = vj_fx_map[ fx_id ];
    vj_effect *fx = vj_effect_map[ idx ];
    if( param_nr >= 0 && param_nr < fx->num_params && value >= fx->limits[0][param_nr] && value <= fx->limits[1][param_nr] )
        return 1;
    return 0;
}

int vje_has_rgbkey( int fx_id )
{
    CHECK_BOUNDS(fx_id)
    
    int idx = vj_fx_map[ fx_id ];
    if( idx < 0 )
        return 0;
    vj_effect *fx = vj_effect_map[ idx ];
    return fx->rgb_conv;
}

int vje_is_valid( int fx_id )
{   
    CHECK_BOUNDS(fx_id)

    int idx = vj_fx_map[ fx_id ];
    if( idx >= 0 )
        return 1;
    return 0;
}

int vje_get_info(int fx_id, int *is_mixer, int *n_params, int *rgba_only)
{
    int idx = vj_fx_map[ fx_id ];
    if(idx >= 0 ) {
        vj_effect *fx = vj_effect_map[idx];
        *is_mixer = fx->extra_frame;
        *n_params = fx->num_params;
        *rgba_only = fx->rgba_only;
        return 1;
    }
    return 0;
}

int vje_get_param_hints_length( int fx_id, int p, int limit )
{
    int idx = vj_fx_map [ fx_id ];
    vj_effect *fx = vj_effect_map[ idx ];

    if( fx->hints == NULL )
        return 0;
    if( fx->hints[p] == NULL )
        return 0;
    if( fx->hints[p]->description == NULL)
        return 0;

    int len = 0;
    int i;
    for( i = 0; i <= limit; i ++ ) {
        len += strlen( fx->hints[p]->description[i] );
        len += 3;
    }

    return len;
}

int vje_get_subformat( int fx_id )
{
    int idx = vj_fx_map[ fx_id ];
    return vj_effect_map [ idx ]->sub_format;
}

#ifndef VJE_SUMMARY_VERSION
#define VJE_SUMMARY_VERSION 2
#endif

#define VJE_SUMMARY_BEAT_HINT_FMT \
    "%03d%010u%011d%011d%03d%03d%05d%05d%05d%05d"

static const vj_beat_param_hint_t *vje_effect_get_beat_hint(const vj_effect *ve,
                                                            int parameter_id);

static int vje_summary_beat_hint_len(const vj_beat_param_hint_t *h)
{
    return snprintf(NULL, 0, VJE_SUMMARY_BEAT_HINT_FMT,
                    h->klass,
                    (unsigned int) h->flags,
                    h->soft_min,
                    h->soft_max,
                    h->normal_depth_pct,
                    h->climax_depth_pct,
                    h->attack_ms,
                    h->release_ms,
                    h->hold_ms,
                    h->priority);
}

#if defined(__GNUC__)
static int vje_summary_write(char **ptr, size_t *rem, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
#endif

static int vje_summary_write(char **ptr, size_t *rem, const char *fmt, ...)
{
    va_list ap;
    int n;

    if(!ptr || !*ptr || !rem || *rem == 0)
        return -1;

    va_start(ap, fmt);
    n = vsnprintf(*ptr, *rem, fmt, ap);
    va_end(ap);

    if(n < 0 || (size_t) n >= *rem)
        return -1;

    *ptr += n;
    *rem -= (size_t) n;

    return n;
}

static int vje_summary_write_beat_hint(char **ptr,
                                       size_t *rem,
                                       const vj_beat_param_hint_t *h)
{
    return vje_summary_write(ptr, rem, VJE_SUMMARY_BEAT_HINT_FMT,
                             h->klass,
                             (unsigned int) h->flags,
                             h->soft_min,
                             h->soft_max,
                             h->normal_depth_pct,
                             h->climax_depth_pct,
                             h->attack_ms,
                             h->release_ms,
                             h->hold_ms,
                             h->priority);
}

int vje_get_summarylen(int fx_id)
{
    CHECK_BOUNDS(fx_id)

    if(!vj_fx_map || !vj_effect_map)
        return 0;

    int idx = vj_fx_map[fx_id];

    if(idx < 0 || idx >= num_fx || vj_effect_map[idx] == NULL)
        return 0;

    vj_effect *fx = vj_effect_map[idx];
    int p = fx->num_params;
    int total = 0;

    total += snprintf(NULL, 0, "%03zu%s%03d%1d%1d%1d%02d%02d",
                      strlen(fx->description),
                      fx->description,
                      fx_id,
                      fx->extra_frame,
                      fx->rgb_conv,
                      fx->is_gen,
                      p,
                      VJE_SUMMARY_VERSION);

    for(int i = 0; i < p; i++) {
        const vj_beat_param_hint_t *bh =
            vje_effect_get_beat_hint(fx, i);

        total += snprintf(NULL, 0, "%06d%06d%06d%03zu%s",
                          fx->limits[0][i],
                          fx->limits[1][i],
                          fx->defaults[i],
                          strlen(fx->param_description[i]),
                          fx->param_description[i]);

        total += vje_summary_beat_hint_len(bh);
    }

    for(int i = 0; i < p; i++) {
        int limit = fx->limits[1][i];
        int vlen = vje_get_param_hints_length(fx_id, i, limit);

        total += snprintf(NULL, 0, "%06d", vlen);

        if(vlen > 0 && fx->hints && fx->hints[i]) {
            for(int j = 0; j <= limit; j++) {
                total += snprintf(NULL, 0, "%03zu%s",
                                  strlen(fx->hints[i]->description[j]),
                                  fx->hints[i]->description[j]);
            }
        }
    }

    return total;
}

int vje_get_summary(int fx_id, char *dst, size_t dst_max_len)
{
    CHECK_BOUNDS(fx_id)

    if(!dst || dst_max_len == 0)
        return -1;

    if(!vj_fx_map || !vj_effect_map)
        return 0;

    int idx = vj_fx_map[fx_id];

    if(idx < 0 || idx >= num_fx || vj_effect_map[idx] == NULL)
        return 0;

    vj_effect *fx = vj_effect_map[idx];
    int p = fx->num_params;

    char *ptr = dst;
    size_t rem = dst_max_len;

    if(vje_summary_write(&ptr, &rem, "%03zu%s%03d%1d%1d%1d%02d%02d",
                         strlen(fx->description),
                         fx->description,
                         fx_id,
                         fx->extra_frame,
                         fx->rgb_conv,
                         fx->is_gen,
                         p,
                         VJE_SUMMARY_VERSION) < 0)
        goto overflow;

    for(int i = 0; i < p; i++) {
        const vj_beat_param_hint_t *bh =
            vje_effect_get_beat_hint(fx, i);

        if(vje_summary_write(&ptr, &rem, "%06d%06d%06d%03zu%s",
                             fx->limits[0][i],
                             fx->limits[1][i],
                             fx->defaults[i],
                             strlen(fx->param_description[i]),
                             fx->param_description[i]) < 0)
            goto overflow;

        if(vje_summary_write_beat_hint(&ptr, &rem, bh) < 0)
            goto overflow;
    }

    for(int i = 0; i < p; i++) {
        int limit = fx->limits[1][i];
        int vlen = vje_get_param_hints_length(fx_id, i, limit);

        if(vje_summary_write(&ptr, &rem, "%06d", vlen) < 0)
            goto overflow;

        if(vlen > 0 && fx->hints && fx->hints[i]) {
            for(int j = 0; j <= limit; j++) {
                if(vje_summary_write(&ptr, &rem, "%03zu%s",
                                     strlen(fx->hints[i]->description[j]),
                                     fx->hints[i]->description[j]) < 0)
                    goto overflow;
            }
        }
    }

    return (int)(ptr - dst);

overflow:
    return -1;
}

static int vje_global_chain_index(int chain_id, int entry)
{
    if(chain_id < 0 || chain_id >= NUM_CHAINS || entry < 0 || entry >= MAX_ENTRY_PER_CHAIN)
        return -1;

    return (chain_id * MAX_ENTRY_PER_CHAIN) + entry;
}

static void vje_global_clear_used_slot(used_by *slot)
{
    if(slot->fx_id > 0 && slot->ptr && slot->fx_request_set_private)
        slot->fx_request_set_private(slot->ptr, NULL);

    slot->fx_id = 0;
    slot->ptr = NULL;
    slot->priv = NULL;
    slot->fx_request_set_private = NULL;
}

static void vje_global_store(int chain_id, int entry, int fx_id, void *ptr)
{
    const int idx = vje_global_chain_index(chain_id, entry);

    if(idx < 0 || !vj_fx_priv_chain || !vj_fx_priv_chain[idx])
        return;

    vj_fx_priv_chain[idx]->fx_id = fx_id;
    vj_fx_priv_chain[idx]->priv = ptr;
}

/* Instances are matched by pointer over all chains: callers free with a chain_id
 * that may differ from the one the instance was created with. */
static void vje_global_uncouple(void *ptr)
{
    if(!vj_fx_priv_chain || !ptr)
        return;

    for(int i = 0; i < NUM_CHAINS * MAX_ENTRY_PER_CHAIN; i++) {
        vj_fx_priv_map_t *map = vj_fx_priv_chain[i];

        if(!map)
            continue;

        for(int j = 0; j < MAX_ENTRY_PER_CHAIN; j++) {
            used_by *slot = &map->used[j];

            if(slot->fx_id > 0 && slot->ptr == ptr) {
                slot->fx_id = 0;
                slot->ptr = NULL;
                slot->priv = NULL;
                slot->fx_request_set_private = NULL;
            }
        }
    }
}

static void vje_global_clear(void *ptr)
{
    if(!vj_fx_priv_chain || !ptr)
        return;

    for(int i = 0; i < NUM_CHAINS * MAX_ENTRY_PER_CHAIN; i++) {
        vj_fx_priv_map_t *map = vj_fx_priv_chain[i];

        if(!map)
            continue;

        for(int j = 0; j < MAX_ENTRY_PER_CHAIN; j++) {
            if(map->used[j].fx_id > 0 && map->used[j].priv == ptr)
                vje_global_clear_used_slot(&map->used[j]);
        }

        if(map->priv == ptr) {
            map->fx_id = 0;
            map->priv = NULL;
        }
    }
}

static int vje_global_couple(int chain_id, int ref_id, int fx_id, void *ptr)
{
    if(chain_id < 0 || chain_id >= NUM_CHAINS || !vj_fx_priv_chain)
        return 0;

    int idx = vj_fx_map[fx_id];

    if(idx < 0 || !vj_fx[idx].fx_request_set_private || !ptr)
        return 0;

    const int start = chain_id * MAX_ENTRY_PER_CHAIN;
    const int end = start + MAX_ENTRY_PER_CHAIN;

    for(int i = start; i < end; i++) {
        vj_fx_priv_map_t *map = vj_fx_priv_chain[i];

        if(!map || map->fx_id != ref_id)
            continue;

        for(int j = 0; j < MAX_ENTRY_PER_CHAIN; j++) {
            used_by *slot = &map->used[j];

            if(slot->fx_id == 0) {
                slot->fx_id = fx_id;
                slot->ptr = ptr;
                slot->priv = map->priv;
                slot->fx_request_set_private = vj_fx[idx].fx_request_set_private;
                slot->fx_request_set_private(slot->ptr, map->priv);
                return 1;
            }
        }
    }

    return 0;
}


static int vje_clampi_local(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static vj_beat_param_hint_t vje_beat_hint_default(void)
{
    vj_beat_param_hint_t h;

    memset(&h, 0, sizeof(h));
    h.version = VJ_BEAT_HINT_VERSION_1;
    h.klass = VJ_BEAT_OFF;
    h.flags = VJ_BEAT_F_REJECT;
    h.source = VJ_BEAT_SRC_NONE;
    h.operator_type = VJ_BEAT_OP_NONE;
    h.polarity = VJ_BEAT_POLARITY_POSITIVE;
    h.curve = VJ_BEAT_CURVE_SMOOTHSTEP;
    h.soft_min = VJ_BEAT_SOFT_UNSET;
    h.soft_max = VJ_BEAT_SOFT_UNSET;
    h.cost = VJ_BEAT_COST_STRUCTURAL;

    return h;
}

static int vje_beat_source_is_event_clocked(int source)
{
    switch(source)
    {
        case VJ_BEAT_SRC_CANDIDATE_PULSE:
        case VJ_BEAT_SRC_BEAT_PULSE:
        case VJ_BEAT_SRC_BEAT_GATE:
        case VJ_BEAT_SRC_BEAT_TOGGLE:
        case VJ_BEAT_SRC_BEAT_PHASE:
        case VJ_BEAT_SRC_KICK_PULSE:
        case VJ_BEAT_SRC_SNARE_PULSE:
        case VJ_BEAT_SRC_HAT_PULSE:
        case VJ_BEAT_SRC_BPM:
        case VJ_BEAT_SRC_GROOVE:
        case VJ_BEAT_SRC_PHRASE:
        case VJ_BEAT_SRC_CLIMAX:
            return 1;
        default:
            return 0;
    }
}

static vj_beat_param_hint_t vje_beat_hint_sanitize(vj_beat_param_hint_t h)
{
    if(h.version == 0)
        h.version = VJ_BEAT_HINT_VERSION_1;

    if(h.version < VJ_BEAT_HINT_VERSION_1 ||
       h.version > VJ_BEAT_HINT_VERSION_2)
        return vje_beat_hint_default();

    if(h.klass < VJ_BEAT_OFF || h.klass > VJ_BEAT_LAST)
        return vje_beat_hint_default();

    if(h.klass == VJ_BEAT_OFF)
        h.flags |= VJ_BEAT_F_REJECT;

    if(h.klass == VJ_BEAT_SELECTOR ||
       h.klass == VJ_BEAT_RESET)
        h.flags |= VJ_BEAT_F_REJECT | VJ_BEAT_F_STRUCTURAL;

    if(h.version == VJ_BEAT_HINT_VERSION_1) {
        h.source = VJ_BEAT_SRC_NONE;
        h.operator_type = VJ_BEAT_OP_NONE;
        h.polarity = VJ_BEAT_POLARITY_POSITIVE;
        h.curve = (h.flags & VJ_BEAT_F_LOG) ? VJ_BEAT_CURVE_LOG :
                  ((h.flags & VJ_BEAT_F_SQUARED) ? VJ_BEAT_CURVE_SQUARE :
                                                   VJ_BEAT_CURVE_SMOOTHSTEP);
        h.step = (h.flags & VJ_BEAT_F_DISCRETE) ? 1 : 0;
        h.update_ms = 0;
        h.cost = (h.flags & VJ_BEAT_F_REBUILDS_STATE) ? VJ_BEAT_COST_EXPENSIVE :
                                                        VJ_BEAT_COST_CHEAP;
        h.group_id = 0;
        h.group_order = 0;
        h.group_relation = VJ_BEAT_GROUP_NONE;
        h.group_margin = 0;
    } else {
        if(h.source < VJ_BEAT_SRC_NONE || h.source > VJ_BEAT_SRC_LAST ||
           h.operator_type < VJ_BEAT_OP_NONE || h.operator_type > VJ_BEAT_OP_LAST)
            h.flags |= VJ_BEAT_F_REJECT;

        if(h.polarity < VJ_BEAT_POLARITY_POSITIVE ||
           h.polarity > VJ_BEAT_POLARITY_LAST)
            h.polarity = VJ_BEAT_POLARITY_POSITIVE;

        if(h.curve < VJ_BEAT_CURVE_LINEAR || h.curve > VJ_BEAT_CURVE_LAST)
            h.curve = VJ_BEAT_CURVE_SMOOTHSTEP;

        h.step = vje_clampi_local(h.step, 0, 1000000);
        h.update_ms = vje_clampi_local(h.update_ms, 0, 60000);
        h.cost = vje_clampi_local(h.cost, VJ_BEAT_COST_CHEAP, VJ_BEAT_COST_STRUCTURAL);
        h.group_id = vje_clampi_local(h.group_id, 0, 255);
        h.group_order = vje_clampi_local(h.group_order, 0, 255);
        h.group_relation = vje_clampi_local(h.group_relation, VJ_BEAT_GROUP_NONE, VJ_BEAT_GROUP_LAST);
        h.group_margin = vje_clampi_local(h.group_margin, 0, 1000000);

        if(!(h.flags & VJ_BEAT_F_REJECT) &&
           (h.source == VJ_BEAT_SRC_NONE || h.operator_type == VJ_BEAT_OP_NONE))
            h.flags |= VJ_BEAT_F_REJECT;

        if(!(h.flags & VJ_BEAT_F_REJECT) &&
           (h.operator_type == VJ_BEAT_OP_SAMPLE_HOLD ||
            h.operator_type == VJ_BEAT_OP_TOGGLE) &&
           !vje_beat_source_is_event_clocked(h.source))
            h.flags |= VJ_BEAT_F_REJECT;

        if(!(h.flags & VJ_BEAT_F_REJECT) &&
           h.operator_type == VJ_BEAT_OP_BEAT_TIME &&
           h.source != VJ_BEAT_SRC_BPM)
            h.flags |= VJ_BEAT_F_REJECT;

        if(h.cost == VJ_BEAT_COST_STRUCTURAL)
            h.flags |= VJ_BEAT_F_STRUCTURAL;
    }

    if(h.flags & VJ_BEAT_F_REJECT) {
        h.normal_depth_pct = 0;
        h.climax_depth_pct = 0;
        h.attack_ms = 0;
        h.release_ms = 0;
        h.hold_ms = 0;
        h.update_ms = 0;
    } else {
        h.normal_depth_pct = vje_clampi_local(h.normal_depth_pct, 0, 100);
        h.climax_depth_pct = vje_clampi_local(h.climax_depth_pct, 0, 100);
        h.attack_ms = vje_clampi_local(h.attack_ms, 0, 60000);
        h.release_ms = vje_clampi_local(h.release_ms, 0, 60000);
        h.hold_ms = vje_clampi_local(h.hold_ms, 0, 60000);
    }

    h.priority = vje_clampi_local(h.priority, -1000, 1000);

    if(h.soft_min != VJ_BEAT_SOFT_UNSET &&
       h.soft_max != VJ_BEAT_SOFT_UNSET &&
       h.soft_max < h.soft_min) {
        int tmp = h.soft_min;
        h.soft_min = h.soft_max;
        h.soft_max = tmp;
    }

    if((h.flags & VJ_BEAT_F_IMPULSE) &&
       h.release_ms < h.attack_ms)
        h.release_ms = h.attack_ms;

    if((h.flags & VJ_BEAT_F_REBUILDS_STATE) && h.update_ms < 250)
        h.update_ms = 250;

    return h;
}

vj_beat_param_hint_t *vje_build_beat_hint_list(int num_params, ...)
{
    vj_beat_param_hint_t *hints;
    va_list ap;

    if(num_params <= 0)
        return NULL;

    hints = (vj_beat_param_hint_t *)
        vj_calloc(sizeof(vj_beat_param_hint_t) * (size_t) num_params);

    if(!hints)
        return NULL;

    va_start(ap, num_params);

    for(int i = 0; i < num_params; i++) {
        vj_beat_param_hint_t h = vje_beat_hint_default();

        h.version = VJ_BEAT_HINT_VERSION_1;
        h.klass = va_arg(ap, int);
        h.flags = (uint32_t) va_arg(ap, unsigned int);
        h.soft_min = va_arg(ap, int);
        h.soft_max = va_arg(ap, int);
        h.normal_depth_pct = va_arg(ap, int);
        h.climax_depth_pct = va_arg(ap, int);
        h.attack_ms = va_arg(ap, int);
        h.release_ms = va_arg(ap, int);
        h.hold_ms = va_arg(ap, int);
        h.priority = va_arg(ap, int);

        hints[i] = vje_beat_hint_sanitize(h);
    }

    va_end(ap);

    return hints;
}

vj_beat_param_hint_t *vje_build_beat_hint_list_v2(int num_params,
                                                   const vj_beat_param_hint_t *source)
{
    vj_beat_param_hint_t *hints;

    if(num_params <= 0 || !source)
        return NULL;

    hints = (vj_beat_param_hint_t *)
        vj_calloc(sizeof(vj_beat_param_hint_t) * (size_t) num_params);

    if(!hints)
        return NULL;

    for(int i = 0; i < num_params; i++) {
        vj_beat_param_hint_t h = source[i];

        h.version = VJ_BEAT_HINT_VERSION_2;
        hints[i] = vje_beat_hint_sanitize(h);
    }

    return hints;
}

static const vj_beat_param_hint_t vje_beat_hint_reject_default = {
    .version = VJ_BEAT_HINT_VERSION_2,
    .klass = VJ_BEAT_OFF,
    .flags = VJ_BEAT_F_REJECT | VJ_BEAT_F_STRUCTURAL,
    .source = VJ_BEAT_SRC_NONE,
    .operator_type = VJ_BEAT_OP_NONE,
    .polarity = VJ_BEAT_POLARITY_POSITIVE,
    .curve = VJ_BEAT_CURVE_SMOOTHSTEP,
    .soft_min = VJ_BEAT_SOFT_UNSET,
    .soft_max = VJ_BEAT_SOFT_UNSET,
    .cost = VJ_BEAT_COST_STRUCTURAL,
    .priority = -1000
};

static const vj_beat_param_hint_t *vje_effect_get_beat_hint(const vj_effect *ve,
                                                            int parameter_id)
{
    if(!ve)
        return &vje_beat_hint_reject_default;

    if(parameter_id < 0 || parameter_id >= ve->num_params)
        return &vje_beat_hint_reject_default;

    if(!ve->beat_hints)
        return &vje_beat_hint_reject_default;

    return &ve->beat_hints[parameter_id];
}

const vj_beat_param_hint_t *vje_get_beat_hint(int fx_id, int parameter_id)
{
    if(parameter_id < 0)
        return &vje_beat_hint_reject_default;

    if(fx_id < 0 || fx_id >= MAX_EFFECTS)
        return &vje_beat_hint_reject_default;

    if(!vj_fx_map || !vj_effect_map)
        return &vje_beat_hint_reject_default;

    int idx = vj_fx_map[fx_id];

    if(idx < 0 || idx >= num_fx)
        return &vje_beat_hint_reject_default;

    return vje_effect_get_beat_hint(vj_effect_map[idx], parameter_id);
}

int vje_get_beat_hint_copy(int fx_id, int parameter_id, vj_beat_param_hint_t *dst)
{
    const vj_beat_param_hint_t *src;

    if(!dst)
        return 0;

    src = vje_get_beat_hint(fx_id, parameter_id);

    *dst = *src;

    return !(src->flags & VJ_BEAT_F_REJECT);
}

void vje_dump(void) {
	veejay_msg(VEEJAY_MSG_INFO, "Below follow all effects in Veejay,");
	veejay_msg(VEEJAY_MSG_INFO, "Effect numbers starting with 2xx are effects that use");
	veejay_msg(VEEJAY_MSG_INFO, "*two* sources (by default a copy of itself)");
	veejay_msg(VEEJAY_MSG_INFO, "Use the channel/source commands to select another sample/stream");
	veejay_msg(VEEJAY_MSG_INFO, "to mix with.");
	veejay_msg(VEEJAY_MSG_INFO, "\n [effect num] [effect name] [arg 0 , min/max ] [ arg 1, min/max ] ...");
	
    for( int i = 0; i < MAX_EFFECTS; i ++ ) {
        int idx = vj_fx_map[i];
        if(idx == -1)
            continue;

        vj_effect *fx = vj_effect_map[ idx ];
        if(fx == NULL)
            continue;

        veejay_msg(VEEJAY_MSG_INFO,"\t%d\t%-32s", i, fx->description );
        for( int j = 0; j < fx->num_params; j ++ ) {
            veejay_msg(VEEJAY_MSG_INFO, "\t\t\t%-24s\t\t\t%d\t%d - %d",
                    fx->param_description[j],
                    j,
                    fx->limits[0][j],
                    fx->limits[1][j] );
        }
    }

}
