/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2007-2008 Kristian Duske
Copyright (C) 2010-2014 QuakeSpasm developers
Copyright (C) 2016 Axel Gneiting

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// gl_vidsdl.c -- SDL vid component

#include "quakedef.h"
#include "cfgfile.h"
#include "bgmusic.h"
#include "palette.h"
#include "qr_gui.h"
#include "qr_gpu_context.h"
#include "cursor.h"
#include "rt_material.h"
#include "rt_lights.h"
#include "rt_weapons.h"
#include "rt_wpn_calib.h"
#include "rt_light_volume_local.h"
#include "rt_idtech8_policy.h"
#include "rt_distortions.h"
#include "photocam.h"
#include "observer.h"
#include "../shared/rt_cosmic_sky.h"
#include <qray/effects_policy.h>
#include "../shared/rt_frame_policy.h"
#include "../shared/vid_texfilter.h"
#include "SDL.h"
#include "SDL_syswm.h"
#include <time.h> // for the timestamp of the frame rt_stats_dump appends

extern float rt_viewmodel_depth_near;
extern float rt_viewmodel_depth_far;

#define MAX_MODE_LIST  600 // johnfitz -- was 30
#define MAX_BPPS_LIST  5
#define MAX_RATES_LIST 20
#define MAXWIDTH       10000
#define MAXHEIGHT      10000

#define MAX_SWAP_CHAIN_IMAGES 8
#define REQUIRED_COLOR_BUFFER_FEATURES                                                                                             \
	(VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | \
	 VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)

#define DEFAULT_REFRESHRATE 60

typedef struct
{
	int width;
	int height;
	int refreshrate;
} vmode_t;

static vmode_t *modelist = NULL;
static int      nummodes;

static qboolean vid_initialized = false;

static SDL_Window   *draw_context;
static SDL_SysWMinfo sys_wm_info;

static qboolean vid_locked = false; // johnfitz
static qboolean vid_changed = false;

static void VID_Menu_Init (void); // johnfitz
static void VID_Menu_f (void);    // johnfitz
static void VID_MenuDraw (cb_context_t *cbx);
static void VID_MenuKey (int key);
static void VID_Restart (qboolean set_mode);
static void VID_Restart_f (void);
static void RT_Fog_Cmd (void);

static void ClearAllStates (void);

viddef_t        vid; // global video state
modestate_t     modestate = MS_UNINIT;
qboolean        vid_has_focus = true;
extern qboolean scr_initialized;
extern cvar_t   host_maxfps;
extern cvar_t   scr_fov, scr_fov_adapt;

//====================================

// johnfitz -- new cvars
static cvar_t                   vid_fullscreen = {"vid_fullscreen", "0", CVAR_ARCHIVE}; // QuakeSpasm, was "1"
static cvar_t                   vid_width = {"vid_width", "-1", CVAR_ARCHIVE};         // RT: set to "-1", so we have 
static cvar_t                   vid_height = {"vid_height", "-1", CVAR_ARCHIVE};       //     desktop resolution at the first time
static cvar_t                   vid_refreshrate = {"vid_refreshrate", "60", CVAR_ARCHIVE};
cvar_t                          vid_vsync = {"vid_vsync", "1", CVAR_ARCHIVE};
static cvar_t                   vid_maxframelatency = {"vid_maxframelatency", "1", CVAR_ROM};

int                             vid_display_refresh = 0;
static cvar_t                   vid_desktopfullscreen = {"vid_desktopfullscreen", "0", CVAR_ARCHIVE}; // QuakeSpasm
static cvar_t                   vid_borderless = {"vid_borderless", "0", CVAR_ARCHIVE};               // QuakeSpasm
static cvar_t                   vid_palettize = {"vid_palettize", "0", CVAR_ARCHIVE};
cvar_t                          vid_filter = {"vid_filter", "1", CVAR_ARCHIVE};
cvar_t                          vid_anisotropic = {"vid_anisotropic", "16", CVAR_ARCHIVE};
cvar_t                          vid_trilinear = {"vid_trilinear", "1", CVAR_ARCHIVE};
cvar_t                          vid_gamma = {"gamma", "1", CVAR_ARCHIVE};       // johnfitz -- moved here from view.c
cvar_t                          vid_contrast = {"contrast", "1", CVAR_ARCHIVE}; // QuakeSpasm, MarkV

task_handle_t prev_end_rendering_task = INVALID_TASK_HANDLE;
task_handle_t prev_acquire_rendering_task = INVALID_TASK_HANDLE;
atomic_uint32_t rt_end_task_running;

// RT
#define CVAR_DEF_LIST( CVAR_DEF_T ) \
	\
	CVAR_DEF_T (rt_enable_pvs, "0") \
	/* No pass reads maxBounceShadows. Kept as the engine-side setter of the
	   public field, and old configs keep loading. */ \
	CVAR_DEF_T (rt_shadowrays, "2") \
	/* Kept only so old configs load without an unknown-cvar warning: the GI level
	   below decides the bounce count (see GL_EndRenderingTask). */ \
	CVAR_DEF_T (rt_indir2bounces, "0") \
	CVAR_DEF_T (rt_gi_level, "1") \
	CVAR_DEF_T (rt_sky_sun_bounce_range, "2000") \
	CVAR_DEF_T (rt_sky_sun_bounce_scale, "1.0") \
	CVAR_DEF_T (rt_sky_godrays, "1") \
	CVAR_DEF_T (rt_sky_godrays_intensity, "1") /* Q2RTX's gr_intensity: strength of the sun shafts */ \
	/* Quality of the volumetric sun shafts: 0 low, 1 medium, 2 high, 3 ultra, 4 extreme (anything \
	   above is read as extreme). The shafts are traced through a shadow map of the world, and the \
	   level is the resolution that map is drawn at: it is what decides how crisp the edges of the \
	   shafts are, and what they cost. */ \
	CVAR_DEF_T (rt_sky_godrays_quality, "2") \
	CVAR_DEF_T (rt_sky_godrays_sky_threshold, "0.75") \
	CVAR_DEF_T (rt_light_shafts, "1") \
	CVAR_DEF_T (rt_light_shafts_intensity, "1") \
	CVAR_DEF_T (rt_light_shafts_resolution, "1") \
	CVAR_DEF_T (rt_light_shafts_density, "0.002") \
	CVAR_DEF_T (rt_light_shafts_albedo, "1") \
	CVAR_DEF_T (rt_light_shafts_local_fog, "1") \
	CVAR_DEF_T (rt_light_shafts_emissive_r, "0") \
	CVAR_DEF_T (rt_light_shafts_emissive_g, "0") \
	CVAR_DEF_T (rt_light_shafts_emissive_b, "0") \
	CVAR_DEF_T (rt_light_shafts_temporal, "1") \
	CVAR_DEF_T (rt_light_shafts_sun, "0") \
	CVAR_DEF_T (rt_light_shafts_debug, "0") \
	CVAR_DEF_T (rt_light_shafts_rays, "1048576") \
	CVAR_DEF_T (rt_denoiser, "1") \
	CVAR_DEF_T (rt_no_textures, "0") \
	/* No pass reads forceAntiFirefly: CmQ2Adapter's anti-firefly is not gated by
	   it. Kept as the setter of the public QrDrawFrameInfo field. */ \
	CVAR_DEF_T (rt_antifirefly, "1") \
	CVAR_DEF_T (rt_roughmin, "0.02") \
    \
	CVAR_DEF_T (rt_dlight_intensity, "1.0") \
	CVAR_DEF_T (rt_dlight_radius, "0.1") \
	\
	CVAR_DEF_T (rt_emis_light_intensity, "1.0") \
	\
	CVAR_DEF_T (rt_elight_normaliz, "100") \
	CVAR_DEF_T (rt_elight_default, "200") \
	CVAR_DEF_T (rt_elight_default_mdl, "1000") \
	CVAR_DEF_T (rt_elight_threshold, "-1") \
    CVAR_DEF_T (rt_elight_radius, "0.01") \
    \
	/* How far a light of the map itself is heard from where it stands, in metres. */ \
	CVAR_DEF_T (rt_light_reach_static, "25") \
	/* Reach of a light of a moving entity, in metres. */ \
	CVAR_DEF_T (rt_light_reach_dynamic, "10") \
	CVAR_DEF_T (rt_particle_resolve_cache, "1") \
	CVAR_DEF_T (rt_truelight, "1") \
	CVAR_DEF_T (rt_materials_only, "0") \
	CVAR_DEF_T (rt_light_styles, "1") \
	CVAR_DEF_T (rt_light_styles_reach, "48") \
	/* 1 splits a water or animated chain of one world texture only when something the upload \
	   of a batch actually reads differs (entity, model, materials, alpha, alpha test, zbias, \
	   warp/water/acid/animated), so the surfaces of that texture share one uploaded geometry; \
	   the lightmap page is not a reason to split, because the ray traced upload never reads it \
	   -- it names a texture of the rasterizer's lightmap pass. 0 keeps the historical test, \
	   whose alpha comparison has its sign inverted and which reads no other state. */ \
	CVAR_DEF_T (rt_world_batch_merge, "1") \
	CVAR_DEF_T (rt_brush_persistent, "1") \
	CVAR_DEF_T (rt_alias_persistent, "1") \
	CVAR_DEF_T (rt_alias_instancing, "1") \
	/* 0 keeps the positional reuse test (the current list must be a prefix of the create-time
	   shape with the identity fields equal); 1, the default, compares the primitive counts
	   rank-wise instead - a superset of the positional test that also ignores the list order,
	   because the allocation depends on the geometry count and the primitive counts alone. */ \
	CVAR_DEF_T (rt_dyn_blas_sorted, "1") \
CVAR_DEF_T (rt_dyn_blas_update, "0") \
CVAR_DEF_T (rt_movable_blas_refit, "1") \
	/* Percent of create-time slack in a dynamic BLAS handle: the create descriptors pad every \
	   geometry's primitive and vertex counts by this much (with small floors) and append this \
	   many percent more geometry slots, so a list that fluctuates within the padding reuses the \
	   handle instead of being recreated; 0 restores the exact create-time envelope. */ \
	CVAR_DEF_T (rt_dyn_blas_headroom, "25") \
	/* 0 uploads the map's lights one call at a time, for measuring the batched path. */ \
	CVAR_DEF_T (rt_wmodel_lights_batch, "1") \
	/* DTAL: 1 lights an alias model from the triangles of the pose it draws, when its material
	   is a light and carries an emissive mask; 0 keeps the fake dlight for it. The per-model cap
	   and the frame budget bound a crowd of glowing models (see RT_AddAliasEmissiveLights). */ \
	CVAR_DEF_T (rt_model_lights, "1") \
	CVAR_DEF_T (rt_level_lights, "0") \
	CVAR_DEF_T (rt_level_light_maxpolys, "2") \
	CVAR_DEF_T (rt_level_light_models, "flame.mdl flame2.mdl lavaball.mdl proj_balllava.mdl") \
	CVAR_DEF_T (rt_dtal_model_maxpolys, "8") \
	CVAR_DEF_T (rt_dtal_model_budget, "512") \
	CVAR_DEF_T (rt_dtal_model_minarea, "0") \
	\
	CVAR_DEF_T (rt_poi_distthresh, "2") \
	CVAR_DEF_T (rt_poi_distthresh_super, "3") \
	CVAR_DEF_T (rt_poi_trigger, "1") \
	CVAR_DEF_T (rt_poi_func, "1") \
	CVAR_DEF_T (rt_poi_weapon, "1") \
	CVAR_DEF_T (rt_poi_ammo, "1") \
	CVAR_DEF_T (rt_poi_pwrup, "1") \
	CVAR_DEF_T (rt_poi_health, "1") \
	CVAR_DEF_T (rt_poi_armor, "1") \
	CVAR_DEF_T (rt_poi_key, "1") \
	\
	CVAR_DEF_T (rt_sky_sun, "1") \
	CVAR_DEF_T (rt_sky_sun_disc, "4") \
	CVAR_DEF_T (rt_sky_sun_color, "255 238 191") \
	CVAR_DEF_T (rt_sky_sun_size, "1.0") \
	CVAR_DEF_T (rt_sky_sun_pitch, "140") \
	CVAR_DEF_T (rt_sky_sun_yaw, "120") \
	CVAR_DEF_T (rt_sky_sun_preset, "0") \
	CVAR_DEF_T (rt_sky_time_enable, "0") \
	CVAR_DEF_T (rt_sky_time, "14.0") \
	CVAR_DEF_T (rt_sky_time_speed, "0.0") \
	CVAR_DEF_T (rt_sky_latitude, "35.0") \
	CVAR_DEF_T (rt_sky_azimuth, "0.0") \
	CVAR_DEF_T (rt_sky_atmosphere_density, "1.0") \
	CVAR_DEF_T (rt_sky_mie, "1.0") \
	CVAR_DEF_T (rt_sky_ozone, "1.0") \
	CVAR_DEF_T (rt_sky_stars_enable, "1") \
	CVAR_DEF_T (rt_sky_stars_density, "1.0") \
	CVAR_DEF_T (rt_sky_stars, "1.0") \
	CVAR_DEF_T (rt_sky_moon, "1.0") \
	CVAR_DEF_T (rt_sky_moon_color, "190 210 255") \
	CVAR_DEF_T (rt_sky_moon_size, "1.0") \
	CVAR_DEF_T (rt_sky_moon_phase, "0.85") \
	CVAR_DEF_T (rt_sky_cirrus, "0") \
	CVAR_DEF_T (rt_sky_cirrus_coverage, "0.45") \
	CVAR_DEF_T (rt_sky_cirrus_density, "0.55") \
	CVAR_DEF_T (rt_sky_cirrus_height, "280000") \
	CVAR_DEF_T (rt_sky_cirrus_speed, "0.6") \
	CVAR_DEF_T (rt_sky_cosmic_preset, "0") \
	CVAR_DEF_T (rt_sky_cosmic_style, "0") \
	CVAR_DEF_T (rt_sky_cosmic_intensity, "1.0") \
	CVAR_DEF_T (rt_sky_cosmic_seed, "1.0") \
	CVAR_DEF_T (rt_sky_cosmic_scale, "1.0") \
	CVAR_DEF_T (rt_sky_cosmic_color1, "46 199 242") \
	CVAR_DEF_T (rt_sky_cosmic_color2, "235 61 148") \
	CVAR_DEF_T (rt_sky_space_factor, "0") \
	CVAR_DEF_T (rt_sky_planet, "0") \
	CVAR_DEF_T (rt_sky_planet_type, "1") \
	CVAR_DEF_T (rt_sky_planet_size, "1.0") \
	CVAR_DEF_T (rt_sky_planet_pitch, "-44") \
	CVAR_DEF_T (rt_sky_planet_yaw, "116") \
	CVAR_DEF_T (rt_sky_planet_rings, "1") \
	CVAR_DEF_T (rt_sky_planet_ring_tilt, "24") \
	CVAR_DEF_T (rt_flashlight, "0") \
	\
	CVAR_DEF_T (rt_muzzleoffs_x, "0") \
	CVAR_DEF_T (rt_muzzleoffs_y, "-30") \
	CVAR_DEF_T (rt_muzzleoffs_z, "100") \
	\
	CVAR_DEF_T (rt_sky, "1") \
	CVAR_DEF_T (rt_sky_ambient_lod, "4") \
	CVAR_DEF_T (rt_sky_nee, "1") \
	CVAR_DEF_T (rt_physical_sky, "1") \
	CVAR_DEF_T (rt_physical_sun, "0") \
	CVAR_DEF_T (rt_sky_color, "0 169 255") \
	CVAR_DEF_T (rt_sky_brightness, "1.0") \
	CVAR_DEF_T (rt_sky_light_mult, "1.0") \
	CVAR_DEF_T (rt_brightness, "1.0") \
	CVAR_DEF_T (rt_light_color, "255 255 255") \
	CVAR_DEF_T (rt_sky_clouds, "1") \
	CVAR_DEF_T (rt_sky_clouds_quality, "2") \
	CVAR_DEF_T (rt_sky_clouds_color, "255 255 255") \
	CVAR_DEF_T (rt_sky_clouds_alpha, "1.0") \
	CVAR_DEF_T (rt_sky_clouds_coverage, "0.2") \
	CVAR_DEF_T (rt_sky_clouds_density, "0.8") \
	CVAR_DEF_T (rt_sky_clouds_speed, "0.3") \
	CVAR_DEF_T (rt_sky_clouds_height, "140000") \
	CVAR_DEF_T (rt_sky_clouds_thickness, "90000") \
	\
	CVAR_DEF_T (rt_brush_metal, "0.0") \
	CVAR_DEF_T (rt_brush_rough, "0.8") \
	CVAR_DEF_T (rt_model_metal, "0.0") \
	CVAR_DEF_T (rt_model_rough, "0.8") \
    \
	CVAR_DEF_T (rt_normalmap_stren, "1") \
	CVAR_DEF_T (rt_emis_mapboost, "30") \
	CVAR_DEF_T (rt_emis_maxscrcolor, "4") \
	CVAR_DEF_T (rt_emis_fullbright_dflt, "255") \
	CVAR_DEF_T (rt_emis_sharpmask, "1") \
	CVAR_DEF_T (rt_emis_blend, "1") \
	CVAR_DEF_T (rt_emis_blendstr, "1") \
	CVAR_DEF_T (rt_tal_selflit, "6") \
	CVAR_DEF_T (rt_dtal_minarea, "0") \
	CVAR_DEF_T (rt_dtal_proxy, "1") \
	CVAR_DEF_T (rt_dtal_proxy_minarea, "0") \
	CVAR_DEF_T (rt_dtal_proxy_model_minarea, "0") \
	CVAR_DEF_T (rt_dtal_maxpolys, "64") \
	CVAR_DEF_T (rt_dtal_clearance, "1") \
	CVAR_DEF_T (rt_dtal_groups, "0") \
	CVAR_DEF_T (rt_dtal_spacing, "128") \
	CVAR_DEF_T (rt_dtal_maxgroups, "2048") \
	CVAR_DEF_T (rt_dtal_lod, "0") \
	CVAR_DEF_T (rt_dtal_lod_start, "512") \
	CVAR_DEF_T (rt_dtal_lod_screen, "2") \
	CVAR_DEF_T (rt_dtal_lod_maxbands, "4") \
	CVAR_DEF_T (rt_dtal_lod_offscreen, "1") \
	CVAR_DEF_T (rt_dtal_lod_hysteresis, "0.15") \
	CVAR_DEF_T (rt_dtal_lod_dwell, "0.25") \
	CVAR_DEF_T (rt_dtal_lod_interval, "0.05") \
    \
	CVAR_DEF_T (rt_reflrefr_depth, "8") \
	CVAR_DEF_T (rt_refr_glass, "1.52") \
	CVAR_DEF_T (rt_refr_water, "1.33") \
	CVAR_DEF_T (rt_glass_shadows, "1") \
	CVAR_DEF_T (rt_glass_denoise, "0") \
	CVAR_DEF_T (rt_glass_particles, "1") \
	CVAR_DEF_T (rt_particle_proxy_gate, "1") \
	\
	CVAR_DEF_T (rt_volume_type, "2") \
	/* The screen-space volumetric these parameterise is gone on the Q2RTX core:
	   CmPrepareFinal's applyVolumetrics returns at coreQ2RTX != 0, and
	   Volumetric::ProcessScattering has no caller. No output of either renderer
	   depends on them; kept as the setters of the public volumetric params. */ \
	CVAR_DEF_T (rt_volume_far, "1000") \
	CVAR_DEF_T (rt_volume_scatter, "0.3") \
	CVAR_DEF_T (rt_volume_ambient, "2.0") \
	CVAR_DEF_T (rt_volume_lintensity, "250") \
	CVAR_DEF_T (rt_volume_lassymetry, "0.0") \
    \
	CVAR_DEF_T (rt_water_speed, "0.4") \
	CVAR_DEF_T (rt_water_normstren, "1") \
	CVAR_DEF_T (rt_water_normsharp, "5") \
	CVAR_DEF_T (rt_water_scale, "1") \
	CVAR_DEF_T (rt_water_color, "171 193 210") \
	CVAR_DEF_T (rt_water_acidcolor, "122 143 21") \
	CVAR_DEF_T (rt_turb_warp, "1") \
	\
	CVAR_DEF_T (rt_portal_twirl, "1") \
	CVAR_DEF_T (rt_teleport_portals, "0") \
    \
	CVAR_DEF_T (rt_sharpen, QR_DEFAULT_SHARPEN_STR) \
	CVAR_DEF_T (rt_sharpen_strength, QR_DEFAULT_SHARPEN_STRENGTH_STR) \
	CVAR_DEF_T (rt_renderscale, "0") \
	CVAR_DEF_T (rt_upscale_fsr31, "2") \
	CVAR_DEF_T (rt_upscale_fsr4, "0") \
	CVAR_DEF_T (rt_framegen, "0") \
	CVAR_DEF_T (rt_framegen_async, "0") \
	CVAR_DEF_T (rt_upscale_dlss, "0") \
	\
	/* No pass reads the *SensitivityToChange fields: the ASVGF port is driven by
	   the depth gradient mode alone. Kept as the setters of the public
	   illumination params. */ \
	CVAR_DEF_T (rt_sensit_dir, "0.4") \
	CVAR_DEF_T (rt_sensit_indir, "0.06") \
	CVAR_DEF_T (rt_sensit_spec, "0.03") \
	\
	CVAR_DEF_T (rt_globallight_mult, "10") \
	CVAR_DEF_T (rt_globallight, "255 255 255") \
	\
	CVAR_DEF_T (rt_bloom_intensity, QR_DEFAULT_BLOOM_INTENSITY_STR) \
	CVAR_DEF_T (rt_bloom_quality, QR_DEFAULT_BLOOM_QUALITY_STR) \
	CVAR_DEF_T (rt_bloom_threshold, "1.15") \
	CVAR_DEF_T (rt_bloom_knee, "0.70") \
	CVAR_DEF_T (rt_bloom_scatter, "0.84") \
	CVAR_DEF_T (rt_bloom_radius, "0.085") \
	CVAR_DEF_T (rt_bloom_emis_mult, "50") \
	CVAR_DEF_T (rt_bloom, QR_DEFAULT_BLOOM_STR) \
	\
	CVAR_DEF_T (rt_dof_near, QR_DEFAULT_DOF_NEAR_STR) \
	\
	CVAR_DEF_T (rt_exposure_bias, QR_DEFAULT_EXPOSURE_BIAS_STR) \
	CVAR_DEF_T (rt_exposure_speed_up, "3.0") \
	CVAR_DEF_T (rt_exposure_speed_down, "1.0") \
	CVAR_DEF_T (rt_exposure_low_percentile, QR_DEFAULT_EXPOSURE_LOW_PERCENTILE_STR) \
	CVAR_DEF_T (rt_exposure_high_percentile, QR_DEFAULT_EXPOSURE_HIGH_PERCENTILE_STR) \
	CVAR_DEF_T (rt_exposure_min_luminance, QR_DEFAULT_EXPOSURE_MIN_LUMINANCE_STR) \
	CVAR_DEF_T (rt_exposure_max_luminance, QR_DEFAULT_EXPOSURE_MAX_LUMINANCE_STR) \
	CVAR_DEF_T (rt_local_exposure, QR_DEFAULT_LOCAL_EXPOSURE_STR) \
	CVAR_DEF_T (rt_tonemap_power, QR_DEFAULT_TONEMAP_POWER_STR) \
	CVAR_DEF_T (rt_tonemap_min_log, "-8.0") \
	CVAR_DEF_T (rt_tonemap_max_log, "0.0") \
	CVAR_DEF_T (rt_tonemap_white, QR_DEFAULT_TONEMAP_WHITE_POINT_STR) \
	CVAR_DEF_T (rt_tonemap_desat, QR_DEFAULT_TONEMAP_DESAT_STR) \
	CVAR_DEF_T (rt_tonemap_chroma, QR_DEFAULT_TONEMAP_CHROMA_STR) \
	CVAR_DEF_T (rt_contrast, "0.9") \
	CVAR_DEF_T (rt_tonemap, QR_DEFAULT_TONEMAP_STR) \
	CVAR_DEF_T (rt_hdr_mode, QR_DEFAULT_HDR_MODE_STR) \
	CVAR_DEF_T (rt_hdr_peak_nits, QR_DEFAULT_HDR_PEAK_NITS_STR) \
	CVAR_DEF_T (rt_hdr_paper_white, QR_DEFAULT_HDR_PAPER_WHITE_STR) \
	\
	CVAR_DEF_T (rt_vignette, QR_DEFAULT_VIGNETTE_STR) \
	CVAR_DEF_T (rt_vignette_start, "0.45") \
	CVAR_DEF_T (rt_vignette_end, "1.0") \
	CVAR_DEF_T (rt_vignette_roundness, "0.35") \
	CVAR_DEF_T (rt_filmgrain, QR_DEFAULT_FILMGRAIN_STR) \
	CVAR_DEF_T (rt_filmgrain_size, "1") \
	CVAR_DEF_T (rt_chromatic_aberration, QR_DEFAULT_CHROMATIC_ABERRATION_STR) \
	\
	CVAR_DEF_T (rt_distortion, QR_DEFAULT_DISTORTION_STR) \
	CVAR_DEF_T (rt_distortion_heathaze, "1.0") \
	CVAR_DEF_T (rt_distortion_shockwave, "1.0") \
	CVAR_DEF_T (rt_distortion_vortex, "1.0") \
	CVAR_DEF_T (rt_distortion_chromatic, "1.0") \
	CVAR_DEF_T (rt_distortion_max_offset, "48.0") \
	CVAR_DEF_T (rt_distortion_quality, "1") \
	\
	CVAR_DEF_T (rt_motionblur, QR_DEFAULT_MOTIONBLUR_STR) \
	CVAR_DEF_T (rt_motionblur_intensity, QR_DEFAULT_MOTIONBLUR_INTENSITY_STR) \
	CVAR_DEF_T (rt_motionblur_camera, "0.0") \
	CVAR_DEF_T (rt_motionblur_max_radius, "24.0") \
	CVAR_DEF_T (rt_motionblur_samples, "8") \
	CVAR_DEF_T (rt_motionblur_weapon, "0") \
	\
	CVAR_DEF_T (rt_color_grading, "0") \
	CVAR_DEF_T (rt_grade_temperature, "0.0") \
	CVAR_DEF_T (rt_grade_tint, "0.0") \
	CVAR_DEF_T (rt_grade_contrast, "1.0") \
	CVAR_DEF_T (rt_grade_pivot, "0.18") \
	CVAR_DEF_T (rt_grade_saturation, "1.0") \
	CVAR_DEF_T (rt_grade_vibrance, "0.0") \
	CVAR_DEF_T (rt_grade_lift, "0 0 0") \
	CVAR_DEF_T (rt_grade_gamma, "1 1 1") \
	CVAR_DEF_T (rt_grade_gain, "1 1 1") \
	\
	CVAR_DEF_T (rt_ef_chraber, "0.3") \
	CVAR_DEF_T (rt_ef_waves_stren, "1") \
	CVAR_DEF_T (rt_ef_damage, QR_DEFAULT_EF_DAMAGE_STR) \
	CVAR_DEF_T (rt_ef_damage_strength, QR_DEFAULT_EF_DAMAGE_STRENGTH_STR) \
	CVAR_DEF_T (rt_ef_liquid, QR_DEFAULT_EF_LIQUID_STR) \
	CVAR_DEF_T (rt_ef_liquid_strength, QR_DEFAULT_EF_LIQUID_STRENGTH_STR) \
	CVAR_DEF_T (rt_waterdrops, QR_DEFAULT_WATERDROPS_STR) \
	CVAR_DEF_T (rt_waterdrops_intensity, QR_DEFAULT_WATERDROPS_INTENSITY_STR) \
	CVAR_DEF_T (rt_waterdrops_duration, "4.5") \
	CVAR_DEF_T (rt_waterdrops_density, "1.0") \
	CVAR_DEF_T (rt_blooddrops, "1") \
	CVAR_DEF_T (rt_blooddrops_intensity, "2.0") \
	CVAR_DEF_T (rt_blooddrops_duration, "9.0") \
	CVAR_DEF_T (rt_blooddrops_density, "1.0") \
	CVAR_DEF_T (rt_aciddrops, "1") \
	CVAR_DEF_T (rt_aciddrops_intensity, "2.0") \
	CVAR_DEF_T (rt_aciddrops_duration, "4.5") \
	CVAR_DEF_T (rt_aciddrops_hit_duration, "1.2") \
	CVAR_DEF_T (rt_aciddrops_density, "1.0") \
	\
	CVAR_DEF_T (rt_viewm_fovscale, "1.2") \
	CVAR_DEF_T (rt_viewm_wide, "1.05") \
	CVAR_DEF_T (rt_viewm_scale, "0.32") \
	CVAR_DEF_T (rt_viewm_normalize, "1") \
	CVAR_DEF_T (rt_viewm_pos, "0") \
	\
	CVAR_DEF_T (rt_hud_minimal, "1") \
	CVAR_DEF_T (rt_hud_padding, "8") \
	\
	CVAR_DEF_T (rt_debugflags, "0") \
	CVAR_DEF_T (rt_dtal_debug, "0") \
	CVAR_DEF_T (rt_q2_depthgrad, "1") \
	CVAR_DEF_T (rt_reflrefr_earlyout, "1") \
	CVAR_DEF_T (rt_nee_samples, "2") \
	CVAR_DEF_T (rt_restir, "1") \
	CVAR_DEF_T (rt_restir_candidates, "8") \
	CVAR_DEF_T (rt_light_grid, "1") \
	CVAR_DEF_T (rt_light_volume, "1") \
	CVAR_DEF_T (rt_light_volume_weight, "0.25") \
	CVAR_DEF_T (rt_light_volume_rays, "16") \
	CVAR_DEF_T (rt_radiance_cache, "1") \
	CVAR_DEF_T (rt_radiance_cache_age, "30") \
	CVAR_DEF_T (rt_radiance_cache_split, "1") \
	CVAR_DEF_T (rt_radiance_cache_cell, "10") \
	CVAR_DEF_T (rt_radiance_cache_lod, "1024") \
	CVAR_DEF_T (rt_restir_gi, "0") \
	CVAR_DEF_T (rt_final_gather, "1") \
	CVAR_DEF_T (rt_final_gather_quality, "0") \
	CVAR_DEF_T (rt_ssdo, "1") \
	CVAR_DEF_T (rt_ssdo_strength, "1.0") \
	CVAR_DEF_T (rt_ssdo_radius, "18.0") \
	CVAR_DEF_T (rt_async_compute, "1") \
	CVAR_DEF_T (rt_transparency_froxel, "1") \
	CVAR_DEF_T (rt_transparency_froxel_quality, "1") \
	CVAR_DEF_T (rt_transparency_froxel_blend, "1") \
	CVAR_DEF_T (rt_stats_panels, "0") \
	CVAR_DEF_T (rt_stats_tab, "0") \
	CVAR_DEF_T (rt_stats_interval, "0.2") \
	CVAR_DEF_T (rt_end_task_delay_ms, "0") \
	CVAR_DEF_T (rt_worldcensus, "0") \
	CVAR_DEF_T (rt_particle_volume, "1") \
	CVAR_DEF_T (rt_particle_volume_check, "0") \
	CVAR_DEF_T (rt_worldclusters_grid, "1")



#define CVAR_DEF_T(name, default_value) cvar_t name = {#name, default_value, CVAR_ARCHIVE};
    CVAR_DEF_LIST (CVAR_DEF_T)
#undef CVAR_DEF_T

cvar_t rt_upload_trace = {"rt_upload_trace", "0", CVAR_NONE};

cvar_t rt_light_report_filter = {"rt_light_report_filter", "", 0};
cvar_t r_particles_overflow = {"r_particles_overflow", "0", CVAR_ARCHIVE};

static void RT_LockCvar (cvar_t *var)
{
	var->flags &= ~CVAR_ARCHIVE;
	var->flags |= CVAR_ROM;
}


/*
================
RT frame profiler -- rt_stats 3

Times the CPU side of the frame, which the GPU timestamps of panel 2 do not
cover: the geometry marking chain, the per-pass scene submission and the main
thread's wait for the task graph. The results are drawn on screen by
RT_StatsDrawGui, and rt_prof_report, which it reads, is rebuilt every
`rt_stats_interval` seconds (at most a fifth of a second, the rate the ImGui
overlay refreshes at; the setting may only make the readout faster) by
RT_Prof_Update; rt_stats_dump writes one snapshot to qperfdump.log.

================
*/
double           rt_prof_ms[RT_PROF_COUNT];
rt_prof_report_t rt_prof_report;

int      rt_particles_classic;
int      rt_particles_fte;
int      rt_particles_vertices;
int      rt_particles_smoke;
int      rt_particles_dropped;
int      rt_particles_emit_culled;
int      rt_particles_emit_faded;
uint64_t rt_particles_volume_samples;
uint64_t rt_particles_volume_mismatch;
uint64_t rt_particles_volume_lost;
uint64_t rt_particles_volume_extra;
uint64_t rt_fte_convert_bytes;
uint64_t rt_particle_upload_bytes;

static uint64_t rt_particle_cache_hits_last;
static uint64_t rt_particle_cache_misses_last;
static double   rt_particle_cache_total_ms_last;

static qboolean rt_prof_scopes_ready;
static QrProfilerScope rt_prof_scope_for_slot[RT_PROF_COUNT];
static QrProfilerScope rt_prof_gauge_host[RT_HOST_SPEED_COUNT];
static QrProfilerScope rt_prof_gauge_world;
static QrProfilerCounter rt_prof_ctr_poly_rhi;
static QrProfilerCounter rt_prof_ctr_clusters;
static QrProfilerCounter rt_prof_ctr_sun_trace;
static QrProfilerCounter rt_prof_ctr_sky_holds;
static QrProfilerCounter rt_prof_ctr_volume;
static QrProfilerCounter rt_prof_ctr_volume_texels;
static QrProfilerCounter rt_prof_ctr_volume_empty;
static QrProfilerCounter rt_prof_ctr_part_classic;
static QrProfilerCounter rt_prof_ctr_part_fte;
static QrProfilerCounter rt_prof_ctr_part_smoke;
static QrProfilerCounter rt_prof_ctr_part_verts;
static QrProfilerCounter rt_prof_ctr_part_dropped;
static QrProfilerCounter rt_prof_ctr_poly_world;
static qboolean rt_prof_capture_frame;
static uint64_t rt_bench_dyn_blas_builds;
static uint64_t rt_bench_dyn_blas_recreations;
static double   rt_bench_dyn_blas_create_ms;
static uint32_t rt_bench_dyn_blas_samples;
static uint64_t rt_bench_static_world_rebuilds;
static uint64_t rt_bench_static_movable_rebuilds;
static uint64_t rt_bench_static_movable_refits;
static uint64_t rt_bench_tlas_recreations;
static uint32_t rt_bench_instanced_mesh_max;
static uint64_t rt_bench_instanced_instance_sum;
static uint32_t rt_bench_dyn_filter_id[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint64_t rt_bench_dyn_filter_builds[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint64_t rt_bench_dyn_filter_recreates[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint64_t rt_bench_dyn_filter_pfail[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint64_t rt_bench_dyn_filter_sord[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint64_t rt_bench_dyn_filter_sset[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint64_t rt_bench_dyn_filter_scount[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint64_t rt_bench_dyn_filter_sshape[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint64_t rt_bench_dyn_filter_len_sum[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint32_t rt_bench_dyn_filter_len_min[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint32_t rt_bench_dyn_filter_len_max[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint32_t rt_bench_dyn_filter_len_first[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint32_t rt_bench_dyn_filter_len_last[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint32_t rt_bench_dyn_filter_len_samples[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint64_t rt_bench_dyn_filter_env_sum[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint32_t rt_bench_dyn_filter_env_min[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint32_t rt_bench_dyn_filter_env_max[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint64_t rt_bench_dyn_filter_eprims_sum[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint64_t rt_bench_dyn_filter_lprims_sum[QR_DYNAMIC_BLAS_FILTER_MAX];
static int64_t  rt_bench_dyn_filter_fdelta_sum[QR_DYNAMIC_BLAS_FILTER_MAX];
static int32_t  rt_bench_dyn_filter_fdelta_min[QR_DYNAMIC_BLAS_FILTER_MAX];
static int32_t  rt_bench_dyn_filter_fdelta_max[QR_DYNAMIC_BLAS_FILTER_MAX];
static uint32_t rt_bench_dyn_filter_count;

/* rt_bench: the same slots, summed over a whole demo run instead of maximized over one
   `rt_stats_interval` window. The on-screen panel wants the worst frame of the window; a
   benchmark wants the cost of an average frame, so every slot is added up and the longest
   one kept as well.
   The run is started by CL_Bench_f when the timedemo clock starts and reported when the demo
   ends, and the profiler is forced on for its duration whatever rt_stats asks for. */
static qboolean rt_bench_active;
static qboolean rt_bench_interrupted;
static int      rt_bench_frames;
static double   rt_bench_start_time;
static double   rt_bench_frame_min;
static double   rt_bench_host_sum[RT_HOST_SPEED_COUNT];
static uint64_t rt_bench_covered_surfaces_sum;
static uint64_t rt_bench_covered_models_sum;
static uint64_t rt_bench_covered_emissive_us_sum;
static int      rt_bench_host_frames;
static double   rt_bench_frame_slots[RT_PROF_COUNT];
static atomic_uint32_t rt_prof_spin;

static qboolean          rt_upload_trace_on;
static qboolean          rt_dyn_blas_sorted_on;
static qboolean          rt_dyn_blas_update_on = true;
static qboolean          rt_movable_blas_refit_on = true;
static uint32_t          rt_dyn_blas_headroom_on = 25;
extern atomic_uint32_t   rs_alias_enhanced_draws;
extern atomic_uint32_t   rs_alias_pose_draws, rs_alias_pose_static, rs_alias_pose_repeat;
extern atomic_uint32_t   rs_covered_surfaces, rs_covered_models, rs_covered_emissive_us;
static uint32_t          rt_upload_lock_frames;
static QrUploadLockStats rt_upload_lock_acc;

static const char *const rt_upload_lane_names[] =
{
	"unattributed", "ents 0", "ents 1", "ents 2", "ents 3", "ents 4", "ents 5",
	"world", "alpha", "sky", "water", "animated", "particles", "viewmodel",
	"brush", "sprite", "alias", "alias surf"
};
COMPILE_TIME_ASSERT (rt_upload_lane_names_count, countof (rt_upload_lane_names) == QR_UPLOAD_LANE_COUNT);
COMPILE_TIME_ASSERT (rt_upload_lane_entities, (int)(QR_UPLOAD_LANE_ENTITIES_0 + NUM_ENTITIES_CBX) == (int)QR_UPLOAD_LANE_WORLD);

static void RT_Prof_Lock (void)
{
	uint32_t expected = 0;
	while (!Atomic_CompareExchangeUInt32 (&rt_prof_spin, &expected, 1))
		expected = 0;
}

static void RT_Prof_Unlock (void)
{
	Atomic_StoreUInt32 (&rt_prof_spin, 0);
}

static qboolean RT_Prof_IsExcludedHotspot (int slot)
{
	static const int excluded[] = {
		RT_PROF_FRAME, RT_PROF_WAIT, RT_PROF_DRAWFRAME,
		RT_PROF_ENTS_CHUNK_0, RT_PROF_ENTS_CHUNK_1, RT_PROF_ENTS_CHUNK_2,
		RT_PROF_ENTS_CHUNK_3, RT_PROF_ENTS_CHUNK_4, RT_PROF_ENTS_CHUNK_5,
		RT_PROF_BRUSH_CHAIN, RT_PROF_BRUSH_LIGHTS, RT_PROF_BRUSH_PACK, RT_PROF_BRUSH_UPLOAD,
		RT_PROF_ALIAS_POSE, RT_PROF_ALIAS_LIGHTS, RT_PROF_ALIAS_UPLOAD,
		RT_PROF_BRUSH_MATRIX, RT_PROF_BRUSH_STYLES, RT_PROF_BRUSH_CLUSTER,
		RT_PROF_PARTICLES_SIM, RT_PROF_PARTICLES_RESOLVE, RT_PROF_PARTICLES_FILL,
		RT_PROF_PARTICLES_UPLOAD, RT_PROF_FTE_CONVERT,
	};

	for (int i = 0; i < (int)countof (excluded); ++i)
		if (excluded[i] == slot)
			return true;
	return false;
}

static QrProfilerScope RT_Prof_RegisterSlot (int slot, QrProfilerGroup group, const char *label, QrProfilerScopeFlags extra)
{
	QrProfilerScopeInfo info;
	info.name = RT_ProfSlotName (slot);
	info.label = label;
	info.group = group;
	info.flags = extra | (RT_Prof_IsExcludedHotspot (slot) ? QR_PROFILER_SCOPE_NO_HOTSPOT_BIT : 0u);
	return qrProfilerRegisterScope (&info);
}

static QrProfilerCounter RT_Prof_RegisterCtr (const char *name, const char *label, QrProfilerTab tab, QrProfilerCounterFlags flags)
{
	QrProfilerCounterInfo info;
	info.name = name;
	info.label = label;
	info.tab = tab;
	info.flags = flags;
	return qrProfilerRegisterCounter (&info);
}

void RT_Prof_EnsureScopes (void)
{
	if (rt_prof_scopes_ready)
		return;

	qrProfilerInit (NULL);
	for (int i = 0; i < RT_PROF_COUNT; ++i)
		rt_prof_scope_for_slot[i] = QR_PROFILER_INVALID_INDEX;

	rt_prof_scope_for_slot[RT_PROF_FRAME] = QR_PROFILER_SCOPE_FRAME;
	rt_prof_scope_for_slot[RT_PROF_WAIT] = QR_PROFILER_SCOPE_WAIT;
	rt_prof_scope_for_slot[RT_PROF_DRAWFRAME] = QR_PROFILER_SCOPE_DRAWFRAME;

	static const int sceneSlots[] = {
		RT_PROF_SETUP, RT_PROF_BEGIN, RT_PROF_MARK, RT_PROF_EFRAGS, RT_PROF_CULL, RT_PROF_CHAIN, RT_PROF_WORLD,
		RT_PROF_SKY, RT_PROF_TELEPORTS, RT_PROF_WMODEL_LIGHTS, RT_PROF_LIGHT_FLUSH, RT_PROF_GRID_REACH, RT_PROF_GUI,
	};
	for (int i = 0; i < (int)countof (sceneSlots); ++i)
	{
		const int slot = sceneSlots[i];
		const char *label = (slot == RT_PROF_BEGIN) ? "begin (gpu wait)" : NULL;
		const QrProfilerScopeFlags extra = (slot == RT_PROF_BEGIN) ? QR_PROFILER_SCOPE_NEUTRAL_BIT : 0u;
		rt_prof_scope_for_slot[slot] = RT_Prof_RegisterSlot (slot, QR_PROFILER_GROUP_SCENE, label, extra);
	}

	static const int entitySlots[] = {
		RT_PROF_ENTS, RT_PROF_ENTS_ALIAS, RT_PROF_ENTS_BRUSH, RT_PROF_ENTS_SPRITE,
		RT_PROF_ENTS_CHUNK_0, RT_PROF_ENTS_CHUNK_1, RT_PROF_ENTS_CHUNK_2,
		RT_PROF_ENTS_CHUNK_3, RT_PROF_ENTS_CHUNK_4, RT_PROF_ENTS_CHUNK_5,
		RT_PROF_ALPHA, RT_PROF_VIEWMODEL, RT_PROF_VIEWMODEL_DRAW, RT_PROF_ELIGHTS,
		RT_PROF_PARTICLES, RT_PROF_PARTICLES_SIM, RT_PROF_PARTICLES_RESOLVE,
		RT_PROF_PARTICLES_FILL, RT_PROF_PARTICLES_UPLOAD, RT_PROF_FTE_CONVERT,
	};
	for (int i = 0; i < (int)countof (entitySlots); ++i)
		rt_prof_scope_for_slot[entitySlots[i]] = RT_Prof_RegisterSlot (entitySlots[i], QR_PROFILER_GROUP_ENTITIES, NULL, 0u);

	static const int uploadSlots[] = {
		RT_PROF_ALIAS_POSE, RT_PROF_ALIAS_LIGHTS, RT_PROF_ALIAS_UPLOAD,
		RT_PROF_BRUSH_CHAIN, RT_PROF_BRUSH_MATRIX, RT_PROF_BRUSH_STYLES,
		RT_PROF_BRUSH_CLUSTER, RT_PROF_BRUSH_LIGHTS, RT_PROF_BRUSH_PACK, RT_PROF_BRUSH_UPLOAD,
	};
	for (int i = 0; i < (int)countof (uploadSlots); ++i)
		rt_prof_scope_for_slot[uploadSlots[i]] = RT_Prof_RegisterSlot (uploadSlots[i], QR_PROFILER_GROUP_UPLOAD, NULL, 0u);

	static const char *const hostNames[RT_HOST_SPEED_COUNT] = {"host_total", "host_server", "host_gfx", "host_sound"};
	static const char *const hostLabels[RT_HOST_SPEED_COUNT] = {"TOT", "SERVER", "GFX", "SND"};
	for (int i = 0; i < RT_HOST_SPEED_COUNT; ++i)
	{
		QrProfilerScopeInfo info;
		info.name = hostNames[i];
		info.label = hostLabels[i];
		info.group = QR_PROFILER_GROUP_LOOP;
		info.flags = QR_PROFILER_SCOPE_GAUGE_BIT |
		             ((i == RT_HOST_SPEED_TOTAL || i == RT_HOST_SPEED_GFX) ? QR_PROFILER_SCOPE_FRAME_BUDGET_BIT : 0u);
		rt_prof_gauge_host[i] = qrProfilerRegisterScope (&info);
	}
	{
		QrProfilerScopeInfo info = {"host_world", "WORLD", QR_PROFILER_GROUP_LOOP, QR_PROFILER_SCOPE_GAUGE_BIT};
		rt_prof_gauge_world = qrProfilerRegisterScope (&info);
	}

	rt_prof_ctr_poly_rhi = RT_Prof_RegisterCtr ("rhi_poly_note", "poly", QR_PROFILER_TAB_CPU_RHI, QR_PROFILER_COUNTER_NOTE_BIT);
	rt_prof_ctr_clusters = RT_Prof_RegisterCtr ("clusters", "CLUSTERS", QR_PROFILER_TAB_RAYS_WORLD, QR_PROFILER_COUNTER_WHITE_BIT);
	rt_prof_ctr_sun_trace = RT_Prof_RegisterCtr ("sun_trace", "SUN TRACE", QR_PROFILER_TAB_RAYS_WORLD,
	                                             QR_PROFILER_COUNTER_TEXT_BIT | QR_PROFILER_COUNTER_WHITE_BIT);
	rt_prof_ctr_sky_holds = RT_Prof_RegisterCtr ("sky_holds", " sky holds", QR_PROFILER_TAB_RAYS_WORLD, QR_PROFILER_COUNTER_WHITE_BIT);
	rt_prof_ctr_volume = RT_Prof_RegisterCtr ("volume", "VOLUME", QR_PROFILER_TAB_RAYS_WORLD,
	                                          QR_PROFILER_COUNTER_TEXT_BIT | QR_PROFILER_COUNTER_WHITE_BIT);
	rt_prof_ctr_volume_texels = RT_Prof_RegisterCtr ("volume_texels", " texels", QR_PROFILER_TAB_RAYS_WORLD, QR_PROFILER_COUNTER_WHITE_BIT);
	rt_prof_ctr_volume_empty = RT_Prof_RegisterCtr ("volume_empty", " empty", QR_PROFILER_TAB_RAYS_WORLD, QR_PROFILER_COUNTER_WHITE_BIT);
	rt_prof_ctr_part_classic = RT_Prof_RegisterCtr ("part_classic", "PART CLASSIC", QR_PROFILER_TAB_RAYS_WORLD, 0u);
	rt_prof_ctr_part_fte = RT_Prof_RegisterCtr ("part_fte", "PART FTE", QR_PROFILER_TAB_RAYS_WORLD, 0u);
	rt_prof_ctr_part_smoke = RT_Prof_RegisterCtr ("part_smoke", "PART SMOKE", QR_PROFILER_TAB_RAYS_WORLD, 0u);
	rt_prof_ctr_part_verts = RT_Prof_RegisterCtr ("part_verts", "PART VERTS", QR_PROFILER_TAB_RAYS_WORLD, 0u);
	rt_prof_ctr_part_dropped = RT_Prof_RegisterCtr ("part_dropped", "PART DROPPED", QR_PROFILER_TAB_RAYS_WORLD,
	                                                QR_PROFILER_COUNTER_WARN_NONZERO_BIT);
	rt_prof_ctr_poly_world = RT_Prof_RegisterCtr ("world_poly_note", "poly", QR_PROFILER_TAB_RAYS_WORLD, QR_PROFILER_COUNTER_NOTE_BIT);

	rt_prof_scopes_ready = true;
}

QrProfilerScope RT_Prof_ScopeForSlot (int slot)
{
	if (!rt_prof_scopes_ready || slot < 0 || slot >= RT_PROF_COUNT)
		return QR_PROFILER_INVALID_INDEX;
	return rt_prof_scope_for_slot[slot];
}

static uint64_t RT_Prof_NonNeg (int v)
{
	return (uint64_t)(v > 0 ? v : 0);
}

static void RT_Prof_SyncWorldCounters (void)
{
	char st[128];

	if (cl.worldmodel == NULL)
	{
		qrProfilerSetCounterValue (rt_prof_ctr_clusters, 0);
		qrProfilerSetCounterText (rt_prof_ctr_sun_trace, "no map");
		qrProfilerSetCounterValue (rt_prof_ctr_sky_holds, 0);
		qrProfilerSetCounterText (rt_prof_ctr_volume, "0x0x0");
		qrProfilerSetCounterValue (rt_prof_ctr_volume_texels, 0);
		qrProfilerSetCounterValue (rt_prof_ctr_volume_empty, 0);
		return;
	}

	rt_world_report_t w;
	RT_WorldMapStats (&w);
	qrProfilerSetCounterValue (rt_prof_ctr_clusters, RT_Prof_NonNeg (w.clusters));
	q_snprintf (st, sizeof (st), "%d / %d", w.skyTracing, w.clusters);
	qrProfilerSetCounterText (rt_prof_ctr_sun_trace, st);
	qrProfilerSetCounterValue (rt_prof_ctr_sky_holds, RT_Prof_NonNeg (w.skyHolding));
	q_snprintf (st, sizeof (st), "%dx%dx%d", w.volumeDims[0], w.volumeDims[1], w.volumeDims[2]);
	qrProfilerSetCounterText (rt_prof_ctr_volume, st);
	qrProfilerSetCounterValue (rt_prof_ctr_volume_texels, RT_Prof_NonNeg (w.volumeTexels));
	qrProfilerSetCounterValue (rt_prof_ctr_volume_empty, RT_Prof_NonNeg (w.volumeEmpty));
}

static void RT_Prof_SyncParticleCounters (void)
{
	const qboolean useReport = rt_prof_report.valid;
	const int classic = useReport ? rt_prof_report.particlesClassic : rt_particles_classic;
	const int fte = useReport ? rt_prof_report.particlesFte : rt_particles_fte;
	const int smoke = useReport ? rt_prof_report.particlesSmoke : rt_particles_smoke;
	const int verts = useReport ? rt_prof_report.particlesVertices : rt_particles_vertices;
	const int dropped = useReport ? rt_prof_report.particlesDropped : rt_particles_dropped;

	qrProfilerSetCounterValue (rt_prof_ctr_part_classic, RT_Prof_NonNeg (classic));
	qrProfilerSetCounterValue (rt_prof_ctr_part_fte, RT_Prof_NonNeg (fte));
	qrProfilerSetCounterValue (rt_prof_ctr_part_smoke, RT_Prof_NonNeg (smoke));
	qrProfilerSetCounterValue (rt_prof_ctr_part_verts, RT_Prof_NonNeg (verts));
	qrProfilerSetCounterValue (rt_prof_ctr_part_dropped, RT_Prof_NonNeg (dropped));
}

void RT_Prof_SyncHostOverlayData (void)
{
	char st[128];

	if (!rt_prof_scopes_ready)
		return;

	for (int i = 0; i < RT_HOST_SPEED_COUNT; ++i)
		qrProfilerSetGauge (rt_prof_gauge_host[i], rt_host_speeds_ms[i]);
	qrProfilerSetGauge (rt_prof_gauge_world, rt_world_draw_ms);

	RT_Prof_SyncWorldCounters ();
	RT_Prof_SyncParticleCounters ();

	q_snprintf (st, sizeof (st), "wpoly %u/%u epoly %u/%u sky %u/%u", Atomic_LoadUInt32 (&rs_brushpolys),
	            Atomic_LoadUInt32 (&rs_brushpasses), Atomic_LoadUInt32 (&rs_aliaspolys), Atomic_LoadUInt32 (&rs_aliaspasses),
	            Atomic_LoadUInt32 (&rs_skypolys), Atomic_LoadUInt32 (&rs_skypasses));
	qrProfilerSetCounterText (rt_prof_ctr_poly_rhi, st);
	qrProfilerSetCounterText (rt_prof_ctr_poly_world, st);
}

static double   rt_bench_last_frame_end;
static QrFrameStats            rt_bench_renderer_stats;
static QrComposePostGpuTimings rt_bench_compose_post_stats;
static uint32_t                rt_end_task_serial;
static uint32_t                rt_end_task_current_serial;
static uint32_t                rt_end_task_finished_serial;
static double                  rt_end_task_finished_ms;
static QrFrameStats            rt_end_task_finished_stats;
static QrComposePostGpuTimings rt_end_task_finished_compose_post;
static uint32_t                rt_bench_pending_end_serial;
static int                     rt_bench_pending_end_index;

static double          rt_bench_host_detail_sum[RT_HOST_DETAIL_COUNT];
static int             rt_bench_host_detail_frames;
static atomic_uint32_t rt_bench_churn_frame[RT_CHURN_COUNT];
static uint64_t        rt_bench_churn_sum[RT_CHURN_COUNT];

static double   rt_critpath_wave_start;
static double   rt_critpath_branch_end[RT_CRITPATH_BRANCH_COUNT];
static double   rt_critpath_vm_end;
static double   rt_critpath_gui_end;
static double   rt_bench_critpath_wave_sum_ms;
static double   rt_bench_critpath_wave_max_ms;
static uint32_t rt_bench_critpath_wins[RT_CRITPATH_BRANCH_COUNT];
static uint32_t rt_bench_critpath_gui_after_vm;
static uint32_t rt_bench_critpath_frames;

static double   rt_bench_idtech8_sum[14];
static uint32_t rt_bench_idtech8_async_frames;
static uint32_t rt_bench_idtech8_samples;
static double   rt_bench_compose_post_sum[6];
static uint32_t rt_bench_compose_post_samples;

#define RT_BENCH_FRAME_CAPACITY 32768

typedef struct
{
	double                  timeMs;
	double                  intervalMs;
	double                  hostIntervalMs;
	double                  clientTime;
	double                  slots[RT_PROF_COUNT];
	QrFrameStats            renderer;
	QrComposePostGpuTimings composePost;
	int                     keyGame;
	int                     paused;
	int                     signon;
} rt_bench_frame_t;

static rt_bench_frame_t *rt_bench_frame_samples;
static int              rt_bench_frame_sample_count;
static unsigned         rt_bench_capture_id;

/* What the results screen of the benchmark menu shows, filled by RT_Bench_Report. */
rt_bench_result_t rt_bench_result;

qboolean RT_Bench_Active (void)
{
	return rt_bench_active;
}

void RT_Bench_Start (void)
{
	if (!rt_bench_frame_samples)
		rt_bench_frame_samples = Mem_Alloc (RT_BENCH_FRAME_CAPACITY * sizeof (*rt_bench_frame_samples));

	RT_Prof_EnsureScopes ();
	qrProfilerBenchBegin ();
	rt_bench_active = true;
	rt_bench_interrupted = false;
	rt_bench_frames = 0;
	rt_bench_start_time = Sys_DoubleTime ();
	rt_bench_frame_min = 0.0;
	rt_bench_last_frame_end = 0.0;
	rt_bench_frame_sample_count = 0;
	RT_Prof_Lock ();
	memset (rt_bench_frame_slots, 0, sizeof (rt_bench_frame_slots));
	memset (&rt_bench_renderer_stats, 0, sizeof (rt_bench_renderer_stats));
	rt_bench_compose_post_stats = (QrComposePostGpuTimings){0};
	memset (rt_bench_host_sum, 0, sizeof (rt_bench_host_sum));
	for (int i = 0; i < RT_HOST_DETAIL_COUNT; ++i)
		rt_bench_host_detail_sum[i] = 0.0;
	for (int i = 0; i < RT_CHURN_COUNT; ++i)
	{
		rt_bench_churn_sum[i] = 0u;
		Atomic_StoreUInt32 (&rt_bench_churn_frame[i], 0u);
	}
	rt_critpath_wave_start = 0.0;
	for (int i = 0; i < RT_CRITPATH_BRANCH_COUNT; ++i)
	{
		rt_critpath_branch_end[i] = 0.0;
		rt_bench_critpath_wins[i] = 0u;
	}
	rt_critpath_vm_end = 0.0;
	rt_critpath_gui_end = 0.0;
	rt_bench_critpath_wave_sum_ms = 0.0;
	rt_bench_critpath_wave_max_ms = 0.0;
	rt_bench_critpath_gui_after_vm = 0;
	rt_bench_critpath_frames = 0;
	for (int i = 0; i < 14; ++i)
		rt_bench_idtech8_sum[i] = 0.0;
	rt_bench_idtech8_async_frames = 0;
	rt_bench_idtech8_samples = 0;
	for (int i = 0; i < 6; ++i)
		rt_bench_compose_post_sum[i] = 0.0;
	rt_bench_compose_post_samples = 0;
	rt_end_task_finished_serial = 0;
	memset (&rt_end_task_finished_stats, 0, sizeof (rt_end_task_finished_stats));
	rt_end_task_finished_compose_post = (QrComposePostGpuTimings){0};
	rt_bench_pending_end_serial = 0;
	RT_Prof_Unlock ();
	rt_bench_host_frames = 0;
	rt_bench_host_detail_frames = 0;
	rt_bench_covered_surfaces_sum = 0;
	rt_bench_covered_models_sum = 0;
	rt_bench_covered_emissive_us_sum = 0;
	rt_bench_dyn_blas_builds = 0;
	rt_bench_dyn_blas_recreations = 0;
	rt_bench_dyn_blas_create_ms = 0;
	rt_bench_dyn_blas_samples = 0;
	rt_bench_static_world_rebuilds = 0;
	rt_bench_static_movable_rebuilds = 0;
	rt_bench_static_movable_refits = 0;
	rt_bench_tlas_recreations = 0;
	rt_bench_instanced_mesh_max = 0;
	rt_bench_instanced_instance_sum = 0;
	rt_bench_dyn_filter_count = 0;
	rt_particles_dropped = 0;
	rt_particles_emit_culled = 0;
	rt_particles_emit_faded = 0;
	RT_ClusterVolumeResetVerify ();
	rt_fte_convert_bytes = 0;
	rt_particle_upload_bytes = 0;
}

void RT_Bench_Stop (void)
{
	rt_bench_active = false;
	qrProfilerBenchEnd ();
}

void RT_Bench_Interrupt (void)
{
	if (rt_bench_active)
		rt_bench_interrupted = true;
}

qboolean RT_Bench_Interrupted (void)
{
	return rt_bench_interrupted;
}

void RT_Bench_HostFrame (void)
{
	if (!rt_bench_active)
		return;

	for (int i = 0; i < RT_HOST_SPEED_COUNT; i++)
		rt_bench_host_sum[i] += rt_host_speeds_ms[i];

	++rt_bench_host_frames;
}

void RT_Bench_RecordHostDetail (const double detail_ms[RT_HOST_DETAIL_COUNT])
{
	if (!rt_bench_active || !detail_ms)
		return;

	for (int i = 0; i < RT_HOST_DETAIL_COUNT; ++i)
		rt_bench_host_detail_sum[i] += detail_ms[i];
	++rt_bench_host_detail_frames;
}

void RT_Bench_AddChurn (int counter, uint32_t count)
{
	if (!rt_bench_active || counter < 0 || counter >= RT_CHURN_COUNT || count == 0u)
		return;

	Atomic_AddUInt32 (&rt_bench_churn_frame[counter], count);
}

void RT_CritPath_BeginWave (void)
{
	if (!rt_bench_active)
		return;

	rt_critpath_wave_start = Sys_DoubleTime ();
	for (int i = 0; i < RT_CRITPATH_BRANCH_COUNT; ++i)
		rt_critpath_branch_end[i] = 0.0;
	rt_critpath_vm_end = 0.0;
}

void RT_CritPath_EndBranch (int branch)
{
	if (!rt_bench_active || branch < 0 || branch >= RT_CRITPATH_BRANCH_COUNT)
		return;

	const double now = Sys_DoubleTime ();
	RT_Prof_Lock ();
	if (now > rt_critpath_branch_end[branch])
		rt_critpath_branch_end[branch] = now;
	RT_Prof_Unlock ();
}

void RT_CritPath_EndViewModel (void)
{
	if (!rt_bench_active)
		return;

	rt_critpath_vm_end = Sys_DoubleTime ();
}

void RT_CritPath_EndGui (void)
{
	if (!rt_bench_active)
		return;

	rt_critpath_gui_end = Sys_DoubleTime ();
}

void RT_CritPath_ResolveFrame (void)
{
	if (!rt_bench_active || rt_critpath_wave_start <= 0.0)
		return;

	int    winner = -1;
	double max_end = 0.0;
	for (int i = 0; i < RT_CRITPATH_BRANCH_COUNT; ++i)
	{
		if (rt_critpath_branch_end[i] > max_end)
		{
			max_end = rt_critpath_branch_end[i];
			winner = i;
		}
	}

	if (winner >= 0 && max_end >= rt_critpath_wave_start)
	{
		const double span_ms = (max_end - rt_critpath_wave_start) * 1000.0;
		RT_Prof_Lock ();
		rt_bench_critpath_wave_sum_ms += span_ms;
		if (span_ms > rt_bench_critpath_wave_max_ms)
			rt_bench_critpath_wave_max_ms = span_ms;
		rt_bench_critpath_wins[winner]++;
		if (rt_critpath_gui_end > rt_critpath_vm_end && rt_critpath_vm_end > 0.0)
			rt_bench_critpath_gui_after_vm++;
		rt_bench_critpath_frames++;
		RT_Prof_Unlock ();
	}
	rt_critpath_wave_start = 0.0;
}

double RT_Prof_Begin (void)
{
	return qrProfilerBegin ();
}

void RT_Prof_End (int slot, double start)
{
	if (start == 0.0)
		return;

	qrProfilerEnd (RT_Prof_ScopeForSlot (slot), start);
}

void RT_Prof_Sample (int slot, double ms)
{
	qrProfilerSample (RT_Prof_ScopeForSlot (slot), ms);
}

void RT_Prof_FrameStart (void)
{
	static qboolean rt_prof_window_was_enabled;

	GL_SynchronizeEndRenderingTask ();
	RT_Prof_EnsureScopes ();
	const qboolean enabled = RT_StatsPanel (RT_STATS_PROFILE);
	if (enabled != rt_prof_window_was_enabled)
	{
		rt_prof_report.valid = false;
		rt_prof_window_was_enabled = enabled;
	}
	qrProfilerFrameBegin (enabled ? QR_TRUE : QR_FALSE);
	rt_prof_capture_frame = (qrProfilerFrameCaptured () != QR_FALSE);

	const qboolean dyn_blas_sorted = CVAR_TO_BOOL (rt_dyn_blas_sorted);

	if (dyn_blas_sorted != rt_dyn_blas_sorted_on)
	{
		rt_dyn_blas_sorted_on = dyn_blas_sorted;
		qrSetDynamicShapeSortedReuse (vulkan_globals.instance, dyn_blas_sorted);
	}

	const qboolean dyn_blas_update = CVAR_TO_BOOL (rt_dyn_blas_update);

	if (dyn_blas_update != rt_dyn_blas_update_on)
	{
		rt_dyn_blas_update_on = dyn_blas_update;
		qrSetDynamicShapeRefit (vulkan_globals.instance, dyn_blas_update);
	}

	const qboolean movable_blas_refit = CVAR_TO_BOOL (rt_movable_blas_refit);

	if (movable_blas_refit != rt_movable_blas_refit_on)
	{
		rt_movable_blas_refit_on = movable_blas_refit;
		qrSetMovableBlasRefit (vulkan_globals.instance, movable_blas_refit);
	}

	const uint32_t dyn_blas_headroom = (uint32_t)CLAMP (0.0f, rt_dyn_blas_headroom.value, 100.0f);

	if (dyn_blas_headroom != rt_dyn_blas_headroom_on)
	{
		rt_dyn_blas_headroom_on = dyn_blas_headroom;
		qrSetDynamicShapeHeadroom (vulkan_globals.instance, dyn_blas_headroom);
	}

	if (!rt_prof_capture_frame)
		return;

	if (rt_bench_active)
	{
		RT_Prof_Lock ();
		memset (rt_bench_frame_slots, 0, sizeof (rt_bench_frame_slots));
		memset (&rt_bench_renderer_stats, 0, sizeof (rt_bench_renderer_stats));
		rt_bench_compose_post_stats = (QrComposePostGpuTimings){0};
		for (int i = 0; i < RT_CHURN_COUNT; ++i)
			Atomic_StoreUInt32 (&rt_bench_churn_frame[i], 0u);
		RT_Prof_Unlock ();
	}

	RT_PointClusterCacheStats (NULL, NULL, &rt_particle_cache_total_ms_last, NULL);

	const qboolean upload_trace = rt_upload_trace.value != 0;

	if (upload_trace != rt_upload_trace_on)
	{
		rt_upload_trace_on = upload_trace;
		rt_upload_lock_frames = 0;
		memset (&rt_upload_lock_acc, 0, sizeof (rt_upload_lock_acc));
	}

	qrSetUploadLockTracing (vulkan_globals.instance, upload_trace);
	if (upload_trace)
		qrUploadLockStatsReset (vulkan_globals.instance);
}

static void RT_Prof_RecordBenchSample (double now, uint32_t end_serial)
{
	RT_Prof_Lock ();
	if (rt_bench_frame_sample_count < RT_BENCH_FRAME_CAPACITY)
	{
		rt_bench_frame_t *sample = &rt_bench_frame_samples[rt_bench_frame_sample_count++];
		sample->timeMs = (now - rt_bench_start_time) * 1000.0;
		sample->intervalMs = rt_bench_last_frame_end > 0.0 ? (now - rt_bench_last_frame_end) * 1000.0 : 0.0;
		sample->hostIntervalMs = host_rawframetime * 1000.0;
		sample->clientTime = cl.time;
		for (int i = 0; i < RT_PROF_COUNT; ++i)
			sample->slots[i] = rt_bench_frame_slots[i];
		sample->renderer = rt_bench_renderer_stats;
		sample->composePost = rt_bench_compose_post_stats;
		sample->keyGame = key_dest == key_game;
		sample->paused = sv.paused || cl.paused;
		sample->signon = cls.signon;

		if (end_serial != 0)
		{
			sample->slots[RT_PROF_DRAWFRAME] = 0.0;
			sample->renderer = (QrFrameStats){0};
			sample->composePost = (QrComposePostGpuTimings){0};

			if (RT_EndFrameConsumesEarlyResult (end_serial, rt_end_task_finished_serial))
			{
				sample->slots[RT_PROF_DRAWFRAME] += rt_end_task_finished_ms;
				sample->renderer = rt_end_task_finished_stats;
				sample->composePost = rt_end_task_finished_compose_post;
				rt_end_task_finished_serial = 0;
			}
			else
			{
				rt_bench_pending_end_serial = end_serial;
				rt_bench_pending_end_index = rt_bench_frame_sample_count - 1;
			}
		}
	}
	rt_bench_covered_surfaces_sum += Atomic_LoadUInt32 (&rs_covered_surfaces);
	rt_bench_covered_models_sum += Atomic_LoadUInt32 (&rs_covered_models);
	rt_bench_covered_emissive_us_sum += Atomic_LoadUInt32 (&rs_covered_emissive_us);
	if (cl_numvisedicts > 0)
		rt_bench_churn_sum[RT_CHURN_VISEDICTS] += (uint64_t)cl_numvisedicts;
	for (int i = 1; i < RT_CHURN_COUNT; ++i)
		rt_bench_churn_sum[i] += Atomic_ExchangeUInt32 (&rt_bench_churn_frame[i], 0u);
	RT_Prof_Unlock ();
	rt_bench_last_frame_end = now;
	++rt_bench_frames;
}

void RT_Prof_FrameEnd (void)
{
	if (!rt_prof_capture_frame)
		return;

	const uint32_t end_serial = rt_end_task_current_serial;
	rt_end_task_current_serial = 0;

	double cacheTotalMs;
	RT_PointClusterCacheStats (NULL, NULL, &cacheTotalMs, NULL);
	RT_Prof_Sample (RT_PROF_PARTICLES_RESOLVE, cacheTotalMs - rt_particle_cache_total_ms_last);
	rt_particle_cache_total_ms_last = cacheTotalMs;

	double frame_scopes[QR_PROFILER_MAX_SCOPES];
	qrProfilerFrameEnd (frame_scopes, QR_PROFILER_MAX_SCOPES);

	if (rt_bench_active)
	{
		const double frame_ms = frame_scopes[QR_PROFILER_SCOPE_FRAME];
		RT_Prof_Lock ();
		for (int i = 0; i < RT_PROF_COUNT; ++i)
			rt_bench_frame_slots[i] = frame_scopes[rt_prof_scope_for_slot[i]];
		if (rt_bench_frames == 0 || frame_ms < rt_bench_frame_min)
			rt_bench_frame_min = frame_ms;
		RT_Prof_Unlock ();
		RT_Prof_RecordBenchSample (Sys_DoubleTime (), end_serial);
	}

	if (rt_upload_trace_on)
	{
		QrUploadLockStats stats = {0};

		qrGetUploadLockStats (vulkan_globals.instance, &stats);

		if (stats.valid)
		{
			for (uint32_t i = 0; i < QR_UPLOAD_LANE_COUNT; ++i)
			{
				rt_upload_lock_acc.lanes[i].calls += stats.lanes[i].calls;
				rt_upload_lock_acc.lanes[i].waitSumNs += stats.lanes[i].waitSumNs;
				rt_upload_lock_acc.lanes[i].holdSumNs += stats.lanes[i].holdSumNs;

				if (stats.lanes[i].waitMaxNs > rt_upload_lock_acc.lanes[i].waitMaxNs)
					rt_upload_lock_acc.lanes[i].waitMaxNs = stats.lanes[i].waitMaxNs;
				if (stats.lanes[i].holdMaxNs > rt_upload_lock_acc.lanes[i].holdMaxNs)
					rt_upload_lock_acc.lanes[i].holdMaxNs = stats.lanes[i].holdMaxNs;
			}

			rt_upload_lock_acc.boundsScanSumNs += stats.boundsScanSumNs;
			rt_upload_lock_acc.boundsScanCalls += stats.boundsScanCalls;
			rt_upload_lock_acc.boundsScanVerts += stats.boundsScanVerts;

			++rt_upload_lock_frames;
		}
	}
}

static void RT_Bench_AddDynamicFilterStats (const QrFrameStats *stats)
{
	uint32_t i;
	uint32_t slot;

	for (i = 0; i < stats->dynamicFilterCount; i++)
	{
		const QrDynamicBlasFilterCounters *src = &stats->dynamicFilters[i];

		for (slot = 0; slot < rt_bench_dyn_filter_count; slot++)
		{
			if (rt_bench_dyn_filter_id[slot] == src->filter)
				break;
		}

		if (slot == rt_bench_dyn_filter_count)
		{
			if (rt_bench_dyn_filter_count >= QR_DYNAMIC_BLAS_FILTER_MAX)
				continue;

			slot = rt_bench_dyn_filter_count++;
			rt_bench_dyn_filter_id[slot] = src->filter;
			rt_bench_dyn_filter_builds[slot] = 0;
			rt_bench_dyn_filter_recreates[slot] = 0;
			rt_bench_dyn_filter_pfail[slot] = 0;
			rt_bench_dyn_filter_sord[slot] = 0;
			rt_bench_dyn_filter_sset[slot] = 0;
			rt_bench_dyn_filter_scount[slot] = 0;
			rt_bench_dyn_filter_sshape[slot] = 0;
			rt_bench_dyn_filter_len_sum[slot] = 0;
			rt_bench_dyn_filter_len_first[slot] = 0;
			rt_bench_dyn_filter_len_last[slot] = 0;
			rt_bench_dyn_filter_len_samples[slot] = 0;
			rt_bench_dyn_filter_env_sum[slot] = 0;
			rt_bench_dyn_filter_env_min[slot] = 0;
			rt_bench_dyn_filter_env_max[slot] = 0;
			rt_bench_dyn_filter_eprims_sum[slot] = 0;
			rt_bench_dyn_filter_lprims_sum[slot] = 0;
			rt_bench_dyn_filter_fdelta_sum[slot] = 0;
			rt_bench_dyn_filter_fdelta_min[slot] = 0;
			rt_bench_dyn_filter_fdelta_max[slot] = 0;
		}

		rt_bench_dyn_filter_builds[slot] += src->builds;
		rt_bench_dyn_filter_recreates[slot] += src->recreates;
		rt_bench_dyn_filter_pfail[slot] += src->positionalFails;
		rt_bench_dyn_filter_sord[slot] += src->sortedPassPositionalFails;
		rt_bench_dyn_filter_sset[slot] += src->sortedFails;
		rt_bench_dyn_filter_scount[slot] += src->sortedCountFails;
		rt_bench_dyn_filter_sshape[slot] += src->sortedShapeFails;

		if (rt_bench_dyn_filter_len_samples[slot] == 0)
		{
			rt_bench_dyn_filter_len_min[slot] = src->geometryCount;
			rt_bench_dyn_filter_len_max[slot] = src->geometryCount;
		}
		else
		{
			if (src->geometryCount < rt_bench_dyn_filter_len_min[slot])
				rt_bench_dyn_filter_len_min[slot] = src->geometryCount;
			if (src->geometryCount > rt_bench_dyn_filter_len_max[slot])
				rt_bench_dyn_filter_len_max[slot] = src->geometryCount;
		}

		rt_bench_dyn_filter_len_sum[slot] += src->geometryCount;
		if (rt_bench_dyn_filter_len_first[slot] == 0)
			rt_bench_dyn_filter_len_first[slot] = src->geometryCount;
		rt_bench_dyn_filter_len_last[slot] = src->geometryCount;
		rt_bench_dyn_filter_len_samples[slot]++;

		if (rt_bench_dyn_filter_env_max[slot] == 0 || src->envelopeCount > rt_bench_dyn_filter_env_max[slot])
			rt_bench_dyn_filter_env_max[slot] = src->envelopeCount;
		if (rt_bench_dyn_filter_env_min[slot] == 0 || src->envelopeCount < rt_bench_dyn_filter_env_min[slot])
			rt_bench_dyn_filter_env_min[slot] = src->envelopeCount;
		rt_bench_dyn_filter_env_sum[slot] += src->envelopeCount;
		rt_bench_dyn_filter_eprims_sum[slot] += src->envelopePrimitives;
		rt_bench_dyn_filter_lprims_sum[slot] += src->listPrimitives;

		rt_bench_dyn_filter_fdelta_sum[slot] += src->failDeltaSum;
		if (src->failDeltaMin < rt_bench_dyn_filter_fdelta_min[slot])
			rt_bench_dyn_filter_fdelta_min[slot] = src->failDeltaMin;
		if (src->failDeltaMax > rt_bench_dyn_filter_fdelta_max[slot])
			rt_bench_dyn_filter_fdelta_max[slot] = src->failDeltaMax;
	}
}

static void RT_Bench_AddRendererStats (const QrFrameStats *stats)
{
	rt_bench_dyn_blas_builds += stats->dynamicBlasBuilds;
	rt_bench_dyn_blas_recreations += stats->dynamicBlasRecreations;
	rt_bench_dyn_blas_create_ms += stats->dynamicBlasCreateMs;
	rt_bench_static_world_rebuilds += stats->staticWorldRebuilds;
	rt_bench_static_movable_rebuilds += stats->staticMovableRebuilds;
	rt_bench_static_movable_refits += stats->staticMovableRefits;
	rt_bench_tlas_recreations += stats->tlasRecreations;
	if (stats->instancedMeshCount > rt_bench_instanced_mesh_max)
		rt_bench_instanced_mesh_max = stats->instancedMeshCount;
	rt_bench_instanced_instance_sum += stats->instancedInstanceCount;
	++rt_bench_dyn_blas_samples;
	RT_Bench_AddDynamicFilterStats (stats);
}

static void RT_Bench_AccumulateGpuSubpasses (const QrIdTech8GpuTimings *id8, const QrComposePostGpuTimings *cp)
{
	if (id8 && id8->valid)
	{
		rt_bench_idtech8_sum[0] += id8->lightGridMs;
		rt_bench_idtech8_sum[1] += id8->lightVolumeTraceMs;
		rt_bench_idtech8_sum[2] += id8->lightVolumeShadeMs;
		rt_bench_idtech8_sum[3] += id8->lightVolumeIntegrateMs;
		rt_bench_idtech8_sum[4] += id8->wrcWarmupMs;
		rt_bench_idtech8_sum[5] += id8->finalGatherMs;
		rt_bench_idtech8_sum[6] += id8->giDenoiseMs;
		rt_bench_idtech8_sum[7] += id8->giUpscaleMs;
		rt_bench_idtech8_sum[8] += id8->indSpecHiZMs;
		rt_bench_idtech8_sum[9] += id8->indSpecTraceMs;
		rt_bench_idtech8_sum[10] += id8->indSpecUpscaleMs;
		rt_bench_idtech8_sum[11] += id8->ssdoTraceMs;
		rt_bench_idtech8_sum[12] += id8->ssdoDenoiseMs;
		rt_bench_idtech8_sum[13] += id8->froxelsMs;
		if (id8->asyncComputeActive)
			++rt_bench_idtech8_async_frames;
		++rt_bench_idtech8_samples;
	}
	if (cp && cp->valid)
	{
		rt_bench_compose_post_sum[0] += cp->composeTemporalMs;
		rt_bench_compose_post_sum[1] += cp->composeAtrousMs;
		rt_bench_compose_post_sum[2] += cp->composeOverlayMs;
		rt_bench_compose_post_sum[3] += cp->composeOpticalMs;
		rt_bench_compose_post_sum[4] += cp->postFinishMs;
		rt_bench_compose_post_sum[5] += cp->postCopyMs;
		++rt_bench_compose_post_samples;
	}
}

static void RT_Prof_RecordRenderer (void)
{
	QrFrameStats            stats = {0};
	QrIdTech8GpuTimings     id8 = {0};
	QrComposePostGpuTimings cp = {0};

	if (qrGetFrameStatsEx (vulkan_globals.instance, &stats) != QR_SUCCESS || !stats.cpuTimingValid)
		return;

	const qboolean have_id8 = (qrGetIdTech8GpuTimings (vulkan_globals.instance, &id8) == QR_SUCCESS);
	const qboolean have_cp = (qrGetComposePostGpuTimings (vulkan_globals.instance, &cp) == QR_SUCCESS);

	qrProfilerRecordRenderer (&stats);

	if (rt_bench_active)
	{
		RT_Prof_Lock ();
		rt_bench_renderer_stats = stats;
		rt_bench_compose_post_stats = have_cp ? cp : (QrComposePostGpuTimings){0};
		RT_Bench_AddRendererStats (&stats);
		RT_Bench_AccumulateGpuSubpasses (have_id8 ? &id8 : NULL, have_cp ? &cp : NULL);
		RT_Prof_Unlock ();
	}
}

static void RT_Prof_EndTaskRecord (uint32_t serial, double start, const QrFrameStats *stats,
                                   const QrIdTech8GpuTimings *id8, const QrComposePostGpuTimings *cp)
{
	const qboolean measured = (start != 0.0);
	const double   ms = measured ? (qrProfilerNow () - start) * 1000.0 : -1.0;

	qrProfilerRecordAsync (QR_PROFILER_SCOPE_DRAWFRAME, ms, stats);

	if (!measured || !rt_bench_active)
		return;

	RT_Prof_Lock ();
	if (stats)
	{
		RT_Bench_AddRendererStats (stats);
		RT_Bench_AccumulateGpuSubpasses (id8, cp);
	}

	if (RT_EndTaskResultMergesNow (rt_bench_pending_end_serial, serial))
	{
		rt_bench_frame_t *sample = &rt_bench_frame_samples[rt_bench_pending_end_index];

		sample->slots[RT_PROF_DRAWFRAME] += ms;
		if (stats)
			sample->renderer = *stats;
		if (cp)
			sample->composePost = *cp;
		rt_bench_pending_end_serial = 0;
	}
	else
	{
		rt_end_task_finished_serial = serial;
		rt_end_task_finished_ms = ms;
		if (stats)
			rt_end_task_finished_stats = *stats;
		else
			rt_end_task_finished_stats = (QrFrameStats){0};
		if (cp)
			rt_end_task_finished_compose_post = *cp;
		else
			rt_end_task_finished_compose_post = (QrComposePostGpuTimings){0};
	}
	RT_Prof_Unlock ();
}

void RT_Prof_Update (void)
{
	if (!RT_StatsPanel (RT_STATS_PROFILE))
		return;

	double interval = CLAMP (QR_PROFILER_MIN_WINDOW_SEC, CVAR_TO_FLOAT (rt_stats_interval), QR_PROFILER_MAX_WINDOW_SEC);
	if (!(interval >= QR_PROFILER_MIN_WINDOW_SEC && interval <= QR_PROFILER_MAX_WINDOW_SEC))
		interval = QR_PROFILER_DEFAULT_WINDOW_SEC;
	if (!qrProfilerTryPublish ((float)interval))
		return;

	QrProfilerReport rep;
	qrProfilerGetReport (&rep);

	memset (&rt_prof_report, 0, sizeof (rt_prof_report));
	rt_prof_report.windowId = rep.windowId;
	rt_prof_report.frames = rep.frames;
	rt_prof_report.fps = rep.fps;
	rt_prof_report.frameMs = rep.maxMs[QR_PROFILER_SCOPE_FRAME];
	rt_prof_report.waitMs = rep.maxMs[QR_PROFILER_SCOPE_WAIT];

	for (int i = 0; i < RT_PROF_COUNT; ++i)
	{
		const QrProfilerScope scope = rt_prof_scope_for_slot[i];
		rt_prof_ms[i] = (scope < rep.scopeCount) ? (double)rep.maxMs[scope] : 0.0;
		rt_prof_report.ms[i] = (scope < rep.scopeCount) ? rep.maxMs[scope] : 0.0f;
		rt_prof_report.averageMs[i] = (scope < rep.scopeCount) ? rep.averageMs[scope] : 0.0f;
	}
	for (int i = 0; i < QR_CPU_PASS_COUNT; ++i)
	{
		rt_prof_report.rendererAverageMs[i] = rep.rendererAverageMs[i];
		rt_prof_report.rendererMaxMs[i] = rep.rendererMaxMs[i];
	}
	rt_prof_report.rendererSamples = (int)rep.rendererSamples;

	rt_prof_report.particlesClassic = rt_particles_classic;
	rt_prof_report.particlesFte = rt_particles_fte;
	rt_prof_report.particlesVertices = rt_particles_vertices;
	rt_prof_report.particlesSmoke = rt_particles_smoke;
	rt_prof_report.particlesDropped = rt_particles_dropped;
	rt_prof_report.particlesEmitCulled = rt_particles_emit_culled;
	rt_prof_report.particlesEmitFaded = rt_particles_emit_faded;
	RT_ClusterVolumeVerifyStats (&rt_particles_volume_samples, &rt_particles_volume_mismatch,
		&rt_particles_volume_lost, &rt_particles_volume_extra);
	rt_prof_report.volumeVerifySamples = rt_particles_volume_samples;
	rt_prof_report.volumeVerifyMismatch = rt_particles_volume_mismatch;
	rt_prof_report.volumeVerifyLost = rt_particles_volume_lost;
	rt_prof_report.volumeVerifyExtra = rt_particles_volume_extra;
	rt_prof_report.fteConvertBytes = rt_fte_convert_bytes;
	rt_prof_report.particleUploadBytes = rt_particle_upload_bytes;

	uint64_t particleCacheHits, particleCacheMisses;
	double   particleCacheAvgNs;
	RT_PointClusterCacheStats (&particleCacheHits, &particleCacheMisses, NULL, &particleCacheAvgNs);
	rt_prof_report.particleResolveCacheHits = particleCacheHits - rt_particle_cache_hits_last;
	rt_prof_report.particleResolveCacheMisses = particleCacheMisses - rt_particle_cache_misses_last;
	rt_prof_report.particleResolveCacheAvgNs = particleCacheAvgNs;
	rt_particle_cache_hits_last = particleCacheHits;
	rt_particle_cache_misses_last = particleCacheMisses;
	rt_prof_report.valid = true;

	if (!rt_bench_active)
	{
		rt_particles_dropped = 0;
		rt_particles_emit_culled = 0;
		rt_particles_emit_faded = 0;
		RT_ClusterVolumeResetVerify ();
		rt_fte_convert_bytes = 0;
		rt_particle_upload_bytes = 0;
	}
}

/*
================
RT_Bench_Report

Appends the accumulated profile of a demo run to benchmark.log in the game directory. The
header names the demo, the frame count, the wall time and the settings that shape the host
frame, so two runs can only differ in what the code does; every slot follows with its average
and its longest time, and the cluster counters close the run. Play the same demo before and
after a change and diff the two blocks, which is what the benchmark is for.
================
*/
#define RT_BENCH_FILE "benchmark.log"

static void RT_Bench_Setting (FILE *f, const char *name)
{
	const cvar_t *var = Cvar_FindVar (name);

	// a name that no longer exists is marked instead of printed empty
	fprintf (f, " %s=%s", name, var ? var->string : "?");
}

static void RT_Bench_Column (FILE *f, const char *prefix, const char *name)
{
	fprintf (f, ",%s", prefix);
	for (; *name; ++name)
		fputc (*name == ' ' ? '_' : *name, f);
	fputs ("_ms", f);
}

static void RT_Bench_WriteComposeSubpassCsv (FILE *f, const QrComposePostGpuTimings *cp)
{
	char line[192];

	if (!cp->valid)
	{
		fputs (",0.0000,0.0000,0.0000,0.0000,0.0000,0.0000", f);
		return;
	}

	q_snprintf (line, sizeof (line), ",%.4f,%.4f,%.4f,%.4f,%.4f,%.4f",
	            cp->composeTemporalMs, cp->composeAtrousMs, cp->composeOverlayMs,
	            cp->composeOpticalMs, cp->postFinishMs, cp->postCopyMs);
	fputs (line, f);
}

static void RT_Bench_WriteFrameRow (FILE *f, const rt_bench_frame_t *sample, int index)
{
	const QrFrameStats *stats = &sample->renderer;
	char                buf[256];

	q_snprintf (buf, sizeof (buf), "%d,%.4f,%.4f,%.4f,%.6f,%d,%d,%d,%u,%.4f", index, sample->timeMs,
	            sample->intervalMs, sample->hostIntervalMs, sample->clientTime,
	            sample->keyGame, sample->paused, sample->signon, stats->gpuTimingValid, stats->gpuFrameMs);
	fputs (buf, f);
	for (int j = 0; j < RT_PROF_COUNT; ++j)
	{
		q_snprintf (buf, sizeof (buf), ",%.4f", sample->slots[j]);
		fputs (buf, f);
	}
	for (int j = 0; j < QR_CPU_PASS_COUNT; ++j)
	{
		q_snprintf (buf, sizeof (buf), ",%.4f", stats->cpuPassMs[j]);
		fputs (buf, f);
	}
	for (int j = 0; j < QR_GPU_PASS_COUNT; ++j)
	{
		q_snprintf (buf, sizeof (buf), ",%.4f", stats->gpuPassMs[j]);
		fputs (buf, f);
	}
	RT_Bench_WriteComposeSubpassCsv (f, &sample->composePost);
	q_snprintf (buf, sizeof (buf), ",%u,%u,%u,%u\n", stats->apiCallsGeometry, stats->apiCallsRasterized,
	            stats->apiCallsLights, stats->renderedUiOnly);
	fputs (buf, f);
}

static void RT_Bench_WriteFrames (FILE *log, const char *demo)
{
	char stamp[32];
	char name[80];
	char path[MAX_OSPATH];
	const time_t now = time (NULL);
	struct tm *local = localtime (&now);
	FILE *f;

	if (local)
		strftime (stamp, sizeof (stamp), "%Y%m%d-%H%M%S", local);
	else
		q_strlcpy (stamp, "unknown", sizeof (stamp));
	q_snprintf (name, sizeof (name), "benchmark-frames-%s-%u.csv", stamp, ++rt_bench_capture_id);
	q_snprintf (path, sizeof (path), "%s/%s", com_gamedir, name);
	f = fopen (path, "w");
	if (!f)
	{
		Con_Printf ("rt_bench: could not write frame samples to %s\n", path);
		return;
	}

	fprintf (f, "# rt_bench_frames demo=%s frames=%d samples=%d dropped=%d\n", demo ? demo : "?",
	         rt_bench_frames, rt_bench_frame_sample_count, rt_bench_frames - rt_bench_frame_sample_count);
	fputs ("frame,time_ms,interval_ms,host_interval_ms,client_time,key_game,paused,signon,gpu_valid,gpu.frame_ms", f);
	for (int i = 0; i < RT_PROF_COUNT; ++i)
		RT_Bench_Column (f, "cpu.", RT_ProfSlotName (i));
	for (int i = 0; i < QR_CPU_PASS_COUNT; ++i)
		RT_Bench_Column (f, "cpu.draw.", qrGetCpuPassName (i));
	for (int i = 0; i < QR_GPU_PASS_COUNT; ++i)
		RT_Bench_Column (f, "gpu.", qrGetGpuPassName (i));
	fputs (",gpu.sub.compose_temporal_ms,gpu.sub.compose_atrous_ms,gpu.sub.compose_overlay_ms,"
	       "gpu.sub.compose_optical_ms,gpu.sub.post_finish_ms,gpu.sub.post_copy_ms", f);
	fputs (",calls_geometry,calls_raster,calls_lights,ui_only\n", f);

	for (int i = 0; i < rt_bench_frame_sample_count; ++i)
		RT_Bench_WriteFrameRow (f, &rt_bench_frame_samples[i], i);
	fclose (f);
	fprintf (log, "frame_samples file=%s samples=%d dropped=%d\n", name,
	         rt_bench_frame_sample_count, rt_bench_frames - rt_bench_frame_sample_count);
}

static void RT_Bench_ReportLightShaftSettings (FILE *f)
{
	RT_Bench_Setting (f, "rt_light_shafts");
	RT_Bench_Setting (f, "rt_light_shafts_intensity");
	RT_Bench_Setting (f, "rt_light_shafts_resolution");
	RT_Bench_Setting (f, "rt_light_shafts_density");
	RT_Bench_Setting (f, "rt_light_shafts_albedo");
	RT_Bench_Setting (f, "rt_light_shafts_local_fog");
	RT_Bench_Setting (f, "rt_light_shafts_emissive_r");
	RT_Bench_Setting (f, "rt_light_shafts_emissive_g");
	RT_Bench_Setting (f, "rt_light_shafts_emissive_b");
	RT_Bench_Setting (f, "rt_light_shafts_temporal");
	RT_Bench_Setting (f, "rt_light_shafts_sun");
	RT_Bench_Setting (f, "rt_light_shafts_debug");
	RT_Bench_Setting (f, "rt_light_shafts_rays");
}

static void RT_Bench_ReportIdTech8Settings (FILE *f)
{
	RT_Bench_Setting (f, "rt_light_grid");
	RT_Bench_Setting (f, "rt_light_volume");
	RT_Bench_Setting (f, "rt_light_volume_weight");
	RT_Bench_Setting (f, "rt_light_volume_rays");
	RT_Bench_Setting (f, "rt_radiance_cache");
	RT_Bench_Setting (f, "rt_radiance_cache_age");
	RT_Bench_Setting (f, "rt_radiance_cache_split");
	RT_Bench_Setting (f, "rt_radiance_cache_cell");
	RT_Bench_Setting (f, "rt_radiance_cache_lod");
	RT_Bench_Setting (f, "rt_restir_gi");
	RT_Bench_Setting (f, "rt_final_gather");
	RT_Bench_Setting (f, "rt_final_gather_quality");
	RT_Bench_Setting (f, "rt_ssdo");
	RT_Bench_Setting (f, "rt_ssdo_strength");
	RT_Bench_Setting (f, "rt_ssdo_radius");
	RT_Bench_Setting (f, "rt_async_compute");
	RT_Bench_Setting (f, "rt_transparency_froxel");
	RT_Bench_Setting (f, "rt_transparency_froxel_quality");
	RT_Bench_Setting (f, "rt_transparency_froxel_blend");
}

static void RT_Bench_ReportAccelStats (FILE *f)
{
	if (rt_bench_dyn_blas_samples == 0)
		return;

	char buf[512];
	q_snprintf (buf, sizeof (buf),
	            "as.dynamic builds_avg=%.2f recreations_avg=%.2f create_avg_ms=%.3f samples=%u\n"
	            "as.static world_rebuilds=%llu movable_rebuilds=%llu movable_refits=%llu "
	            "tlas_recreations=%llu instanced_meshes=%u instanced_instances_avg=%.2f\n",
	            (double)rt_bench_dyn_blas_builds / rt_bench_dyn_blas_samples,
	            (double)rt_bench_dyn_blas_recreations / rt_bench_dyn_blas_samples,
	            rt_bench_dyn_blas_create_ms / rt_bench_dyn_blas_samples,
	            rt_bench_dyn_blas_samples,
	            (unsigned long long)rt_bench_static_world_rebuilds,
	            (unsigned long long)rt_bench_static_movable_rebuilds,
	            (unsigned long long)rt_bench_static_movable_refits,
	            (unsigned long long)rt_bench_tlas_recreations,
	            rt_bench_instanced_mesh_max,
	            (double)rt_bench_instanced_instance_sum / rt_bench_dyn_blas_samples);
	fputs (buf, f);
}

static void RT_Bench_ReportHostDetailAndCritpath (FILE *f)
{
	char line[512];

	if (rt_bench_host_detail_frames > 0)
	{
		const double hd = (double)rt_bench_host_detail_frames;
		q_snprintf (
			line, sizeof (line),
			"host.detail end_sync_ms=%.3f input_cmd_ms=%.3f sv_frame_ms=%.3f cl_relink_ms=%.3f "
			"scr_update_ms=%.3f post_particles_ms=%.3f audio_ms=%.3f frames=%d\n",
			rt_bench_host_detail_sum[RT_HOST_DETAIL_END_SYNC] / hd,
			rt_bench_host_detail_sum[RT_HOST_DETAIL_INPUT_CMD] / hd,
			rt_bench_host_detail_sum[RT_HOST_DETAIL_SV_FRAME] / hd,
			rt_bench_host_detail_sum[RT_HOST_DETAIL_CL_RELINK] / hd,
			rt_bench_host_detail_sum[RT_HOST_DETAIL_SCR_UPDATE] / hd,
			rt_bench_host_detail_sum[RT_HOST_DETAIL_POST_PARTICLES] / hd,
			rt_bench_host_detail_sum[RT_HOST_DETAIL_AUDIO] / hd,
			rt_bench_host_detail_frames);
		fputs (line, f);
	}

	if (rt_bench_critpath_frames > 0)
	{
		static const char *const cp_names[RT_CRITPATH_BRANCH_COUNT] = {
			"sky", "ents_c0", "ents_c1", "ents_c2", "ents_c3", "ents_c4", "ents_c5", "alpha", "particles"
		};
		const double cpf = (double)rt_bench_critpath_frames;
		q_snprintf (line, sizeof (line),
		            "cpu.critpath wave_avg_ms=%.3f wave_max_ms=%.3f gui_after_vm=%u frames=%u",
		            rt_bench_critpath_wave_sum_ms / cpf, rt_bench_critpath_wave_max_ms,
		            rt_bench_critpath_gui_after_vm, rt_bench_critpath_frames);
		fputs (line, f);
		for (int i = 0; i < RT_CRITPATH_BRANCH_COUNT; ++i)
		{
			q_snprintf (line, sizeof (line), " %s=%u", cp_names[i], rt_bench_critpath_wins[i]);
			fputs (line, f);
		}
		fputc ('\n', f);
	}
}

static void RT_Bench_ReportGpuSubpasses (FILE *f)
{
	char line[512];

	if (rt_bench_idtech8_samples > 0)
	{
		const double s = (double)rt_bench_idtech8_samples;
		q_snprintf (
			line, sizeof (line),
			"gpu.idtech8 samples=%u async_frames=%u light_grid_ms=%.3f lv_trace_ms=%.3f lv_shade_ms=%.3f "
			"lv_integ_ms=%.3f wrc_warmup_ms=%.3f fg_trace_ms=%.3f gi_denoise_ms=%.3f gi_upscale_ms=%.3f "
			"spec_hiz_ms=%.3f spec_trace_ms=%.3f spec_upscale_ms=%.3f ssdo_trace_ms=%.3f ssdo_denoise_ms=%.3f "
			"froxels_ms=%.3f\n",
			rt_bench_idtech8_samples, rt_bench_idtech8_async_frames,
			rt_bench_idtech8_sum[0] / s, rt_bench_idtech8_sum[1] / s,
			rt_bench_idtech8_sum[2] / s, rt_bench_idtech8_sum[3] / s,
			rt_bench_idtech8_sum[4] / s, rt_bench_idtech8_sum[5] / s,
			rt_bench_idtech8_sum[6] / s, rt_bench_idtech8_sum[7] / s,
			rt_bench_idtech8_sum[8] / s, rt_bench_idtech8_sum[9] / s,
			rt_bench_idtech8_sum[10] / s, rt_bench_idtech8_sum[11] / s,
			rt_bench_idtech8_sum[12] / s, rt_bench_idtech8_sum[13] / s);
		fputs (line, f);
	}

	if (rt_bench_compose_post_samples > 0)
	{
		const double s = (double)rt_bench_compose_post_samples;
		q_snprintf (
			line, sizeof (line),
			"gpu.subpass samples=%u compose_temporal_ms=%.3f compose_atrous_ms=%.3f "
			"compose_overlay_ms=%.3f compose_optical_ms=%.3f "
			"post_finish_ms=%.3f post_copy_ms=%.3f\n",
			rt_bench_compose_post_samples,
			rt_bench_compose_post_sum[0] / s, rt_bench_compose_post_sum[1] / s,
			rt_bench_compose_post_sum[2] / s, rt_bench_compose_post_sum[3] / s,
			rt_bench_compose_post_sum[4] / s, rt_bench_compose_post_sum[5] / s);
		fputs (line, f);
	}
}

static void RT_Bench_ReportChurn (FILE *f, int frames)
{
	char line[512];

	q_snprintf (
		line, sizeof (line),
		"churn.entities visedicts_avg=%.1f static_alias_avg=%.1f dyn_alias_avg=%.1f dyn_alias_verts_avg=%.1f "
		"dyn_alias_singlepose_avg=%.1f dyn_alias_rotate_avg=%.1f dyn_alias_md3_avg=%.1f brush_ents_avg=%.1f "
		"dyn_brush_batches_avg=%.1f dyn_brush_verts_avg=%.1f sprites_avg=%.1f\n",
		(double)rt_bench_churn_sum[RT_CHURN_VISEDICTS] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_STATIC_ALIAS] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_DYN_ALIAS_DRAWS] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_DYN_ALIAS_VERTS] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_DYN_ALIAS_SINGLEPOSE] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_DYN_ALIAS_ROTATE] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_DYN_ALIAS_MD3] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_BRUSH_ENTS] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_DYN_BRUSH_BATCHES] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_DYN_BRUSH_VERTS] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_SPRITE_ENTS] / frames);
	fputs (line, f);

	q_snprintf (
		line, sizeof (line),
		"churn.world sky_batches_avg=%.1f sky_verts_avg=%.1f water_batches_avg=%.1f water_verts_avg=%.1f "
		"anim_batches_avg=%.1f anim_verts_avg=%.1f\n",
		(double)rt_bench_churn_sum[RT_CHURN_SKY_BATCHES] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_SKY_VERTS] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_WATER_BATCHES] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_WATER_VERTS] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_ANIM_BATCHES] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_ANIM_VERTS] / frames);
	fputs (line, f);

	q_snprintf (
		line, sizeof (line),
		"churn.lights wmodel_total_avg=%.1f wmodel_anim_avg=%.1f wmodel_styled_avg=%.1f\n",
		(double)rt_bench_churn_sum[RT_CHURN_WLIGHTS_TOTAL] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_WLIGHTS_ANIM] / frames,
		(double)rt_bench_churn_sum[RT_CHURN_WLIGHTS_STYLED] / frames);
	fputs (line, f);
}

static void RT_Bench_ReportPhase1Details (FILE *f, int frames)
{
	RT_Bench_ReportHostDetailAndCritpath (f);
	RT_Bench_ReportGpuSubpasses (f);
	RT_Bench_ReportChurn (f, frames);
}

static void RT_Bench_CollectSlots (double slotSum[RT_PROF_COUNT], double slotMax[RT_PROF_COUNT])
{
	QrProfilerBench bench;

	qrProfilerBenchEnd ();
	qrProfilerGetBench (&bench);
	for (int i = 0; i < RT_PROF_COUNT; ++i)
	{
		const QrProfilerScope scope = rt_prof_scope_for_slot[i];
		slotSum[i] = (scope < QR_PROFILER_MAX_SCOPES) ? bench.sumMs[scope] : 0.0;
		slotMax[i] = (scope < QR_PROFILER_MAX_SCOPES) ? bench.maxMs[scope] : 0.0;
	}
}

qboolean RT_Bench_Report (const char *demo)
{
	RT_Prof_Lock ();
	char        path[MAX_OSPATH];
	char        stamp[32];
	time_t      now;
	struct tm  *local;
	FILE       *f;
	const int    frames = rt_bench_frames > 0 ? rt_bench_frames : 1;
	const double seconds = rt_bench_frames > 0 ? (Sys_DoubleTime () - rt_bench_start_time) : 0.0;

	if (!RT_ReportTakeRun (&rt_bench_active))
	{
		RT_Prof_Unlock ();
		return false;
	}

	/* A run that ended before a single frame was finished has nothing to report and no result
	   to show; it is not a measurement of zero frames. */
	if (rt_bench_frames == 0)
	{
		rt_bench_result.valid = false;
		RT_Prof_Unlock ();
		return false;
	}

	double slotSum[RT_PROF_COUNT];
	double slotMax[RT_PROF_COUNT];
	double hostSum[RT_HOST_SPEED_COUNT];
	const int interrupted = rt_bench_interrupted;

	memcpy (hostSum, rt_bench_host_sum, sizeof (hostSum));
	RT_Prof_Unlock ();

	RT_Bench_CollectSlots (slotSum, slotMax);

	const double frameAvg = slotSum[RT_PROF_FRAME] / frames;
	const double frameMin = rt_bench_frame_min > 0.0 ? rt_bench_frame_min : frameAvg;
	const double frameMax = slotMax[RT_PROF_FRAME];

	rt_bench_result.valid = true;
	q_strlcpy (rt_bench_result.demo, (demo && demo[0]) ? demo : "?", sizeof (rt_bench_result.demo));
	rt_bench_result.frames = rt_bench_frames;
	rt_bench_result.seconds = seconds;
	rt_bench_result.frameAvgMs = frameAvg;
	rt_bench_result.frameMinMs = frameMin;
	rt_bench_result.frameMaxMs = frameMax;
	rt_bench_result.fpsAvg = frameAvg > 0.0 ? 1000.0 / frameAvg : 0.0;
	rt_bench_result.fpsMin = frameMax > 0.0 ? 1000.0 / frameMax : 0.0;
	rt_bench_result.fpsMax = frameMin > 0.0 ? 1000.0 / frameMin : 0.0;

	q_snprintf (path, sizeof (path), "%s/%s", com_gamedir, RT_BENCH_FILE);

	now = time (NULL);
	local = localtime (&now);
	if (local)
		strftime (stamp, sizeof (stamp), "%Y-%m-%d %H:%M:%S", local);
	else
		stamp[0] = 0;

	f = fopen (path, "a");

	if (!f)
	{
		Con_Printf ("rt_bench: could not write %s\n", path);
		return true; // the result itself is there, only the log file is not
	}

	fprintf (f, "# rt_bench %s demo=%s frames=%d seconds=%.2f fps=%.1f interrupted=%d\n", stamp,
	         (demo && demo[0]) ? demo : "?", frames, seconds,
	         seconds > 0.0 ? frames / seconds : 0.0, interrupted ? 1 : 0);

	for (int i = 0; i < RT_PROF_COUNT; i++)
		fprintf (f, "cpu.slot    %-17s avg_ms=%.2f max_ms=%.2f\n", RT_ProfSlotName (i),
		         slotSum[i] / frames, slotMax[i]);

	fprintf (f, "cpu.main    %-17s avg_ms=%.2f\n", "frame minus wait",
	         (slotSum[RT_PROF_FRAME] - slotSum[RT_PROF_WAIT]) / frames);

	if (rt_upload_trace_on && rt_upload_lock_frames > 0)
	{
		const double uploadFrames = (double)rt_upload_lock_frames;

		fprintf (f, "upload.lock frames=%u\n", rt_upload_lock_frames);

		for (uint32_t i = 0; i < QR_UPLOAD_LANE_COUNT; ++i)
		{
			const QrUploadLockLaneStats *lane = &rt_upload_lock_acc.lanes[i];

			if (lane->calls == 0)
				continue;

			fprintf (f, "upload.lane %-12s calls=%llu wait_avg_ms=%.3f wait_max_ms=%.3f hold_avg_ms=%.3f hold_max_ms=%.3f\n",
			         rt_upload_lane_names[i], (unsigned long long)lane->calls,
			         (double)lane->waitSumNs / uploadFrames / 1e6, (double)lane->waitMaxNs / 1e6,
			         (double)lane->holdSumNs / uploadFrames / 1e6, (double)lane->holdMaxNs / 1e6);
		}

		fprintf (f, "upload.alias enhanced_draws=%u surf_calls=%llu pose_draws=%u pose_static=%u pose_repeat=%u\n",
		         Atomic_LoadUInt32 (&rs_alias_enhanced_draws),
		         (unsigned long long)rt_upload_lock_acc.lanes[QR_UPLOAD_LANE_ALIAS_SURF].calls,
		         Atomic_LoadUInt32 (&rs_alias_pose_draws),
		         Atomic_LoadUInt32 (&rs_alias_pose_static),
		         Atomic_LoadUInt32 (&rs_alias_pose_repeat));

		if (rt_upload_lock_acc.boundsScanCalls > 0)
			fprintf (f, "upload.bounds calls=%llu verts=%llu avg_ms=%.3f per_call_us=%.2f\n",
			         (unsigned long long)rt_upload_lock_acc.boundsScanCalls,
			         (unsigned long long)rt_upload_lock_acc.boundsScanVerts,
			         (double)rt_upload_lock_acc.boundsScanSumNs / uploadFrames / 1e6,
			         (double)rt_upload_lock_acc.boundsScanSumNs / (double)rt_upload_lock_acc.boundsScanCalls / 1e3);
	}

	static const char *const hostPasses[RT_HOST_SPEED_COUNT] = {"tot", "server", "gfx", "snd"};
	const int                hostFrames = rt_bench_host_frames > 0 ? rt_bench_host_frames : 1;

	for (int i = 0; i < RT_HOST_SPEED_COUNT; i++)
	{
		char passLine[128];
		q_snprintf (passLine, sizeof (passLine), "host.pass   %-17s avg_ms=%.2f\n", hostPasses[i],
		            hostSum[i] / hostFrames);
		fputs (passLine, f);
	}

	RT_Bench_ReportPhase1Details (f, frames);

	fprintf (f, "brush.covered surfaces_avg=%.1f models_avg=%.1f emissive_avg_ms=%.3f\n",
	         (double)rt_bench_covered_surfaces_sum / frames,
	         (double)rt_bench_covered_models_sum / frames,
	         (double)rt_bench_covered_emissive_us_sum / frames / 1000.0);

	RT_Bench_ReportAccelStats (f);

	for (uint32_t i = 0; i < rt_bench_dyn_filter_count && rt_bench_dyn_blas_samples > 0; i++)
		fprintf (f, "as.filter filter=0x%08x builds_avg=%.2f recreates_avg=%.2f pfail_avg=%.2f sord_avg=%.2f sset_avg=%.2f scount_avg=%.2f sshape_avg=%.2f len_avg=%.1f len_min=%u len_max=%u len_first=%u len_last=%u env_avg=%.1f env_min=%u env_max=%u fdelta_avg=%+.2f fdelta_min=%d fdelta_max=%d len_samples=%u env_prims_avg=%.0f len_prims_avg=%.0f\n",
		         rt_bench_dyn_filter_id[i],
		         (double)rt_bench_dyn_filter_builds[i] / rt_bench_dyn_blas_samples,
		         (double)rt_bench_dyn_filter_recreates[i] / rt_bench_dyn_blas_samples,
		         (double)rt_bench_dyn_filter_pfail[i] / rt_bench_dyn_blas_samples,
		         (double)rt_bench_dyn_filter_sord[i] / rt_bench_dyn_blas_samples,
		         (double)rt_bench_dyn_filter_sset[i] / rt_bench_dyn_blas_samples,
		         (double)rt_bench_dyn_filter_scount[i] / rt_bench_dyn_blas_samples,
		         (double)rt_bench_dyn_filter_sshape[i] / rt_bench_dyn_blas_samples,
		         rt_bench_dyn_filter_len_samples[i] > 0
		             ? (double)rt_bench_dyn_filter_len_sum[i] / rt_bench_dyn_filter_len_samples[i]
		             : 0.0,
		         rt_bench_dyn_filter_len_min[i],
		         rt_bench_dyn_filter_len_max[i],
		         rt_bench_dyn_filter_len_first[i],
		         rt_bench_dyn_filter_len_last[i],
		         rt_bench_dyn_filter_len_samples[i] > 0
		             ? (double)rt_bench_dyn_filter_env_sum[i] / rt_bench_dyn_filter_len_samples[i]
		             : 0.0,
		         rt_bench_dyn_filter_env_min[i],
		         rt_bench_dyn_filter_env_max[i],
		         rt_bench_dyn_filter_pfail[i] > 0
		             ? (double)rt_bench_dyn_filter_fdelta_sum[i] / (double)rt_bench_dyn_filter_pfail[i]
		             : 0.0,
		         rt_bench_dyn_filter_fdelta_min[i],
		         rt_bench_dyn_filter_fdelta_max[i],
		         rt_bench_dyn_filter_len_samples[i],
		         rt_bench_dyn_filter_len_samples[i] > 0
		             ? (double)rt_bench_dyn_filter_eprims_sum[i] / rt_bench_dyn_filter_len_samples[i]
		             : 0.0,
		         rt_bench_dyn_filter_len_samples[i] > 0
		             ? (double)rt_bench_dyn_filter_lprims_sum[i] / rt_bench_dyn_filter_len_samples[i]
		             : 0.0);

	fprintf (f, "settings");
	RT_Bench_Setting (f, "host_maxfps");
	RT_Bench_Setting (f, "host_timescale");
	RT_Bench_Setting (f, "fov");
	RT_Bench_Setting (f, "vid_maxframelatency");
	RT_Bench_Setting (f, "r_drawviewmodel");
	RT_Bench_Setting (f, "r_enhancedmodels");
	RT_Bench_Setting (f, "r_simd");
	RT_Bench_Setting (f, "r_parallelmark");
	RT_Bench_Setting (f, "r_lerpmodels");
	RT_Bench_Setting (f, "r_smoke");
	RT_Bench_Setting (f, "rt_enable_pvs");
	RT_Bench_Setting (f, "sv_novis");
	RT_Bench_Setting (f, "rt_truelight");
	RT_Bench_Setting (f, "rt_world_batch_merge");
	RT_Bench_Setting (f, "rt_brush_persistent");
	RT_Bench_Setting (f, "rt_alias_persistent");
	RT_Bench_Setting (f, "rt_alias_instancing");
	RT_Bench_Setting (f, "rt_dyn_blas_sorted");
	RT_Bench_Setting (f, "rt_dyn_blas_update");
	RT_Bench_Setting (f, "rt_movable_blas_refit");
	RT_Bench_Setting (f, "rt_dyn_blas_headroom");
	RT_Bench_Setting (f, "rt_upload_trace");
	RT_Bench_Setting (f, "rt_wmodel_lights_batch");
	RT_Bench_Setting (f, "rt_light_reach_static");
	RT_Bench_Setting (f, "rt_light_reach_dynamic");
	RT_Bench_Setting (f, "rt_light_styles");
	RT_Bench_Setting (f, "r_particles");
	RT_Bench_Setting (f, "r_fteparticles");
	RT_Bench_Setting (f, "rt_model_lights");
	RT_Bench_Setting (f, "rt_level_lights");
	RT_Bench_Setting (f, "rt_level_light_maxpolys");
	RT_Bench_Setting (f, "rt_dtal_model_maxpolys");
	RT_Bench_Setting (f, "rt_dtal_model_budget");
	RT_Bench_Setting (f, "rt_dtal_model_minarea");
	RT_Bench_Setting (f, "rt_dtal_minarea");
	RT_Bench_Setting (f, "rt_dtal_proxy");
	RT_Bench_Setting (f, "rt_dtal_proxy_minarea");
	RT_Bench_Setting (f, "rt_dtal_proxy_model_minarea");
	RT_Bench_Setting (f, "rt_dtal_maxpolys");
	RT_Bench_Setting (f, "rt_dtal_clearance");
	RT_Bench_Setting (f, "rt_dtal_groups");
	RT_Bench_Setting (f, "rt_dtal_spacing");
	RT_Bench_Setting (f, "rt_dtal_maxgroups");
	RT_Bench_Setting (f, "rt_dtal_lod");
	RT_Bench_Setting (f, "rt_dtal_lod_start");
	RT_Bench_Setting (f, "rt_dtal_lod_screen");
	RT_Bench_Setting (f, "rt_shadowrays");
	RT_Bench_Setting (f, "rt_sky_godrays");
	RT_Bench_Setting (f, "rt_sky_godrays_intensity");
	RT_Bench_Setting (f, "rt_sky_godrays_quality");
	RT_Bench_Setting (f, "rt_sky_godrays_sky_threshold");
	RT_Bench_ReportLightShaftSettings (f);
	RT_Bench_Setting (f, "rt_physical_sky");
	RT_Bench_Setting (f, "rt_physical_sun");
	RT_Bench_Setting (f, "rt_sky_sun_size");
	RT_Bench_Setting (f, "rt_sky_nee");
	RT_Bench_Setting (f, "rt_sky_clouds");
	RT_Bench_Setting (f, "rt_sky_clouds_coverage");
	RT_Bench_Setting (f, "rt_sky_clouds_density");
	RT_Bench_Setting (f, "rt_sky_clouds_speed");
	RT_Bench_Setting (f, "rt_sky_clouds_quality");
	RT_Bench_Setting (f, "rt_sky_clouds_height");
	RT_Bench_Setting (f, "rt_sky_clouds_thickness");
	RT_Bench_Setting (f, "rt_denoiser");
	RT_Bench_Setting (f, "rt_reflrefr_depth");
	RT_Bench_Setting (f, "rt_glass_shadows");
	RT_Bench_Setting (f, "rt_glass_denoise");
	RT_Bench_Setting (f, "rt_glass_particles");
	RT_Bench_Setting (f, "rt_particle_proxy_gate");
	RT_Bench_Setting (f, "rt_bloom");
	RT_Bench_Setting (f, "rt_bloom_quality");
	RT_Bench_Setting (f, "rt_local_exposure");
	RT_Bench_Setting (f, "rt_gi_level");
	RT_Bench_Setting (f, "rt_nee_samples");
	RT_Bench_Setting (f, "rt_restir");
	RT_Bench_Setting (f, "rt_restir_candidates");
	RT_Bench_ReportIdTech8Settings (f);
	RT_Bench_Setting (f, "rt_renderscale");
	RT_Bench_Setting (f, "rt_upscale_fsr31");
	RT_Bench_Setting (f, "rt_upscale_fsr4");
	RT_Bench_Setting (f, "rt_framegen");
	RT_Bench_Setting (f, "rt_framegen_async");
	RT_Bench_Setting (f, "rt_upscale_dlss");
	RT_Bench_Setting (f, "rt_stats_panels");
	RT_Bench_Setting (f, "r_particles");
	RT_Bench_Setting (f, "r_particle_lighting");
	RT_Bench_Setting (f, "r_fteparticles");
	RT_Bench_Setting (f, "r_smoke");
	RT_Bench_Setting (f, "rt_particle_resolve_cache");
	RT_Bench_Setting (f, "r_particles_points");
	RT_Bench_Setting (f, "r_part_emit_distance");
	RT_Bench_Setting (f, "rt_particle_volume");
	RT_Bench_Setting (f, "rt_particle_volume_check");
	fprintf (f, " vid=%dx%d@%d vsync=%d version=%s\n", vid.width, vid.height, vid_display_refresh,
	         (int)vid_vsync.value, ENGINE_VER_STRING);

	RT_Bench_WriteFrames (f, demo);
	fclose (f);

	Con_Printf ("rt_bench: %d frames, %.2f s, %.1f fps -> %s\n", rt_bench_frames, seconds,
	            seconds > 0.0 ? frames / seconds : 0.0, path);

	for (int i = 0; i < RT_PROF_COUNT; i++)
		Con_Printf ("  %-17s avg %.2f ms, max %.2f ms\n", RT_ProfSlotName (i),
		            slotSum[i] / frames, slotMax[i]);

	for (int i = 0; i < RT_HOST_SPEED_COUNT; i++)
		Con_Printf ("  host %-12s avg %.2f ms\n", hostPasses[i], hostSum[i] / hostFrames);

	return true;
}


qboolean RT_StatsEnabled (void)
{
	return CVAR_TO_UINT32 (rt_stats_panels) != 0;
}

int RT_StatsActiveTab (void)
{
	const int tab = (int)CVAR_TO_FLOAT (rt_stats_tab);
	return CLAMP (0, tab, RT_STATS_TAB_COUNT - 1);
}

/*
================
RT_StatsPanel

One bit per panel number, so the readouts share a single switch and a single
line in the config file. The unified overlay enables all data panels at once.
================
*/
qboolean RT_StatsPanel (int panel)
{
	if (panel < RT_STATS_RAYS || panel > RT_STATS_WORLD)
		return false;

	return (CVAR_TO_UINT32 (rt_stats_panels) & (1u << (panel - 1))) != 0;
}

/*
================
RT_StatsPanelsFixup -- keeps the panels cvar unified (0 = off, 15 = all panels on)
================
*/
static void RT_StatsPanelsFixup (cvar_t *var)
{
	const float target = (var->value > 0.0f) ? 15.0f : 0.0f;

	if (var->value != target)
		Cvar_SetValueQuick (var, target);

	RT_StatsGuiReset ();
}

/*
================
RT_ProfSlotName

Labels of the profile slots, shared by the on-screen panel and the dump so both
spell the same measurement the same way.
================
*/
const char *RT_ProfSlotName (int slot)
{
	static const struct
	{
		int         slot;
		const char *name;
	} names[] = {
		{ RT_PROF_SETUP, "setup" },
		{ RT_PROF_BEGIN, "begin" },
		{ RT_PROF_MARK, "mark" },
		{ RT_PROF_EFRAGS, "efrags" },
		{ RT_PROF_CULL, "cull" },
		{ RT_PROF_CHAIN, "chain" },
		{ RT_PROF_WORLD, "world" },
		{ RT_PROF_SKY, "sky" },
		{ RT_PROF_ENTS, "ents" },
		{ RT_PROF_ENTS_ALIAS, "ents alias" },
		{ RT_PROF_ENTS_BRUSH, "ents brush" },
		{ RT_PROF_ENTS_SPRITE, "ents sprite" },
		{ RT_PROF_ENTS_CHUNK_0, "ents c0" },
		{ RT_PROF_ENTS_CHUNK_1, "ents c1" },
		{ RT_PROF_ENTS_CHUNK_2, "ents c2" },
		{ RT_PROF_ENTS_CHUNK_3, "ents c3" },
		{ RT_PROF_ENTS_CHUNK_4, "ents c4" },
		{ RT_PROF_ENTS_CHUNK_5, "ents c5" },
		{ RT_PROF_ALPHA, "alpha" },
		{ RT_PROF_PARTICLES, "particles" },
		{ RT_PROF_VIEWMODEL, "viewmodel" },
		{ RT_PROF_VIEWMODEL_DRAW, "vm draw" },
		{ RT_PROF_ELIGHTS, "elights" },
		{ RT_PROF_WMODEL_LIGHTS, "wmodel lights" },
		{ RT_PROF_TELEPORTS, "teleports" },
		{ RT_PROF_DRAWFRAME, "qrDrawFrame" },
		{ RT_PROF_WAIT, "wait" },
		{ RT_PROF_FRAME, "frame" },
		{ RT_PROF_BRUSH_CHAIN, "brush chain" },
		{ RT_PROF_BRUSH_LIGHTS, "brush lights" },
		{ RT_PROF_BRUSH_PACK, "brush pack" },
		{ RT_PROF_BRUSH_UPLOAD, "brush upload" },
		{ RT_PROF_ALIAS_POSE, "alias pose" },
		{ RT_PROF_ALIAS_LIGHTS, "alias lights" },
		{ RT_PROF_ALIAS_UPLOAD, "alias upload" },
		{ RT_PROF_BRUSH_MATRIX, "brush matrix" },
		{ RT_PROF_BRUSH_STYLES, "brush styles" },
		{ RT_PROF_BRUSH_CLUSTER, "brush cluster" },
		{ RT_PROF_PARTICLES_SIM, "particles sim" },
		{ RT_PROF_PARTICLES_RESOLVE, "particles resolve" },
		{ RT_PROF_PARTICLES_FILL, "particles fill" },
		{ RT_PROF_PARTICLES_UPLOAD, "particles upload" },
		{ RT_PROF_FTE_CONVERT, "fte convert" },
		{ RT_PROF_GUI, "gui" },
		{ RT_PROF_LIGHT_FLUSH, "light flush" },
		{ RT_PROF_GRID_REACH, "grid reach" },
	};

	int i;

	for (i = 0; i < (int)countof (names); i++)
		if (names[i].slot == slot)
			return names[i].name;

	return "?";
}

/*
================
RT_StatsCapture

Reads both sources of the readout in one go, so that the panel and the dump
report the same frame instead of being a pass apart.
================
*/
void RT_StatsCapture (rt_stats_snapshot_t *snap)
{
	QrProfilerSnapshot qsnap;

	memset (snap, 0, sizeof (*snap));
	snap->panels = CVAR_TO_UINT32 (rt_stats_panels);

	if (vulkan_globals.instance != NULL)
	{
		qrProfilerCaptureSnapshot (vulkan_globals.instance, &qsnap);
		snap->haveGpu = (qsnap.haveRenderer != QR_FALSE);
		snap->gpu = qsnap.renderer;
		snap->haveIdTech8Timings = (qsnap.haveIdTech8 != QR_FALSE);
		snap->idTech8Timings = qsnap.idTech8;
		snap->haveComposePostTimings = (qsnap.haveComposePost != QR_FALSE);
		snap->composePostTimings = qsnap.composePost;
	}

	if (rt_prof_report.valid)
	{
		snap->profile = rt_prof_report;
		snap->haveProfile = true;
	}

	if (cl.worldmodel != NULL)
	{
		RT_WorldMapStats (&snap->world);
		snap->haveWorld = true;
	}
}


/*
================
rt_light_volume_local_add / _clear / _list

The GPU irradiance volumes support eight hand-placed local 10^3 volumes on top of the six
cascades. Positions and bounds stay in Quake units; qr_spatial_adapter converts to meters.
================
*/
static void RT_LightVolumeLocalAdd_f (void)
{
	const int argc = Cmd_Argc ();
	float     origin[3] = { r_origin[0], r_origin[1], r_origin[2] };
	int       slot = RT_LIGHT_VOLUME_LOCAL_ERR_BOUNDS;

	if (argc >= 7)
	{
		float half_extents[3];
		origin[0] = (float)atof (Cmd_Argv (1));
		origin[1] = (float)atof (Cmd_Argv (2));
		origin[2] = (float)atof (Cmd_Argv (3));
		half_extents[0] = (float)atof (Cmd_Argv (4));
		half_extents[1] = (float)atof (Cmd_Argv (5));
		half_extents[2] = (float)atof (Cmd_Argv (6));
		slot = RT_LightVolumeLocalAddBox (origin, half_extents);
	}
	else if (argc == 5)
	{
		origin[0] = (float)atof (Cmd_Argv (1));
		origin[1] = (float)atof (Cmd_Argv (2));
		origin[2] = (float)atof (Cmd_Argv (3));
		slot = RT_LightVolumeLocalAdd (origin, (float)atof (Cmd_Argv (4)));
	}
	else if (argc == 4)
	{
		const float half_extents[3] = {
			(float)atof (Cmd_Argv (1)),
			(float)atof (Cmd_Argv (2)),
			(float)atof (Cmd_Argv (3)),
		};
		slot = RT_LightVolumeLocalAddBox (origin, half_extents);
	}
	else
	{
		const float bounds = (argc > 1) ? (float)atof (Cmd_Argv (1)) : 512.0f;
		slot = RT_LightVolumeLocalAdd (origin, bounds);
	}

	if (slot == RT_LIGHT_VOLUME_LOCAL_ERR_BOUNDS)
	{
		Con_Printf ("rt_light_volume_local_add: bounds / half-extents must be greater than 0\n");
		return;
	}
	if (slot == RT_LIGHT_VOLUME_LOCAL_ERR_FULL)
	{
		Con_Printf ("rt_light_volume_local_add: all %d slots are used; clear first\n",
		            QR_LIGHT_VOLUME_MAX_LOCAL);
		return;
	}
	if (slot < 0)
	{
		Con_Printf ("rt_light_volume_local_add: invalid origin\n");
		return;
	}

	const rt_light_volume_local_t *volume = RT_LightVolumeLocalGet (slot);
	Con_Printf ("rt_light_volume_local: slot %d at %.1f %.1f %.1f, half_extents %.1f %.1f %.1f\n",
	            slot,
	            volume->origin[0], volume->origin[1], volume->origin[2],
	            volume->half_extents[0], volume->half_extents[1], volume->half_extents[2]);
}

static void RT_LightVolumeLocalClear_f (void)
{
	RT_LightVolumeLocalReset ();
	Con_Printf ("rt_light_volume_local: cleared\n");
}

static void RT_LightVolumeLocalList_f (void)
{
	const int count = RT_LightVolumeLocalCount ();
	if (count == 0)
	{
		Con_Printf ("rt_light_volume_local: no volumes\n");
		return;
	}

	for (int i = 0; i < count; i++)
	{
		const rt_light_volume_local_t *volume = RT_LightVolumeLocalGet (i);
		Con_Printf ("  %d: %.1f %.1f %.1f half_extents %.1f %.1f %.1f (bounds %.1f)\n", i,
		            volume->origin[0], volume->origin[1], volume->origin[2],
		            volume->half_extents[0], volume->half_extents[1], volume->half_extents[2],
		            volume->bounds);
	}
}

/*
================
RT_StatsPrintPanels -- state line printed by rt_stats after a change or a query
================
*/
static void RT_StatsPrintPanels (const char *prefix)
{
	const int tab = RT_StatsActiveTab ();

	Con_Printf ("%s %s (tab %d/%d: %s; Ctrl+Shift+Left/Right or 1..%d while open)\n",
	            prefix, RT_StatsEnabled () ? "on" : "off", tab + 1, (int)RT_STATS_TAB_COUNT,
	            RT_StatsTabName (tab), (int)RT_STATS_TAB_COUNT);
}

/*
================
RT_Stats_f -- unified stats overlay toggle & tab selector

"rt_stats" without arguments toggles the overlay. Numeric arguments (1..4) and
"on" keep existing scripts working by enabling the full profiler overlay; "0"
and "off" hide it. "next", "prev" and "tab 1..6" switch the active view tab.
================
*/
static qboolean RT_StatsApplyStepOrTabArg (const char *arg)
{
	const int argc = Cmd_Argc ();
	if (argc == 2 && q_strcasecmp (arg, "next") == 0)
		Cvar_SetValueQuick (&rt_stats_tab, (float)((RT_StatsActiveTab () + 1) % RT_STATS_TAB_COUNT));
	else if (argc == 2 && q_strcasecmp (arg, "prev") == 0)
		Cvar_SetValueQuick (&rt_stats_tab, (float)((RT_StatsActiveTab () + RT_STATS_TAB_COUNT - 1) % RT_STATS_TAB_COUNT));
	else if (argc == 3 && q_strcasecmp (arg, "tab") == 0)
		Cvar_SetValueQuick (&rt_stats_tab, (float)(CLAMP (1, atoi (Cmd_Argv (2)), RT_STATS_TAB_COUNT) - 1));
	else
		return false;

	if (!RT_StatsEnabled ())
		Cvar_SetValueQuick (&rt_stats_panels, 15.0f);
	RT_StatsPrintPanels ("rt_stats is");
	return true;
}

static void RT_Stats_f (void)
{
	if (Cmd_Argc () < 2)
	{
		Cvar_SetValueQuick (&rt_stats_panels, RT_StatsEnabled () ? 0.0f : 15.0f);
		RT_StatsPrintPanels ("rt_stats is");
		return;
	}

	const char *arg = Cmd_Argv (1);
	if (Cmd_Argc () == 2 && (q_strcasecmp (arg, "0") == 0 || q_strcasecmp (arg, "off") == 0))
	{
		Cvar_SetValueQuick (&rt_stats_panels, 0.0f);
		RT_StatsPrintPanels ("rt_stats is");
		return;
	}

	static const char *const on_aliases[] = {"1", "2", "3", "4", "on"};
	if (Cmd_Argc () == 2)
	{
		for (size_t i = 0; i < countof (on_aliases); i++)
		{
			if (q_strcasecmp (arg, on_aliases[i]) == 0)
			{
				Cvar_SetValueQuick (&rt_stats_panels, 15.0f);
				RT_StatsPrintPanels ("rt_stats is");
				return;
			}
		}
	}

	if (RT_StatsApplyStepOrTabArg (arg))
		return;

	Con_Printf ("rt_stats: usage: rt_stats [on|off|1..4|next|prev|tab 1..%d] (Ctrl+Shift+Left/Right or 1..%d while open)\n",
	            (int)RT_STATS_TAB_COUNT, (int)RT_STATS_TAB_COUNT);
}

static void RT_TestWaterDrops_f (void)
{
	const qboolean is_slime = (Cmd_Argc () >= 2 && q_strcasecmp (Cmd_Argv (1), "slime") == 0);
	Cvar_SetValueQuick (is_slime ? &rt_aciddrops : &rt_waterdrops, 1.0f);
	RT_TriggerWaterDrops (is_slime);
}

static void RT_TestBloodDrops_f (void)
{
	const int count = (Cmd_Argc () >= 2) ? CLAMP (1, atoi (Cmd_Argv (1)), QR_MAX_SCREEN_LIQUID_DROPS) : 1;
	Cvar_SetValueQuick (&rt_blooddrops, 1.0f);
	RT_SplashBloodDrops (count, count == 1 ? 0.65f : 1.0f);
}

static void RT_TestAcidDrops_f (void)
{
	Cvar_SetValueQuick (&rt_aciddrops, 1.0f);
	if (Cmd_Argc () >= 2 && q_strcasecmp (Cmd_Argv (1), "emerge") == 0)
	{
		RT_TriggerWaterDrops (true);
		return;
	}
	const qboolean explicit_hit = (Cmd_Argc () >= 2 && q_strcasecmp (Cmd_Argv (1), "hit") == 0);
	const int      count = (Cmd_Argc () >= 2 && !explicit_hit)
	                           ? CLAMP (1, atoi (Cmd_Argv (1)), QR_MAX_SCREEN_LIQUID_DROPS)
	                           : 1;
	RT_SplashAcidDrops (count);
}

/*
================
rt_stats_dump

The panel on screen is meant to be read at a glance, which is exactly what makes
it hard to compare runs: the numbers change while you look at them. This writes
one frame of the same readout into qperfdump.log in the game directory, with one
"section name value" line per number so the files can be diffed.

The snapshot is taken on the calling thread, since it is a copy of two small
structs, and everything else -- formatting and the write itself -- happens on a
detached thread. A dump therefore cannot show up in the frame it measures.
================
*/
#define RT_STATS_DUMP_FILE "qperfdump.log"

typedef struct
{
	rt_stats_snapshot_t snap;
	char                path[MAX_OSPATH];
	char                stamp[32];
} rt_stats_dump_job_t;

static SDL_mutex         *rt_stats_dump_mutex;
static rt_stats_dump_job_t rt_stats_dump_job;
static qboolean           rt_stats_dump_busy;

static void RT_StatsDumpCacheRays (FILE *f, const rt_stats_snapshot_t *snap)
{
	static const char *const names[3] = {"cache hit", "cache miss", "cache active"};
	char                     line[96];

	for (int i = 0; i < 3; i++)
	{
		q_snprintf (line, sizeof (line), "%-11s %-17s %u\n", "gpu.rays", names[i],
		            snap->gpu.raysPerCategory[6 + i]);
		fputs (line, f);
	}
}

static void RT_StatsDumpGpuCounts (FILE *f, const rt_stats_snapshot_t *snap)
{
	static const char *const ray_names[5] = {"primary", "refl refr", "indirect", "shadow dir", "shadow ind"};
	const uint32_t           other_calls =
		snap->gpu.apiCalls - snap->gpu.apiCallsGeometry - snap->gpu.apiCallsRasterized - snap->gpu.apiCallsLights;
	const struct
	{
		const char *label;
		uint32_t    value;
	} calls[5] = {
		{"rg entry points", snap->gpu.apiCalls},
		{"geometry", snap->gpu.apiCallsGeometry},
		{"raster", snap->gpu.apiCallsRasterized},
		{"lights", snap->gpu.apiCallsLights},
		{"other", other_calls},
	};
	char line[96];

	q_snprintf (line, sizeof (line), "%-11s %-17s %u\n", "gpu.rays", "total", snap->gpu.raysTotal);
	fputs (line, f);
	for (int i = 0; i < 5; i++)
	{
		q_snprintf (line, sizeof (line), "%-11s %-17s %u\n", "gpu.rays", ray_names[i], snap->gpu.raysPerCategory[i]);
		fputs (line, f);
	}
	RT_StatsDumpCacheRays (f, snap);
	for (size_t i = 0; i < countof (calls); i++)
	{
		q_snprintf (line, sizeof (line), "%-11s %-17s %u\n", "gpu.calls", calls[i].label, calls[i].value);
		fputs (line, f);
	}
}

static void RT_StatsDumpIdTech8 (FILE *f, const rt_stats_snapshot_t *snap)
{
	if (!snap->haveIdTech8Timings)
		return;

	const QrIdTech8GpuTimings *t = &snap->idTech8Timings;
	char line[128];

	q_snprintf (line, sizeof (line), "%-11s %-17s %u\n", "gpu.idtech8", "async compute", t->asyncComputeActive);
	fputs (line, f);
	q_snprintf (line, sizeof (line), "%-11s %-17s %.2f\n", "gpu.idtech8", "fb vram mib",
	            (double)t->framebufferAllocatedBytes / (1024.0 * 1024.0));
	fputs (line, f);
	if (!t->valid)
		return;

	const struct
	{
		const char *label;
		float       ms;
	} entries[] = {
		{ "light grid", t->lightGridMs },
		{ "lv trace", t->lightVolumeTraceMs },
		{ "lv shade", t->lightVolumeShadeMs },
		{ "lv integrate", t->lightVolumeIntegrateMs },
		{ "wrc warmup", t->wrcWarmupMs },
		{ "final gather", t->finalGatherMs },
		{ "gi denoise", t->giDenoiseMs },
		{ "gi upscale", t->giUpscaleMs },
		{ "spec hiz", t->indSpecHiZMs },
		{ "spec trace", t->indSpecTraceMs },
		{ "spec upscale", t->indSpecUpscaleMs },
		{ "ssdo trace", t->ssdoTraceMs },
		{ "ssdo denoise", t->ssdoDenoiseMs },
		{ "froxels", t->froxelsMs },
		{ "direct restir", t->directRestirMs },
		{ "compose", t->streamlinedComposeMs },
	};
	for (size_t i = 0; i < countof (entries); i++)
	{
		q_snprintf (line, sizeof (line), "%-11s %-17s %.3f\n", "gpu.idtech8", entries[i].label, entries[i].ms);
		fputs (line, f);
	}

	if (snap->haveComposePostTimings && snap->composePostTimings.valid)
	{
		const QrComposePostGpuTimings *cp = &snap->composePostTimings;
		const struct
		{
			const char *label;
			float       ms;
		} cp_entries[] = {
			{ "compose temporal", cp->composeTemporalMs },
			{ "compose atrous", cp->composeAtrousMs },
			{ "compose overlay", cp->composeOverlayMs },
			{ "compose optical", cp->composeOpticalMs },
			{ "post finish", cp->postFinishMs },
			{ "post copy", cp->postCopyMs },
		};
		for (size_t i = 0; i < countof (cp_entries); i++)
		{
			q_snprintf (line, sizeof (line), "%-11s %-17s %.3f\n", "gpu.subpass", cp_entries[i].label, cp_entries[i].ms);
			fputs (line, f);
		}
	}
}

static void RT_StatsDumpWrite (FILE *f, const rt_stats_dump_job_t *job)
{
	const rt_stats_snapshot_t *snap = &job->snap;
	int i;

	fprintf (f, "# rt_stats_dump %s panels %u\n", job->stamp, snap->panels);

	if (snap->haveGpu)
	{
		fprintf (f, "%-11s %-17s %.2f\n", "gpu.frame", "ms", snap->gpu.gpuFrameMs);

		if (snap->gpu.gpuTimingValid)
			for (i = 0; i < QR_GPU_PASS_COUNT; i++)
				fprintf (f, "%-11s %-17s %.2f\n", "gpu.pass", qrGetGpuPassName (i), snap->gpu.gpuPassMs[i]);
		else
			fprintf (f, "%-11s %-17s %s\n", "gpu.pass", "timings", "unavailable, the GPU timer queries did not run");

		RT_StatsDumpIdTech8 (f, snap);
		RT_StatsDumpGpuCounts (f, snap);
	}
	else
	{
		fprintf (f, "%-11s %-17s %s\n", "gpu", "unavailable", "the backend returned no frame stats");
	}

	fputc ('\n', f);

	if (snap->haveWorld)
	{
		fprintf (f, "%-11s %-17s %d\n", "world", "clusters", snap->world.clusters);
		fprintf (f, "%-11s %-17s %d\n", "world", "sun tracing", snap->world.skyTracing);
		fprintf (f, "%-11s %-17s %d\n", "world", "sky holding", snap->world.skyHolding);
		fprintf (f, "%-11s %-17s %dx%dx%d\n", "world", "volume dims", snap->world.volumeDims[0],
			snap->world.volumeDims[1], snap->world.volumeDims[2]);
		fprintf (f, "%-11s %-17s %d\n", "world", "volume texels", snap->world.volumeTexels);
		fprintf (f, "%-11s %-17s %d\n", "world", "volume empty", snap->world.volumeEmpty);
	}
	else
	{
		fprintf (f, "%-11s %-17s %s\n", "world", "unavailable", "no map loaded");
	}

	fputc ('\n', f);

	if (snap->haveProfile)
	{
		fprintf (f, "%-11s %-17s %u\n", "cpu.window", "id", snap->profile.windowId);
		fprintf (f, "%-11s %-17s %u\n", "cpu.window", "frames", snap->profile.frames);
		fprintf (f, "%-11s %-17s %i\n", "cpu.window", "renderer samples", snap->profile.rendererSamples);
		fprintf (f, "%-11s %-17s %.2f\n", "cpu.frame", "ms", snap->profile.frameMs);
		fprintf (f, "%-11s %-17s %.2f\n", "cpu.main", "ms", snap->profile.frameMs - snap->profile.waitMs);
		fprintf (f, "%-11s %-17s %.2f\n", "cpu.wait", "ms", snap->profile.waitMs);
		fprintf (f, "%-11s %-17s %.1f\n", "fps", "-", snap->profile.fps);

		for (i = 0; i < RT_PROF_COUNT; i++)
			fprintf (f, "%-11s %-17s %.2f\n", "cpu.slot", RT_ProfSlotName (i), snap->profile.ms[i]);

		for (i = 0; i < RT_PROF_COUNT; i++)
			fprintf (f, "%-11s %-17s %.2f\n", "cpu.avg", RT_ProfSlotName (i), snap->profile.averageMs[i]);

		if (snap->profile.rendererSamples > 0)
			for (i = 0; i < QR_CPU_PASS_COUNT; i++)
				fprintf (f, "%-11s %-17s avg_ms=%.3f max_ms=%.3f\n", "cpu.draw", qrGetCpuPassName (i),
				         snap->profile.rendererAverageMs[i], snap->profile.rendererMaxMs[i]);
	}
	else
	{
		fprintf (f, "%-11s %-17s %s\n", "cpu", "unavailable", "the profiler is off, rt_stats 3 turns it on");
	}

	fputc ('\n', f);
	fputc ('\n', f);
}

static int RT_StatsDumpThread (void *unused)
{
	rt_stats_dump_job_t job;
	FILE               *f;

	SDL_LockMutex (rt_stats_dump_mutex);
	job = rt_stats_dump_job;
	SDL_UnlockMutex (rt_stats_dump_mutex);

	f = fopen (job.path, "a");

	if (f)
	{
		RT_StatsDumpWrite (f, &job);
		fclose (f);
	}

	// The flag stays set until the file is closed, so a second dump issued while this one is
	// being written is refused instead of appending to the same file from two threads.
	SDL_LockMutex (rt_stats_dump_mutex);
	rt_stats_dump_busy = false;
	SDL_UnlockMutex (rt_stats_dump_mutex);

	return 0;
}

static void RT_StatsDump_f (void)
{
	SDL_Thread *thread;
	time_t      now;
	struct tm  *local;

	if (!rt_stats_dump_mutex)
		rt_stats_dump_mutex = SDL_CreateMutex ();

	if (!rt_stats_dump_mutex)
	{
		Con_Printf ("rt_stats_dump: could not create the writer lock\n");
		return;
	}

	SDL_LockMutex (rt_stats_dump_mutex);

	if (rt_stats_dump_busy)
	{
		SDL_UnlockMutex (rt_stats_dump_mutex);
		Con_Printf ("rt_stats_dump: the previous dump is still being written\n");
		return;
	}

	RT_StatsCapture (&rt_stats_dump_job.snap);
	q_snprintf (rt_stats_dump_job.path, sizeof (rt_stats_dump_job.path), "%s/" RT_STATS_DUMP_FILE, com_gamedir);

	now = time (NULL);
	local = localtime (&now);
	if (local)
		strftime (rt_stats_dump_job.stamp, sizeof (rt_stats_dump_job.stamp), "%Y-%m-%d %H:%M:%S", local);
	else
		rt_stats_dump_job.stamp[0] = 0;

	rt_stats_dump_busy = true;

	SDL_UnlockMutex (rt_stats_dump_mutex);

	thread = SDL_CreateThread (RT_StatsDumpThread, "rt_stats_dump", NULL);

	if (!thread)
	{
		SDL_LockMutex (rt_stats_dump_mutex);
		rt_stats_dump_busy = false;
		SDL_UnlockMutex (rt_stats_dump_mutex);
		Con_Printf ("rt_stats_dump: could not start the writer thread\n");
		return;
	}

	SDL_DetachThread (thread);

	Con_Printf ("rt_stats_dump: appending the frame to %s\n", rt_stats_dump_job.path);

	if (!(RT_StatsEnabled () && RT_StatsActiveTab () == RT_STATS_TAB_RAYS_WORLD) && !RT_StatsRecording ())
		Con_Printf ("rt_stats_dump: ray atomics are collected on the Rays/World tab or during rt_stats_dump_start\n");
}


#define RT_STATS_RECORD_SECONDS     30.0
#define RT_STATS_RECORD_MAX_SAMPLES 700

typedef struct
{
	double              time;
	rt_stats_snapshot_t snap;
} rt_stats_record_sample_t;

typedef struct
{
	char                      path[MAX_OSPATH];
	char                      stamp[32];
	unsigned                  panels;
	double                    interval;
	double                    duration;
	int                       count;
	rt_stats_record_sample_t *samples;
} rt_stats_record_job_t;

static rt_stats_record_sample_t *rt_stats_record_samples;
static int                       rt_stats_record_capacity;
static int                       rt_stats_record_count;
static double                    rt_stats_record_start;
static qboolean                  rt_stats_record_active;
static SDL_mutex                *rt_stats_record_mutex;
static qboolean                  rt_stats_record_writing;
static rt_stats_record_job_t     rt_stats_record_job;

qboolean RT_StatsRecording (void)
{
	return rt_stats_record_active;
}

static void RT_StatsRecordColName (char *out, size_t size, const char *name)
{
	size_t i;

	for (i = 0; name[i] != 0 && i + 1 < size; i++)
		out[i] = (name[i] == ' ' || name[i] == '/') ? '_' : name[i];
	out[i] = 0;
}

static void RT_StatsRecordField (FILE *f, int *first)
{
	if (!*first)
		fputc (',', f);
	*first = 0;
}

static void RT_StatsRecordCacheRays (FILE *f, const rt_stats_snapshot_t *snap, int *first)
{
	char buf[32];

	for (int idx = 6; idx <= 8; idx++)
	{
		RT_StatsRecordField (f, first);
		if (snap->haveGpu)
		{
			q_snprintf (buf, sizeof (buf), "%u", snap->gpu.raysPerCategory[idx]);
			fputs (buf, f);
		}
	}
}

static void RT_StatsRecordWrite (FILE *f, const rt_stats_record_job_t *job)
{
	char name[64];
	int  i, j, first;

	fprintf (f, "# rt_stats_dump_start %s panels %u interval %.3f samples %d duration %.2f\n",
	         job->stamp, job->panels, job->interval, job->count, job->duration);

	fputs ("t,fps,gpu.frame_ms", f);
	for (i = 0; i < QR_GPU_PASS_COUNT; i++)
		fprintf (f, ",gpu.%s_ms", qrGetGpuPassName (i));

	fputs (",cpu.frame_ms,cpu.main_ms,cpu.wait_ms", f);
	for (i = 0; i < RT_PROF_COUNT; i++)
	{
		if (i == RT_PROF_FRAME || i == RT_PROF_WAIT)
			continue;

		RT_StatsRecordColName (name, sizeof (name), RT_ProfSlotName (i));
		fprintf (f, ",cpu.%s_ms", name);
	}

	fputs (",cpu.qrDrawFrame_avg_ms", f);
	for (i = 0; i < QR_CPU_PASS_COUNT; i++)
	{
		RT_StatsRecordColName (name, sizeof (name), qrGetCpuPassName (i));
		fprintf (f, ",cpu.draw.%s_avg_ms,cpu.draw.%s_max_ms", name, name);
	}

	fputs (",rays_total,rays_primary,rays_refl_refr,rays_indirect,rays_shadow_dir,rays_shadow_ind,calls,calls_geometry,calls_raster,calls_lights,calls_other,rays_particle,"
	       "particles_classic,particles_fte,particles_vertices,particles_smoke,particles_dropped,"
	       "fte_convert_bytes,particle_upload_bytes,particles_cache_hits,particles_cache_misses,"
	       "particles_cache_avg_ns,raster_upload_bytes,raster_upload_dropped_batches,"
	       "cpu.window_id,cpu.window_frames,cpu.renderer_samples,particles_emit_culled,particles_emit_faded,"
	       "particles_volume_samples,particles_volume_mismatch,particles_volume_lost,particles_volume_extra,"
	       "rays_cache_hit,rays_cache_miss,rays_cache_active\n", f);

	for (i = 0; i < job->count; i++)
	{
		const rt_stats_record_sample_t *sample = &job->samples[i];
		const rt_stats_snapshot_t      *snap = &sample->snap;
		const rt_prof_report_t         *rep = &snap->profile;

		first = 1;

		RT_StatsRecordField (f, &first);
		fprintf (f, "%.3f", sample->time);

		RT_StatsRecordField (f, &first);
		if (snap->haveGpu)
			fprintf (f, "%.1f", snap->gpu.fpsX10 / 10.0f);
		else if (snap->haveProfile)
			fprintf (f, "%.1f", rep->fps);

		RT_StatsRecordField (f, &first);
		if (snap->haveGpu && snap->gpu.gpuTimingValid)
			fprintf (f, "%.2f", snap->gpu.gpuFrameMs);

		for (j = 0; j < QR_GPU_PASS_COUNT; j++)
		{
			RT_StatsRecordField (f, &first);
			if (snap->haveGpu && snap->gpu.gpuTimingValid)
				fprintf (f, "%.2f", snap->gpu.gpuPassMs[j]);
		}

		RT_StatsRecordField (f, &first);
		if (snap->haveProfile)
			fprintf (f, "%.2f", rep->frameMs);

		RT_StatsRecordField (f, &first);
		if (snap->haveProfile)
			fprintf (f, "%.2f", rep->frameMs - rep->waitMs);

		RT_StatsRecordField (f, &first);
		if (snap->haveProfile)
			fprintf (f, "%.2f", rep->waitMs);

		for (j = 0; j < RT_PROF_COUNT; j++)
		{
			if (j == RT_PROF_FRAME || j == RT_PROF_WAIT)
				continue;

			RT_StatsRecordField (f, &first);
			if (snap->haveProfile)
				fprintf (f, "%.2f", rep->ms[j]);
		}

		RT_StatsRecordField (f, &first);
		if (snap->haveProfile)
			fprintf (f, "%.3f", rep->averageMs[RT_PROF_DRAWFRAME]);
		for (j = 0; j < QR_CPU_PASS_COUNT; j++)
		{
			RT_StatsRecordField (f, &first);
			if (snap->haveProfile && rep->rendererSamples > 0)
				fprintf (f, "%.3f", rep->rendererAverageMs[j]);
			RT_StatsRecordField (f, &first);
			if (snap->haveProfile && rep->rendererSamples > 0)
				fprintf (f, "%.3f", rep->rendererMaxMs[j]);
		}

		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u", snap->gpu.raysTotal);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u", snap->gpu.raysPerCategory[0]);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u", snap->gpu.raysPerCategory[1]);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u", snap->gpu.raysPerCategory[2]);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u", snap->gpu.raysPerCategory[3]);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u", snap->gpu.raysPerCategory[4]);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u", snap->gpu.apiCalls);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u", snap->gpu.apiCallsGeometry);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u", snap->gpu.apiCallsRasterized);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u", snap->gpu.apiCallsLights);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u",
			snap->gpu.apiCalls - snap->gpu.apiCallsGeometry - snap->gpu.apiCallsRasterized - snap->gpu.apiCallsLights);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u", snap->gpu.raysParticle);

		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%i", rep->particlesClassic);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%i", rep->particlesFte);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%i", rep->particlesVertices);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%i", rep->particlesSmoke);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%i", rep->particlesDropped);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%llu", (unsigned long long)rep->fteConvertBytes);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%llu", (unsigned long long)rep->particleUploadBytes);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%llu", (unsigned long long)rep->particleResolveCacheHits);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%llu", (unsigned long long)rep->particleResolveCacheMisses);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%.0f", rep->particleResolveCacheAvgNs);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%llu", (unsigned long long)snap->gpu.rasterUploadBytes);
		RT_StatsRecordField (f, &first);
		if (snap->haveGpu) fprintf (f, "%u", snap->gpu.rasterUploadDroppedBatches);

		for (j = 0; j < 3; j++)
		{
			RT_StatsRecordField (f, &first);
			if (snap->haveProfile)
			{
				const unsigned values[3] = {rep->windowId, rep->frames, (unsigned)rep->rendererSamples};
				fprintf (f, "%u", values[j]);
			}
		}

		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%i", rep->particlesEmitCulled);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%i", rep->particlesEmitFaded);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%llu", (unsigned long long)rep->volumeVerifySamples);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%llu", (unsigned long long)rep->volumeVerifyMismatch);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%llu", (unsigned long long)rep->volumeVerifyLost);
		RT_StatsRecordField (f, &first);
		if (snap->haveProfile) fprintf (f, "%llu", (unsigned long long)rep->volumeVerifyExtra);
		RT_StatsRecordCacheRays (f, snap, &first);

		fputc ('\n', f);
	}
}

static int RT_StatsRecordThread (void *unused)
{
	rt_stats_record_job_t job;
	FILE                 *f;

	SDL_LockMutex (rt_stats_record_mutex);
	job = rt_stats_record_job;
	SDL_UnlockMutex (rt_stats_record_mutex);

	f = fopen (job.path, "w");

	if (f)
	{
		RT_StatsRecordWrite (f, &job);
		fclose (f);
	}

	SDL_LockMutex (rt_stats_record_mutex);
	rt_stats_record_writing = false;
	SDL_UnlockMutex (rt_stats_record_mutex);

	return 0;
}

static void RT_StatsRecordFinish (qboolean auto_stop)
{
	SDL_Thread *thread;
	char        filestamp[32];
	time_t      now;
	struct tm  *local;
	double      interval;

	if (!rt_stats_record_active)
		return;

	if (!rt_stats_record_mutex)
		rt_stats_record_mutex = SDL_CreateMutex ();

	if (!rt_stats_record_mutex)
	{
		Con_Printf ("rt_stats_dump_end: could not create the writer lock\n");
		rt_stats_record_active = false;
		return;
	}

	interval = CLAMP (0.05, CVAR_TO_FLOAT (rt_stats_interval), 0.2);
	if (!(interval >= 0.05 && interval <= 0.2))
		interval = 0.2;

	now = time (NULL);
	local = localtime (&now);

	SDL_LockMutex (rt_stats_record_mutex);

	if (local)
	{
		strftime (rt_stats_record_job.stamp, sizeof (rt_stats_record_job.stamp), "%Y-%m-%d %H:%M:%S", local);
		strftime (filestamp, sizeof (filestamp), "%Y%m%d-%H%M%S", local);
	}
	else
	{
		rt_stats_record_job.stamp[0] = 0;
		q_strlcpy (filestamp, "unknown", sizeof (filestamp));
	}

	q_snprintf (rt_stats_record_job.path, sizeof (rt_stats_record_job.path), "%s/stats-%s.dump", com_gamedir,
	            filestamp);
	rt_stats_record_job.panels = CVAR_TO_UINT32 (rt_stats_panels);
	rt_stats_record_job.interval = interval;
	rt_stats_record_job.count = rt_stats_record_count;
	rt_stats_record_job.samples = rt_stats_record_samples;
	rt_stats_record_job.duration = rt_stats_record_count > 0 ? rt_stats_record_samples[rt_stats_record_count - 1].time : 0.0;
	rt_stats_record_writing = true;

	SDL_UnlockMutex (rt_stats_record_mutex);

	rt_stats_record_active = false;

	thread = SDL_CreateThread (RT_StatsRecordThread, "rt_stats_record", NULL);

	if (!thread)
	{
		SDL_LockMutex (rt_stats_record_mutex);
		rt_stats_record_writing = false;
		SDL_UnlockMutex (rt_stats_record_mutex);
		Con_Printf ("rt_stats_dump_end: could not start the writer thread\n");
		return;
	}

	SDL_DetachThread (thread);

	Con_Printf ("rt_stats_dump_end%s: %d samples over %.1f s -> %s\n",
	            auto_stop ? " (the 30 s are up)" : "", rt_stats_record_count, rt_stats_record_job.duration,
	            rt_stats_record_job.path);
}

void RT_StatsRecordSample (const rt_stats_snapshot_t *snap)
{
	rt_stats_record_sample_t *sample;
	double                    now, elapsed;

	if (!rt_stats_record_active || rt_stats_record_samples == NULL)
		return;

	now = Sys_DoubleTime ();
	elapsed = now - rt_stats_record_start;

	if (rt_stats_record_count < rt_stats_record_capacity)
	{
		sample = &rt_stats_record_samples[rt_stats_record_count];
		sample->time = elapsed;
		sample->snap = *snap;
		rt_stats_record_count++;
	}

	if (elapsed >= RT_STATS_RECORD_SECONDS)
		RT_StatsRecordFinish (true);
}

static void RT_StatsDumpStart_f (void)
{
	if (rt_stats_record_active)
	{
		Con_Printf ("rt_stats_dump_start: already recording\n");
		return;
	}

	if (rt_stats_record_mutex)
	{
		qboolean writing;

		SDL_LockMutex (rt_stats_record_mutex);
		writing = rt_stats_record_writing;
		SDL_UnlockMutex (rt_stats_record_mutex);

		if (writing)
		{
			Con_Printf ("rt_stats_dump_start: the previous recording is still being written\n");
			return;
		}
	}

	if (rt_stats_record_samples == NULL)
	{
		rt_stats_record_capacity = RT_STATS_RECORD_MAX_SAMPLES;
		rt_stats_record_samples = Mem_Alloc (sizeof (rt_stats_record_sample_t) * rt_stats_record_capacity);
	}

	rt_stats_record_count = 0;
	rt_stats_record_start = Sys_DoubleTime ();
	rt_stats_record_active = true;

	Con_Printf ("rt_stats_dump_start: recording the readout for up to %.0f s; rt_stats_dump_end writes stats-<datetime>.dump\n",
	            RT_STATS_RECORD_SECONDS);
}

static void RT_StatsDumpEnd_f (void)
{
	if (!rt_stats_record_active)
	{
		Con_Printf ("rt_stats_dump_end: not recording\n");
		return;
	}

	RT_StatsRecordFinish (false);
}


#define RT_LIGHT_REPORT_FILE "qlightreport.log"

// Writes the same emissive stats + cluster report as rt_light_report to qlightreport.log
// in the game directory, so the verdict of every light can be read back from a file.
// Takes the same arguments as rt_light_report (line count / texture filter).
void RT_LightReportDump_f (void)
{
	char       path[MAX_OSPATH];
	char       stamp[32];
	time_t     now;
	struct tm *local;
	FILE      *f;

	q_snprintf (path, sizeof (path), "%s/" RT_LIGHT_REPORT_FILE, com_gamedir);
	f = fopen (path, "a");

	if (!f)
	{
		Con_Printf ("rt_light_report_dump: could not open %s\n", path);
		return;
	}

	now = time (NULL);
	local = localtime (&now);
	if (local)
		strftime (stamp, sizeof (stamp), "%Y-%m-%d %H:%M:%S", local);
	else
		stamp[0] = 0;

	fprintf (f, "# rt_light_report_dump %s\n", stamp);
	RT_LightReportDumpHeader (f);

	// Mirror every report line into the file in addition to the console.
	rt_light_report_file = f;
	RT_LightReport_f ();
	rt_light_report_file = NULL;

	fputc ('\n', f);
	fclose (f);

	Con_Printf ("rt_light_report_dump: appended the report to %s\n", path);
}


static qboolean request_shaders_reload = false;

/*
================
VID_Gamma_Init -- call on init
================
*/
static void VID_Gamma_Init (void)
{
	Cvar_RegisterVariable (&vid_gamma);
	Cvar_RegisterVariable (&vid_contrast);
}

/*
======================
VID_GetCurrentWidth
======================
*/
static int VID_GetCurrentWidth (void)
{
	int w = 0, h = 0;
	SDL_GetWindowSize (draw_context, &w, &h);
	return w;
}

/*
=======================
VID_GetCurrentHeight
=======================
*/
static int VID_GetCurrentHeight (void)
{
	int w = 0, h = 0;
	SDL_GetWindowSize (draw_context, &w, &h);
	return h;
}

/*
====================
VID_GetCurrentRefreshRate
====================
*/
static int VID_GetCurrentRefreshRate (void)
{
	SDL_DisplayMode mode;
	int             current_display;

	current_display = SDL_GetWindowDisplayIndex (draw_context);

	if (0 != SDL_GetCurrentDisplayMode (current_display, &mode))
		return DEFAULT_REFRESHRATE;

	return mode.refresh_rate;
}

/*
====================
VID_GetCurrentBPP
====================
*/
static int VID_GetCurrentBPP (void)
{
	const Uint32 pixelFormat = SDL_GetWindowPixelFormat (draw_context);
	return SDL_BITSPERPIXEL (pixelFormat);
}

/*
====================
VID_GetFullscreen

returns true if we are in regular fullscreen or "desktop fullscren"
====================
*/
static qboolean VID_GetFullscreen (void)
{
	return (SDL_GetWindowFlags (draw_context) & SDL_WINDOW_FULLSCREEN) != 0;
}

/*
====================
VID_GetDesktopFullscreen

returns true if we are specifically in "desktop fullscreen" mode
====================
*/
static qboolean VID_GetDesktopFullscreen (void)
{
	return (SDL_GetWindowFlags (draw_context) & SDL_WINDOW_FULLSCREEN_DESKTOP) == SDL_WINDOW_FULLSCREEN_DESKTOP;
}

/*
====================
VID_GetWindow

used by pl_win.c
====================
*/
void *VID_GetWindow (void)
{
	return draw_context;
}

/*
====================
VID_HasMouseOrInputFocus
====================
*/
qboolean VID_HasMouseOrInputFocus (void)
{
	return (SDL_GetWindowFlags (draw_context) & (SDL_WINDOW_MOUSE_FOCUS | SDL_WINDOW_INPUT_FOCUS)) != 0;
}

/*
====================
VID_IsMinimized
====================
*/
qboolean VID_IsMinimized (void)
{
	const Uint32 flags = SDL_GetWindowFlags (draw_context);

	return !(flags & SDL_WINDOW_SHOWN) || (flags & SDL_WINDOW_MINIMIZED);
}

static const char *VID_VsyncModeName (int mode)
{
	switch (mode)
	{
	case VID_VSYNC_ADAPTIVE:  return "adaptive";
	case VID_VSYNC_ON:        return "vsync";
	case VID_VSYNC_OFF:       return "off";
	default:                  return "unknown";
	}
}

static qboolean IsFrameGenEffectivelyActive (void);

static QrPresentMode VID_PresentMode (void)
{
	const int mode = RT_ResolveVsyncModeForFrameGen (
		(int)vid_vsync.value, VID_VSYNC_ON, IsFrameGenEffectivelyActive () ? 1 : 0);

	switch (mode)
	{
	case VID_VSYNC_ADAPTIVE:  return QR_PRESENT_MODE_ADAPTIVE;
	case VID_VSYNC_ON:        return QR_PRESENT_MODE_VSYNC;
	case VID_VSYNC_OFF:       return QR_PRESENT_MODE_IMMEDIATE;
	default:                  return QR_PRESENT_MODE_ADAPTIVE;
	}
}

static void VID_Vsync_f (cvar_t *var)
{
	if (!RT_CanChangeVsyncMode (IsFrameGenEffectivelyActive () ? 1 : 0))
	{
		if ((int)var->value != VID_VSYNC_ON)
		{
			Cvar_SetValueQuick (var, (float)VID_VSYNC_ON);
			return;
		}
		Con_Printf ("Video: vsync is required while frame generation is active\n");
		return;
	}

	const int mode = (int)CLAMP (VID_VSYNC_ADAPTIVE, var->value, VID_VSYNC_OFF);

	if ((int)var->value != mode)
		Cvar_SetValueQuick (var, (float)mode);

	if ((int)var->value == VID_VSYNC_OFF)
		Con_Printf ("Video: vsync is off (immediate; tearing may occur)\n");
	else
		Con_Printf ("Video: vsync mode is %s\n", VID_VsyncModeName ((int)var->value));
}

static void VID_FrameGen_f (cvar_t *var)
{
	(void)var;
	if (!RT_CanChangeVsyncMode (IsFrameGenEffectivelyActive () ? 1 : 0) &&
	    (int)vid_vsync.value != VID_VSYNC_ON)
	{
		Cvar_SetValueQuick (&vid_vsync, (float)VID_VSYNC_ON);
	}
}

static void VID_CloudsQuality_f (cvar_t *var)
{
	const int quality = (int)CLAMP (0.0f, var->value, (float)QR_SKY_CLOUDS_MAX_QUALITY);
	if (var->value != (float)quality)
	{
		Cvar_SetValueQuick (var, (float)quality);
	}
}

/*
================
VID_SDL2_GetDisplayMode

Returns a pointer to a statically allocated SDL_DisplayMode structure
if there is one with the requested params on the default display.
Otherwise returns NULL.

This is passed to SDL_SetWindowDisplayMode to specify a pixel format
with the requested bpp. If we didn't care about bpp we could just pass NULL.
================
*/
static SDL_DisplayMode *VID_SDL2_GetDisplayMode (int width, int height, int refreshrate)
{
	static SDL_DisplayMode mode;
	const int              sdlmodes = SDL_GetNumDisplayModes (0);
	int                    i;

	for (i = 0; i < sdlmodes; i++)
	{
		if (SDL_GetDisplayMode (0, i, &mode) != 0)
			continue;

		if (mode.w == width && mode.h == height && SDL_BITSPERPIXEL (mode.format) >= 24 && mode.refresh_rate == refreshrate)
		{
			return &mode;
		}
	}
	return NULL;
}

/*
================
VID_ValidMode
================
*/
static qboolean VID_ValidMode (int width, int height, int refreshrate, qboolean fullscreen)
{
	// ignore width / height / bpp if vid_desktopfullscreen is enabled
	if (fullscreen && vid_desktopfullscreen.value)
		return true;

	if (width < 320)
		return false;

	if (height < 200)
		return false;

	if (fullscreen && VID_SDL2_GetDisplayMode (width, height, refreshrate) == NULL)
		return false;

	return true;
}

/*
================
VID_SetMode
================
*/
static qboolean VID_SetMode (int width, int height, int refreshrate, qboolean fullscreen)
{
	int    temp;
	Uint32 flags;
	char   caption[64];
	int    previous_display;

	// so Con_Printfs don't mess us up by forcing vid and snd updates
	temp = scr_disabled_for_loading;
	scr_disabled_for_loading = true;

	CDAudio_Pause ();
	BGM_Pause ();

	q_snprintf (caption, sizeof (caption), "QuakeRay " ENGINE_DISPLAY_VER_STRING);

	/* Create the window if needed, hidden */
	if (!draw_context)
	{
		flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_VULKAN;

		if (vid_borderless.value)
			flags |= SDL_WINDOW_BORDERLESS;
		else if (!fullscreen)
			flags |= SDL_WINDOW_RESIZABLE;

		draw_context = SDL_CreateWindow (caption, SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, width, height, flags);
		if (!draw_context)
			Sys_Error ("Couldn't create window: %s", SDL_GetError ());

		SDL_VERSION (&sys_wm_info.version);
		if (!SDL_GetWindowWMInfo (draw_context, &sys_wm_info))
			Sys_Error ("Couldn't get window wm info: %s", SDL_GetError ());

		previous_display = -1;
	}
	else
	{
		previous_display = SDL_GetWindowDisplayIndex (draw_context);
	}

	/* Ensure the window is not fullscreen */
	if (VID_GetFullscreen ())
	{
		if (SDL_SetWindowFullscreen (draw_context, 0) != 0)
			Sys_Error ("Couldn't set fullscreen state mode: %s", SDL_GetError ());
	}

	/* Set window size and display mode */
	SDL_SetWindowSize (draw_context, width, height);
	if (previous_display >= 0)
		SDL_SetWindowPosition (draw_context, SDL_WINDOWPOS_CENTERED_DISPLAY (previous_display), SDL_WINDOWPOS_CENTERED_DISPLAY (previous_display));
	else
		SDL_SetWindowPosition (draw_context, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
	SDL_SetWindowDisplayMode (draw_context, VID_SDL2_GetDisplayMode (width, height, refreshrate));
	SDL_SetWindowBordered (draw_context, vid_borderless.value ? SDL_FALSE : SDL_TRUE);

	/* Make window fullscreen if needed, and show the window */

	if (fullscreen)
	{
		const Uint32 flag = vid_desktopfullscreen.value ? SDL_WINDOW_FULLSCREEN_DESKTOP : SDL_WINDOW_FULLSCREEN;
		if (SDL_SetWindowFullscreen (draw_context, flag) != 0)
			Sys_Error ("Couldn't set fullscreen state mode: %s", SDL_GetError ());
	}

	SDL_ShowWindow (draw_context);
	SDL_RaiseWindow (draw_context);

	vid_has_focus = (SDL_GetWindowFlags (draw_context) & SDL_WINDOW_INPUT_FOCUS) != 0;

	vid.width = VID_GetCurrentWidth ();
	vid.height = VID_GetCurrentHeight ();
	vid.conwidth = vid.width & 0xFFFFFFF8;
	vid.conheight = vid.conwidth * vid.height / vid.width;

	modestate = VID_GetFullscreen () ? MS_FULLSCREEN : MS_WINDOWED;

	CDAudio_Resume ();
	BGM_Resume ();
	scr_disabled_for_loading = temp;

	// fix the leftover Alt from any Alt-Tab or the like that switched us away
	ClearAllStates ();

	vid.recalc_refdef = 1;

	// no pending changes
	vid_changed = false;

	SCR_UpdateRelativeScale ();

	return true;
}

/*
===================
VID_Changed_f -- kristian -- notify us that a value has changed that requires a vid_restart
===================
*/
static void VID_Changed_f (cvar_t *var)
{
	vid_changed = true;
}

/*
================
VID_Test -- johnfitz -- like vid_restart, but asks for confirmation after switching modes
================
*/
static void VID_Test (void)
{
	int old_width, old_height, old_refreshrate, old_fullscreen;

	if (vid_locked || !vid_changed)
		return;
	//
	// now try the switch
	//
	old_width = VID_GetCurrentWidth ();
	old_height = VID_GetCurrentHeight ();
	old_refreshrate = VID_GetCurrentRefreshRate ();
	old_fullscreen = (int)vid_fullscreen.value;
	VID_Restart (true);

	// pop up confirmation dialoge
	if (!SCR_ModalMessage ("Would you like to keep this\nvideo mode? (y/n)\n", 5.0f))
	{
		// revert cvars and mode
		Cvar_SetValueQuick (&vid_width, old_width);
		Cvar_SetValueQuick (&vid_height, old_height);
		Cvar_SetValueQuick (&vid_refreshrate, old_refreshrate);
		Cvar_SetValueQuick (&vid_fullscreen, old_fullscreen);
		VID_Restart (true);
	}
}

/*
================
VID_Unlock -- johnfitz
================
*/
static void VID_MigrateLegacyExposureCvars (void)
{
	static qboolean legacy_exposure_migrated = false;

	if (legacy_exposure_migrated)
		return;

	if (!qrIsLegacyExposureMeteringTuple (CVAR_TO_FLOAT (rt_exposure_low_percentile),
	                                       CVAR_TO_FLOAT (rt_exposure_high_percentile),
	                                       CVAR_TO_FLOAT (rt_exposure_min_luminance),
	                                       CVAR_TO_FLOAT (rt_exposure_max_luminance)))
	{
		return;
	}

	legacy_exposure_migrated = true;
	Cvar_SetValueQuick (&rt_exposure_low_percentile, QR_DEFAULT_EXPOSURE_LOW_PERCENTILE);
	Cvar_SetValueQuick (&rt_exposure_high_percentile, QR_DEFAULT_EXPOSURE_HIGH_PERCENTILE);
	Cvar_SetValueQuick (&rt_exposure_min_luminance, QR_DEFAULT_EXPOSURE_MIN_LUMINANCE);
	Cvar_SetValueQuick (&rt_exposure_max_luminance, QR_DEFAULT_EXPOSURE_MAX_LUMINANCE);
}

static void VID_Unlock (void)
{
	vid_locked = false;
	VID_MigrateLegacyExposureCvars ();
	VID_SyncCvars ();
}

/*
================
VID_Lock -- ericw

Subsequent changes to vid_* mode settings, and vid_restart commands, will
be ignored until the "vid_unlock" command is run.

Used when changing gamedirs so the current settings override what was saved
in the config.cfg.
================
*/
void VID_Lock (void)
{
	vid_locked = true;
}

//==============================================================================
//
//	Vulkan Stuff
//
//==============================================================================

static void RT_PrintMessage (const char *pMessage, void *pUserData)
{
	char     buffer[2048];
	qboolean warning;
	size_t   len;

	if (!pMessage || !pMessage[0])
		return;

	// The renderer reports everything through this one callback: capability
	// and statistics lines are information, while failures carry their own
	// "Warning: " prefix. Print the rest as plain lines (the warning colour
	// stays for the failures) and make sure a message without a newline never
	// glues itself to the next console line.
	warning = (q_strncasecmp (pMessage, "Warning: ", 9) == 0) ? true : false;

	q_strlcpy (buffer, warning ? pMessage + 9 : pMessage, sizeof (buffer));
	len = strlen (buffer);
	if (len > 0 && buffer[len - 1] != '\n' && len + 1 < sizeof (buffer))
	{
		buffer[len] = '\n';
		buffer[len + 1] = '\0';
	}

	if (warning)
		Con_Warning ("%s", buffer);
	else
		Con_Printf ("%s", buffer);
}

static void RT_LoadFile (const char *pFilePath, void *pUserData, const void **ppOutData,
                         uint32_t *pOutDataSize, void **ppOutFileUserHandle)
{
	char        name[MAX_OSPATH];
	const char *p = pFilePath;
	byte       *data;
	int         i;

	(void)pUserData;

	if (ppOutData)
		*ppOutData = NULL;
	if (pOutDataSize)
		*pOutDataSize = 0;
	if (ppOutFileUserHandle)
		*ppOutFileUserHandle = NULL;

	if (!p || !p[0])
		return;

	if (!q_strncasecmp (p, RT_OVERRIDEN_FOLDER, sizeof (RT_OVERRIDEN_FOLDER) - 1))
		p += sizeof (RT_OVERRIDEN_FOLDER) - 1;
	while (*p == '/' || *p == '\\')
		p++;

	for (i = 0; p[i] && i < (int)sizeof (name) - 1; i++)
		name[i] = (p[i] == '\\') ? '/' : p[i];
	name[i] = 0;

	data = COM_LoadFile (name, NULL);
	if (!data)
		return;

	if (ppOutData)
		*ppOutData = data;
	if (pOutDataSize)
		*pOutDataSize = (uint32_t)com_filesize;
	if (ppOutFileUserHandle)
		*ppOutFileUserHandle = data;
}

static void RT_FreeFile (void *pFileUserHandle, void *pUserData)
{
	(void)pUserData;

	if (pFileUserHandle)
		Mem_Free (pFileUserHandle);
}

static void RT_ReloadShaders (void)
{
	request_shaders_reload = true;
}

// A color setting is a console command plus an archived cvar of the same name,
// so one setting describes a color completely. It cannot be a plain cvar:
// Cvar_Command takes a single token, so "rt_sky_color 32 0 64" would never reach
// three channels. The command writes the cvar, so the value is archived with the
// rest of the config.
typedef struct
{
	cvar_t  *cvar;     // its name is also the name of the command
	vec3_t   fallback; // used while the cvar holds something unparsable
	vec3_t   value;
	qboolean dirty;    // `value` is stale until RT_ColorGet re-parses the cvar
} rt_color_t;

typedef enum
{
	RT_COLOR_SKY,
	RT_COLOR_SUN,
	RT_COLOR_CLOUDS,
	RT_COLOR_MOON,
	RT_COLOR_COSMIC1,
	RT_COLOR_COSMIC2,
	RT_COLOR_LIGHT,
	RT_COLOR_GLOBALLIGHT,
	RT_COLOR_WATER,
	RT_COLOR_ACID,

	RT_COLOR_COUNT
} rt_color_index_t;

static rt_color_t rt_colors[RT_COLOR_COUNT] = {
	[RT_COLOR_SKY]         = {.cvar = &rt_sky_color,         .fallback = {0.0f, 169 / 255.0f, 1.0f},       .dirty = true},
	[RT_COLOR_SUN]         = {.cvar = &rt_sky_sun_color,     .fallback = {1.0f, 238 / 255.0f, 191 / 255.0f}, .dirty = true},
	[RT_COLOR_CLOUDS]      = {.cvar = &rt_sky_clouds_color,  .fallback = {1.0f, 1.0f, 1.0f},                .dirty = true},
	[RT_COLOR_MOON]        = {.cvar = &rt_sky_moon_color,    .fallback = {190 / 255.0f, 210 / 255.0f, 1.0f}, .dirty = true},
	[RT_COLOR_COSMIC1]     = {.cvar = &rt_sky_cosmic_color1, .fallback = {46 / 255.0f, 199 / 255.0f, 242 / 255.0f}, .dirty = true},
	[RT_COLOR_COSMIC2]     = {.cvar = &rt_sky_cosmic_color2, .fallback = {235 / 255.0f, 61 / 255.0f, 148 / 255.0f}, .dirty = true},
	[RT_COLOR_LIGHT]       = {.cvar = &rt_light_color,       .fallback = {1.0f, 1.0f, 1.0f},                .dirty = true},
	[RT_COLOR_GLOBALLIGHT] = {.cvar = &rt_globallight,       .fallback = {1.0f, 1.0f, 1.0f},                .dirty = true},
	[RT_COLOR_WATER]       = {.cvar = &rt_water_color,       .fallback = {171 / 255.0f, 193 / 255.0f, 210 / 255.0f}, .dirty = true},
	[RT_COLOR_ACID]        = {.cvar = &rt_water_acidcolor,   .fallback = {122 / 255.0f, 143 / 255.0f, 21 / 255.0f}, .dirty = true},
};

static qboolean RT_ColorParse (const char *s, float *out)
{
	char buf[64];
	int  i;

	for (i = 0; s[i] && i < (int)sizeof (buf) - 1; i++)
	{
		buf[i] = (s[i] == ',') ? ' ' : s[i];
	}
	buf[i] = '\0';

	float r, g, b;

	if (3 != sscanf (buf, "%f %f %f", &r, &g, &b))
	{
		return false;
	}

	out[0] = CLAMP (0, r, 255) / 255.0f;
	out[1] = CLAMP (0, g, 255) / 255.0f;
	out[2] = CLAMP (0, b, 255) / 255.0f;
	return true;
}

static rt_color_t *RT_ColorFind (const char *name)
{
	for (size_t i = 0; i < countof (rt_colors); i++)
	{
		if (!q_strcasecmp (name, rt_colors[i].cvar->name))
		{
			return &rt_colors[i];
		}
	}

	return NULL;
}

// Fired by Cvar_SetQuick on every real change, so the getters below need no test of
// their own.
static void RT_ColorChanged_f (cvar_t *var)
{
	for (size_t i = 0; i < countof (rt_colors); i++)
	{
		if (rt_colors[i].cvar == var)
		{
			rt_colors[i].dirty = true;
			return;
		}
	}
}

// The getters run once per light per frame, which rules out comparing the string on
// every call -- and a pointer comparison would not be enough either, because
// Cvar_SetQuick reallocates only when the length changes (cvar.c:399) and memcpys
// into the existing buffer otherwise (cvar.c:404), which leaves the pointer alone. So
// the cvar's callback reports the change instead: the parse, and with it the
// complaint about a value that does not parse, happens once per change rather than on
// every call.
static void RT_ColorGet (rt_color_t *c, float *out)
{
	if (c->dirty)
	{
		if (Tasks_IsWorker ())
		{
			VectorCopy (c->value, out);
			return;
		}

		c->dirty = false;

		if (!RT_ColorParse (c->cvar->string, c->value))
		{
			Con_Printf ("%s: expected <r 0..255> <g 0..255> <b 0..255>, got \"%s\"\n", c->cvar->name, c->cvar->string);
			VectorCopy (c->fallback, c->value);
		}
	}

	VectorCopy (c->value, out);
}

void RT_ColorsRefresh (void)
{
	float color[3];

	for (size_t i = 0; i < countof (rt_colors); i++)
		RT_ColorGet (&rt_colors[i], color);
}

void RT_GetSkyColor (float color[3])
{
	RT_ColorGet (&rt_colors[RT_COLOR_SKY], color);
}

void RT_GetSunColor (float color[3])
{
	RT_ColorGet (&rt_colors[RT_COLOR_SUN], color);
}

void RT_GetWaterColor (float color[3])
{
	RT_ColorGet (&rt_colors[RT_COLOR_WATER], color);
}

void RT_GetAcidColor (float color[3])
{
	RT_ColorGet (&rt_colors[RT_COLOR_ACID], color);
}

#define RAD2DEG(a) ((a) / M_PI_DIV_180)

void RT_GetSkyCloudsColor (float color[3])
{
	RT_ColorGet (&rt_colors[RT_COLOR_CLOUDS], color);
}

void RT_GetMoonColor (float color[3])
{
	RT_ColorGet (&rt_colors[RT_COLOR_MOON], color);
}

void RT_GetCosmicPrimaryColor (float color[3])
{
	RT_ColorGet (&rt_colors[RT_COLOR_COSMIC1], color);
}

void RT_GetCosmicSecondaryColor (float color[3])
{
	RT_ColorGet (&rt_colors[RT_COLOR_COSMIC2], color);
}

static void RT_CelestialArcDir (float hour_angle, float lat_rad, float cos_az, float sin_az, vec3_t out_vec)
{
	const float local_east = -sinf (hour_angle);
	const float local_north = -cosf (hour_angle) * sinf (lat_rad);
	const float local_up = cosf (hour_angle) * cosf (lat_rad);

	out_vec[0] = local_east * cos_az - local_north * sin_az;
	out_vec[1] = local_east * sin_az + local_north * cos_az;
	out_vec[2] = local_up;
}

void RT_ComputeCelestialFrame (double time_sec, vec3_t sun_dir, vec3_t moon_dir, float *celestial_rot_rad)
{
	static const double k_pi = 3.14159265358979323846;

	if (!CVAR_TO_BOOL (rt_sky_time_enable))
	{
		vec3_t angles = {CVAR_TO_FLOAT (rt_sky_sun_pitch), CVAR_TO_FLOAT (rt_sky_sun_yaw), 0.0f};
		vec3_t forward, right, up;
		AngleVectors (angles, forward, right, up);
		VectorScale (forward, -1.0f, sun_dir);

		moon_dir[0] = -sun_dir[0] + 0.15f;
		moon_dir[1] = -sun_dir[1] - 0.10f;
		moon_dir[2] = -sun_dir[2];
		VectorNormalize (moon_dir);

		if (celestial_rot_rad)
			*celestial_rot_rad = 0.0f;
		return;
	}

	double hours = (double)CVAR_TO_FLOAT (rt_sky_time) +
	               time_sec * ((double)q_max (0.0f, CVAR_TO_FLOAT (rt_sky_time_speed)) / 60.0);
	hours = fmod (hours, 24.0);
	if (hours < 0.0)
		hours += 24.0;

	const float hour_angle = (float)((hours - 12.0) * (k_pi / 12.0));
	const float lat_deg = CLAMP (-80.0f, CVAR_TO_FLOAT (rt_sky_latitude), 80.0f);
	const float az_rad = (float)(CVAR_TO_FLOAT (rt_sky_azimuth) * M_PI_DIV_180);
	const float cos_az = cosf (az_rad);
	const float sin_az = sinf (az_rad);

	RT_CelestialArcDir (hour_angle, (float)(lat_deg * M_PI_DIV_180), cos_az, sin_az, sun_dir);
	const float moon_lat_deg = CLAMP (-70.0f, lat_deg + (lat_deg >= 0.0f ? 15.0f : -15.0f), 70.0f);
	RT_CelestialArcDir (hour_angle + (float)k_pi + 0.30f, (float)(moon_lat_deg * M_PI_DIV_180),
	                    cos_az, sin_az, moon_dir);

	if (celestial_rot_rad)
		*celestial_rot_rad = hour_angle;
}

void RT_EvalSunGroundTransmittance (const vec3_t sun_dir, vec3_t out_trans)
{
	const float z = sun_dir[2];
	const float h_lin = CLAMP (0.0f, (z + 0.024f) / 0.039f, 1.0f);
	const float smooth_horizon = h_lin * h_lin * (3.0f - 2.0f * h_lin);

	if (smooth_horizon <= 0.0f)
	{
		out_trans[0] = out_trans[1] = out_trans[2] = 0.0f;
		return;
	}

	const float density = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_atmosphere_density), 4.0f);
	if (density <= 1e-5f)
	{
		out_trans[0] = out_trans[1] = out_trans[2] = smooth_horizon;
		return;
	}

	const float mie = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_mie), 4.0f);
	const float ozone = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_ozone), 4.0f);
	vec3_t sky_color;
	RT_GetSkyColor (sky_color);

	const float sky_peak = q_max (q_max (sky_color[0], sky_color[1]), sky_color[2]);
	const vec3_t sky_norm = {
		sky_peak > 1e-5f ? sky_color[0] / sky_peak : 0.0f,
		sky_peak > 1e-5f ? sky_color[1] / sky_peak : 0.663f,
		sky_peak > 1e-5f ? sky_color[2] / sky_peak : 1.0f,
	};

	const float earth_ext[3] = {5.8e-6f, 12.2e-6f, 30.0e-6f};
	const float ozone_ext[3] = {0.65e-6f * ozone * density, 1.88e-6f * ozone * density, 0.085e-6f * ozone * density};
	const float mie_ext = 4.7e-6f * mie * density;
	float ray_ext[3];
	for (int c = 0; c < 3; c++)
	{
		const float custom = q_max (sky_norm[c], 0.08f) * 26.0e-6f;
		ray_ext[c] = (earth_ext[c] + (custom - earth_ext[c]) * 0.22f) * density;
	}

	const float planet_r = 6360000.0f;
	const float top_r = 6440000.0f;
	const float ro_z = planet_r + 10.0f;
	const float rd_z = q_max (z, 0.022f);
	const float rd_h = sqrtf (q_max (0.0f, 1.0f - rd_z * rd_z));
	const float b = ro_z * rd_z;
	const float c_term = ro_z * ro_z - top_r * top_r;
	const float ray_len = q_max (0.0f, -b + sqrtf (q_max (0.0f, b * b - c_term)));

	float od_r = 0.0f, od_m = 0.0f, od_o = 0.0f;
	const float step_len = ray_len * 0.25f;
	for (int i = 0; i < 4; i++)
	{
		const float dist = ((float)i + 0.5f) * step_len;
		const float px = rd_h * dist;
		const float pz = ro_z + rd_z * dist;
		const float h = q_max (sqrtf (px * px + pz * pz) - planet_r, 0.0f);
		od_r += expf (-h / 8000.0f) * step_len;
		od_m += expf (-h / 1200.0f) * step_len;
		od_o += q_max (0.0f, 1.0f - fabsf (h - 25000.0f) / 15000.0f) * step_len;
	}

	float direct_t[3];
	for (int ch = 0; ch < 3; ch++)
	{
		const float tau = ray_ext[ch] * od_r + mie_ext * od_m + ozone_ext[ch] * od_o;
		direct_t[ch] = expf (-tau);
	}
	const float peak_t = q_max (q_max (direct_t[0], direct_t[1]), direct_t[2]);
	const float grazing_t = q_min (q_max (q_max (z, 0.0f) / 0.18f, 0.0f), 1.0f);
	const float grazing = 1.0f - grazing_t * grazing_t * (3.0f - 2.0f * grazing_t);
	const float floor_val = peak_t * 0.36f;
	for (int ch = 0; ch < 3; ch++)
	{
		const float ms = q_max (direct_t[ch], floor_val);
		out_trans[ch] = smooth_horizon * (direct_t[ch] + (ms - direct_t[ch]) * (grazing * 0.42f));
	}
}

void RT_GetLightColor (float color[3])
{
	RT_ColorGet (&rt_colors[RT_COLOR_LIGHT], color);
}

void RT_GetGlobalLightColor (float color[3])
{
	RT_ColorGet (&rt_colors[RT_COLOR_GLOBALLIGHT], color);
}

static void RT_ColorPrint (rt_color_t *c)
{
	float color[3];

	RT_ColorGet (c, color);
	Con_Printf ("current: %d %d %d\n", (int)(color[0] * 255 + 0.5f), (int)(color[1] * 255 + 0.5f), (int)(color[2] * 255 + 0.5f));
	Con_Printf ("usage: <r 0..255> <g 0..255> <b 0..255>\n");
	Con_Printf ("       (\"r g b\" and r,g,b are accepted too)\n");
}

static void RT_ColorSet (rt_color_t *c, const float color[3])
{
	Cvar_Set (c->cvar->name, va ("%d %d %d",
		(int)(CLAMP (0, color[0], 1.0f) * 255 + 0.5f),
		(int)(CLAMP (0, color[1], 1.0f) * 255 + 0.5f),
		(int)(CLAMP (0, color[2], 1.0f) * 255 + 0.5f)));

	c->dirty = true;
}

static void RT_Color (void)
{
	rt_color_t *c = RT_ColorFind (Cmd_Argv (0));
	float       color[3];

	if (!c)
	{
		return;
	}

	if (Cmd_Argc () == 4)
	{
		RT_VEC3_SET (
			color,
			CLAMP (0, strtof (Cmd_Argv (1), NULL), 255) / 255.0f,
			CLAMP (0, strtof (Cmd_Argv (2), NULL), 255) / 255.0f,
			CLAMP (0, strtof (Cmd_Argv (3), NULL), 255) / 255.0f );
	}
	else if (Cmd_Argc () == 2)
	{
		if (!RT_ColorParse (Cmd_Argv (1), color))
		{
			Con_Printf ("invalid color '%s'\n", Cmd_Argv (1));
			RT_ColorPrint (c);
			return;
		}
	}
	else
	{
		RT_ColorPrint (c);
		return;
	}

	RT_ColorSet (c, color);
}

// Color settings are commands backed by archivable cvars: the command parses the
// "r g b" form, the cvar stores the value and writes it to config.cfg. The two
// registrations get in each other's way -- Cmd_AddCommand2 rejects a name that is
// already a registered var, and Cvar_RegisterVariable rejects a name that is already
// a src_command command (Cmd_Exists ignores non-console commands) -- so the commands
// are added as client commands, from VID_Init, before the RT cvars are registered.
static void RT_ColorInit (void)
{
	for (size_t i = 0; i < countof (rt_colors); i++)
	{
		Cmd_AddCommand2 (rt_colors[i].cvar->name, RT_Color, src_client);
	}
}

/*
===============
GL_InitInstance
===============
*/
static void GL_InitInstance (void)
{
	SDL_SysWMinfo wmInfo;
	SDL_VERSION (&wmInfo.version);
	SDL_GetWindowWMInfo (draw_context, &wmInfo);

#ifdef QR_USE_SURFACE_WIN32
	QrWin32SurfaceCreateInfo win32Info = {.hinstance = wmInfo.info.win.hinstance, .hwnd = wmInfo.info.win.window};
#elif QR_USE_SURFACE_XLIB
	QrXlibSurfaceCreateInfo x11Info = {.dpy = wmInfo.info.x11.display, .window = wmInfo.info.x11.window};
#endif

	const char pShaderPath[] = RT_OVERRIDEN_FOLDER "shaders/";
	const char pBlueNoisePath[] = RT_OVERRIDEN_FOLDER "textures/BlueNoise_LDR_RGBA_128.png";
	const char pWaterTexturePath[] = RT_OVERRIDEN_FOLDER "textures/WaterNormal_n.png";

	QrInstanceCreateInfo info = {
		.pAppName = "QuakeRay",
		.pAppGUID = "8d1f551a-b0e4-4365-985c-5e1182f3c54a",

#ifdef QR_USE_SURFACE_WIN32
		.pWin32SurfaceInfo = &win32Info,
#elif QR_USE_SURFACE_XLIB
		.pXlibSurfaceCreateInfo = &x11Info,
#endif
		
		.pfnPrint = RT_PrintMessage,

		.pShaderFolderPath = pShaderPath,
		.pBlueNoiseFilePath = pBlueNoisePath,

		.pfnOpenFile = RT_LoadFile,
		.pfnCloseFile = RT_FreeFile,

		.primaryRaysMaxAlbedoLayers = 2,
		.indirectIlluminationMaxAlbedoLayers = 1,
		.rayCullBackFacingTriangles = 1,
		.allowGeometryWithSkyFlag = 1,

		.rasterizedMaxVertexCount = 1 << 18,
		.rasterizedMaxIndexCount = 1 << 19,

		.rasterizedVertexColorGamma = true,

		.rasterizedSkyCubemapSize = 256,

		.maxTextureCount = 4096,
		.textureSamplerForceMinificationFilterLinear = true,
		.textureSamplerForceNormalMapFilterLinear = true,

		.pOverridenTexturesFolderPath = RT_OVERRIDEN_FOLDER "mat",
		.pOverridenTexturesFolderPathDeveloper = RT_OVERRIDEN_FOLDER "matdev",

		.originalAlbedoAlphaTextureIsSRGB = true,
	    .originalRoughnessMetallicEmissionTextureIsSRGB = false,
	    .originalNormalTextureIsSRGB = false,

		.overridenAlbedoAlphaTextureIsSRGB = true,
		.overridenRoughnessMetallicEmissionTextureIsSRGB = false,
		.overridenNormalTextureIsSRGB = false,

		.pWaterNormalTexturePath = pWaterTexturePath,

		// The shadow map the sun shafts are traced through is sized for this level
		// (ShadowMap::SetQuality); every frame carries the level again, so the cvar
		// may be changed at any time.
		.godRaysQuality = CVAR_TO_UINT32 (rt_sky_godrays_quality),
	};

	QrResult r = QR_GpuCreateInstance (&info, &vulkan_globals.instance);
	QR_CHECK (r);

	r = QR_GpuValidateSharedContext (vulkan_globals.instance);
	QR_CHECK (r);
	Con_Printf ("Shared GPU context: SDK-owned NVRHI/Vulkan device validated\n");

	QrSpatialConvention spatial = {
		.size = sizeof (QrSpatialConvention),
		.version = QR_SPATIAL_CONVENTION_VERSION,
		.sceneXAxis = QR_AXIS_POSITIVE_X,
		.sceneYAxis = QR_AXIS_POSITIVE_Y,
		.sceneZAxis = QR_AXIS_POSITIVE_Z,
		.hostIsRightHanded = QR_TRUE,
		.reserved0 = 0,
	};
	r = qrSetSpatialConvention (vulkan_globals.instance, &spatial);
	QR_CHECK (r);

	RT_MAT_Init ();
	RT_LIGHT_Init ();
	RT_WEAPONS_Init ();

	PhotoCam_Init ();
	if (COM_CheckParm ("-developer"))
		Observer_Init ();

	{
		int   font_handle = -1;
		int   font_size = COM_OpenFile ("gfx/Roboto-Regular.ttf", &font_handle, NULL);
		void *font_data = NULL;

		if (font_handle != -1)
		{
			if (font_size > 0)
			{
				font_data = malloc ((size_t)font_size);
				if (font_data)
					Sys_FileRead (font_handle, font_data, font_size);
			}
			COM_CloseFile (font_handle);
		}

		QR_GUI_Init (VID_GetWindow (), (void *)(intptr_t) vulkan_globals.instance, font_data, font_data ? font_size : 0);
	}

	Cmd_AddCommand ("rt_pfnreloadshaders", RT_ReloadShaders);
	Cmd_AddCommand ("rt_light_report", RT_LightReport_f);
	Cmd_AddCommand ("rt_light_grid_report", RT_LightGridReport_f);
	Cmd_AddCommand ("rt_light_volume_local_add", RT_LightVolumeLocalAdd_f);
	Cmd_AddCommand ("rt_light_volume_local_clear", RT_LightVolumeLocalClear_f);
	Cmd_AddCommand ("rt_light_volume_local_list", RT_LightVolumeLocalList_f);
	Cmd_AddCommand ("rt_light_report_dump", RT_LightReportDump_f);
	Cmd_AddCommand ("rt_dtal_rebuild", RT_DtalRebuild_f);
	Cmd_AddCommand ("fog", RT_Fog_Cmd);
	Cmd_AddCommand ("rt_stats", RT_Stats_f);
	Cmd_AddCommand ("rt_test_waterdrops", RT_TestWaterDrops_f);
	Cmd_AddCommand ("rt_test_blooddrops", RT_TestBloodDrops_f);
	Cmd_AddCommand ("rt_test_aciddrops", RT_TestAcidDrops_f);
	Cmd_AddCommand ("rt_stats_dump", RT_StatsDump_f);
	Cmd_AddCommand ("rt_stats_dump_start", RT_StatsDumpStart_f);
	Cmd_AddCommand ("rt_stats_dump_end", RT_StatsDumpEnd_f);


    vulkan_globals.primary_cb_context.batch_indices = Mem_Alloc (sizeof (uint32_t) * MAX_BATCH_INDICES);
	vulkan_globals.primary_cb_context.batch_verts = Mem_Alloc (sizeof (QrVertex) * MAX_BATCH_VERTS);
	vulkan_globals.primary_cb_context.batch_verts_count = 0;
	vulkan_globals.primary_cb_context.batch_indices_count = 0;
	for (int i = 0; i < CBX_NUM; i++)
	{
		vulkan_globals.secondary_cb_contexts[i].batch_indices = Mem_Alloc (sizeof (uint32_t) * MAX_BATCH_INDICES);
		vulkan_globals.secondary_cb_contexts[i].batch_verts = Mem_Alloc (sizeof (QrVertex) * MAX_BATCH_VERTS);
		vulkan_globals.secondary_cb_contexts[i].batch_verts_count = 0;
		vulkan_globals.secondary_cb_contexts[i].batch_indices_count = 0;
	}

	int num_workers = Tasks_NumWorkers ();
	if (num_workers < 1)
		num_workers = 1;
	if (num_workers > MAX_TASK_WORKERS)
		num_workers = MAX_TASK_WORKERS;
	vulkan_globals.num_worker_cb_contexts = num_workers;
	for (int i = 0; i < num_workers; i++)
	{
		vulkan_globals.worker_cb_contexts[i].batch_indices = Mem_Alloc (sizeof (uint32_t) * MAX_BATCH_INDICES);
		vulkan_globals.worker_cb_contexts[i].batch_verts = Mem_Alloc (sizeof (QrVertex) * MAX_BATCH_VERTS);
		vulkan_globals.worker_cb_contexts[i].batch_verts_count = 0;
		vulkan_globals.worker_cb_contexts[i].batch_indices_count = 0;
	}
}

static atomic_uint32_t vid_vsync_fallback_pending;
static void VID_SubmitPendingScreenshot (void);
static void VID_PollAsyncScreenshot (void);
static void VID_CleanupReadbackBuffer (void);

static QrResult VID_StartFrameWithFallback (QrStartFrameInfo *info)
{
	QrResult r = qrStartFrame (vulkan_globals.instance, info);
	if (r == QR_FEATURE_UNAVAILABLE && info->presentMode != QR_PRESENT_MODE_VSYNC)
	{
		Atomic_StoreUInt32 (&vid_vsync_fallback_pending, 1);
		info->presentMode = QR_PRESENT_MODE_VSYNC;
		info->maxFrameLatency = 1;
		r = qrStartFrame (vulkan_globals.instance, info);
	}
	return r;
}

/*
=================
GL_BeginRenderingTask
=================
*/
void GL_BeginRenderingTask (void *data)
{
	if (data != NULL && vulkan_globals.instance != QR_NULL_HANDLE)
	{
		qrSetHdrDisplay (vulkan_globals.instance, (const QrHdrDisplayInfo *)data);
	}

	QrStartFrameInfo info = {
		.presentMode = VID_PresentMode (),
		.maxFrameLatency = (uint32_t)CLAMP (0, (int)vid_maxframelatency.value, 1),
		.requestShaderReload = request_shaders_reload,
		.wantFullscreenExclusive = (vid_fullscreen.value >= 2.0f) && modestate == MS_FULLSCREEN,
		.hasFocus = vid_has_focus,
	};

	const double prof_begin = RT_Prof_Begin ();
	QrResult r = VID_StartFrameWithFallback (&info);
	RT_Prof_End (RT_PROF_BEGIN, prof_begin);
	QR_CHECK (r);
	TexMgr_NotifyFrameStarted ();

	request_shaders_reload = false;

	{
		cb_context_t *cbx = &vulkan_globals.primary_cb_context;
		cbx->current_canvas = CANVAS_INVALID;
	}

	for (int cbx_index = 0; cbx_index < CBX_NUM; ++cbx_index)
	{
		cb_context_t *cbx = &vulkan_globals.secondary_cb_contexts[cbx_index];
		cbx->current_canvas = CANVAS_INVALID;

		GL_SetCanvas (cbx, CANVAS_NONE);
	}

	for (int worker_index = 0; worker_index < vulkan_globals.num_worker_cb_contexts; ++worker_index)
	{
		cb_context_t *cbx = &vulkan_globals.worker_cb_contexts[worker_index];
		cbx->current_canvas = CANVAS_INVALID;
		cbx->batch_verts_count = 0;
		cbx->batch_indices_count = 0;

		GL_SetCanvas (cbx, CANVAS_NONE);
	}
}

void GL_AcquireRenderingTask (void *unused)
{
	QrResult r = qrAcquireFrame (vulkan_globals.instance);
	QR_CHECK (r);
}

/*
=================
GL_SynchronizeEndRenderingTask
=================
*/
void GL_SynchronizeEndRenderingTask (void)
{
	if (prev_end_rendering_task != INVALID_TASK_HANDLE)
	{
		Task_Join (prev_end_rendering_task, SDL_MUTEX_MAXWAIT);
		prev_end_rendering_task = INVALID_TASK_HANDLE;
	}

	if (prev_acquire_rendering_task != INVALID_TASK_HANDLE)
	{
		Task_Join (prev_acquire_rendering_task, SDL_MUTEX_MAXWAIT);
		prev_acquire_rendering_task = INVALID_TASK_HANDLE;
	}

	if (Atomic_LoadUInt32 (&vid_vsync_fallback_pending))
	{
		Atomic_StoreUInt32 (&vid_vsync_fallback_pending, 0);
		Con_Warning ("Present mode unavailable; falling back to VSync\n");
		Cvar_SetValueQuick (&vid_vsync, (float)VID_VSYNC_ON);
	}

	VID_PollAsyncScreenshot ();
}

/*
=================
GL_BeginRendering
=================
*/
qboolean GL_BeginRendering (task_handle_t *begin_rendering_task, int *x, int *y, int *width, int *height)
{
	VID_MigrateLegacyExposureCvars ();

	if (vid.restart_next_frame)
	{
		VID_Restart (false);
		vid.restart_next_frame = false;
	}

	*x = *y = 0;
	*width = vid.width;
	*height = vid.height;

	QrHdrDisplayInfo hdr_info = {
		.mode = (QrHdrDisplayMode)CLAMP (0, CVAR_TO_INT32 (rt_hdr_mode), (int)QR_HDR_DISPLAY_MODE_AUTO),
		.peakBrightnessNits = CVAR_TO_FLOAT (rt_hdr_peak_nits),
		.paperWhiteNits = CVAR_TO_FLOAT (rt_hdr_paper_white),
	};
	COMPILE_TIME_ASSERT (hdr_display_payload_fits, sizeof (hdr_info) <= 32);

	*begin_rendering_task = Task_AllocateAndAssignFunc (GL_BeginRenderingTask, &hdr_info, sizeof (hdr_info));

	return true;
}

static QrRenderSharpenTechnique GetSharpenTechniqueFromCvar ()
{
	int t = CVAR_TO_INT32 (rt_sharpen);

	switch (t)
	{
	case 2:
		return QR_RENDER_SHARPEN_TECHNIQUE_AMD_CAS;
	case 1:
		return QR_RENDER_SHARPEN_TECHNIQUE_NAIVE;
	default:
		return QR_RENDER_SHARPEN_TECHNIQUE_NONE;
	}
}

static qboolean IsFsr4UpscalerRuntimeAvailable (void)
{
	return vulkan_globals.instance != NULL &&
	       qrIsRenderUpscaleTechniqueAvailable (vulkan_globals.instance, QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4) != 0;
}

#ifdef _WIN32
static qboolean IsFrameGenModeRuntimeAvailable (int mode)
{
	if (mode == QR_FRAME_GENERATION_MODE_OFF)
		return true;
	if (!vulkan_globals.instance ||
	    (mode != QR_FRAME_GENERATION_MODE_FSR4 && mode != QR_FRAME_GENERATION_MODE_FSR3))
		return false;
	return qrIsFrameGenerationAvailable (vulkan_globals.instance, (QrFrameGenerationMode)mode) != 0;
}
#endif

static qboolean IsFrameGenEffectivelyActive (void)
{
#ifndef _WIN32
	return false;
#else
	const int mode = CVAR_TO_INT32 (rt_framegen);
	return mode != QR_FRAME_GENERATION_MODE_OFF && IsFrameGenModeRuntimeAvailable (mode);
#endif
}

static qboolean ApplyFsr4UpscaleCvar (QrDrawFrameRenderResolutionParams *pDst)
{
	static const QrRenderResolutionMode kModes[6] = {
		QR_RENDER_RESOLUTION_MODE_NATIVE_AA,
		QR_RENDER_RESOLUTION_MODE_QUALITY,
		QR_RENDER_RESOLUTION_MODE_BALANCED,
		QR_RENDER_RESOLUTION_MODE_PERFORMANCE,
		QR_RENDER_RESOLUTION_MODE_ULTRA_PERFORMANCE,
		QR_RENDER_RESOLUTION_MODE_CUSTOM,
	};
	int amdFsr4 = CVAR_TO_INT32 (rt_upscale_fsr4);
	if (amdFsr4 < 1 || amdFsr4 > 6 || !IsFsr4UpscalerRuntimeAvailable ())
		return false;
	pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4;
	pDst->resolutionMode = kModes[amdFsr4 - 1];
	return true;
}

static qboolean IsFsrTechnique (QrRenderUpscaleTechnique technique)
{
	return technique == QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3 ||
	       technique == QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4;
}

static void UpscaleCvarsToQray (QrDrawFrameRenderResolutionParams *pDst)
{
	int nvDlss = CVAR_TO_INT32 (rt_upscale_dlss);
	int amdFsr31 = CVAR_TO_INT32 (rt_upscale_fsr31);

	switch (nvDlss)
	{
	case 1:
		// start with Quality
		pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS;
		pDst->resolutionMode = QR_RENDER_RESOLUTION_MODE_QUALITY;
		break;
	case 2:
		pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS;
		pDst->resolutionMode = QR_RENDER_RESOLUTION_MODE_BALANCED;
		break;
	case 3:
		pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS;
		pDst->resolutionMode = QR_RENDER_RESOLUTION_MODE_PERFORMANCE;
		break;
	case 4:
		pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS;
		pDst->resolutionMode = QR_RENDER_RESOLUTION_MODE_ULTRA_PERFORMANCE;
		break;

	case 5:
		// use DLSS with rt_renderscale
		pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS;
		pDst->resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
		break;

	default:
		nvDlss = 0;
		break;
	}

	switch (amdFsr31)
	{
	case 1:
		pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3;
		pDst->resolutionMode = QR_RENDER_RESOLUTION_MODE_NATIVE_AA;
		break;
	case 2:
		pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3;
		pDst->resolutionMode = QR_RENDER_RESOLUTION_MODE_QUALITY;
		break;
	case 3:
		pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3;
		pDst->resolutionMode = QR_RENDER_RESOLUTION_MODE_BALANCED;
		break;
	case 4:
		pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3;
		pDst->resolutionMode = QR_RENDER_RESOLUTION_MODE_PERFORMANCE;
		break;
	case 5:
		pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3;
		pDst->resolutionMode = QR_RENDER_RESOLUTION_MODE_ULTRA_PERFORMANCE;
		break;

	case 6:
		pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3;
		pDst->resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
		break;

	default:
		amdFsr31 = 0;
		break;
	}

	const qboolean amdFsr4Set = ApplyFsr4UpscaleCvar (pDst);

	// all disabled
	if (nvDlss == 0 && amdFsr31 == 0 && !amdFsr4Set)
	{
		pDst->upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
		pDst->resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
	}

	pDst->sharpenTechnique = GetSharpenTechniqueFromCvar ();
}

static const char *GetUpscalerOptionName (int i, QrRenderUpscaleTechnique technique)
{
	if (!qrIsRenderUpscaleTechniqueAvailable (vulkan_globals.instance, technique))
	{
		return "Not Available";
	}

    switch (i)
    {
	case 0:
		return "Off";
    case 1:
		return IsFsrTechnique (technique) ? "Native AA" : "Quality";
	case 2:
		return IsFsrTechnique (technique) ? "Quality" : "Balanced";
	case 3:
		return IsFsrTechnique (technique) ? "Balanced" : "Performance";
	case 4:
		return IsFsrTechnique (technique) ? "Performance" : "Ultra Performance";
	case 5:
		return "Ultra Performance";
	default:
		return "Custom";
    }
}

typedef struct end_rendering_parms_s
{
	uint32_t                    serial;
	uint32_t                    delay_ms;
	gl_end_rendering_context_t *context;
} end_rendering_parms_t;

typedef struct gl_draw_frame_snapshot_s
{
	QrDrawFrameInfo                              info;
	QrDrawFrameRenderResolutionParams            render_resolution;
	QrExtent2D                                   pixelized_render_size;
	QrDrawFrameIlluminationParams                illumination;
	uint64_t                                     ignored_first_person_light_id;
	QrDrawFrameVolumetricParams                  volumetric;
	QrDrawFrameTonemappingParams                 tonemapping;
	QrDrawFrameBloomParams                       bloom;
	QrDrawFrameReflectRefractParams              reflect_refract;
	QrDrawFrameSkyParams                         sky;
	QrDrawFrameTexturesParams                    textures;
	QrDrawFrameLevelFogParams                    level_fog;
	QrDrawFrameDebugParams                       debug;
	QrPostEffectWipe                             post_wipe;
	QrPostEffectRadialBlur                       post_radial_blur;
	QrPostEffectChromaticAberration              post_chromatic_aberration;
	QrPostEffectInverseBlackAndWhite             post_inverse_black_and_white;
	QrPostEffectHueShift                         post_hue_shift;
	QrPostEffectDistortedSides                   post_distorted_sides;
	QrPostEffectWaves                            post_waves;
	QrPostEffectColorTint                        post_color_tint;
	QrPostEffectsBloomParams                     post_bloom;
	QrPostEffectsNearDofParams                   post_near_dof;
	QrPostEffectsSharpenParams                   post_sharpen;
	QrPostEffectsGameplayFeedback                post_gameplay_feedback;
	QrPostEffectsVignetteParams                  post_vignette;
	QrPostEffectsFilmGrainParams                 post_film_grain;
	QrPostEffectsColorGradingParams              post_color_grading;
	QrPostEffectsDistortionParams                post_distortion;
	QrPostEffectsMotionBlurParams                post_motion_blur;
	QrPostEffectsScreenLiquidsParams             post_screen_liquids;
	QrSmokeRenderMode                            smoke_render_mode;
	QrFrameGenerationInfo                        frame_generation;
} gl_draw_frame_snapshot_t;

static QrFloat3D RT_ParseFloat3Cvar (const cvar_t *var, float fallback)
{
	float vals[3] = {fallback, fallback, fallback};
	if (var != NULL && var->string != NULL)
	{
		const char *p = var->string;
		float       parsed[3] = {fallback, fallback, fallback};
		qboolean    ok = true;
		for (int i = 0; i < 3; i++)
		{
			char *end = NULL;
			parsed[i] = strtof (p, &end);
			if (end == p)
			{
				ok = false;
				break;
			}
			p = end;
		}
		if (ok)
		{
			vals[0] = parsed[0];
			vals[1] = parsed[1];
			vals[2] = parsed[2];
		}
	}
	return (QrFloat3D){{vals[0], vals[1], vals[2]}};
}

struct gl_end_rendering_context_s
{
	gl_draw_frame_snapshot_t *snapshot;
};

#define DEG2RAD(a) ((a)*M_PI_DIV_180)
#define FROMCOLOR255(a) {((a)[0] / 255.0f), ((a)[1] / 255.0f), ((a)[2] / 255.0f)}

static QrFrameGenerationInfo CaptureFrameGenerationInfo (void)
{
	QrFrameGenerationInfo fg = {0};
#ifdef _WIN32
	int mode = CVAR_TO_INT32 (rt_framegen);
	if (mode < 0 || mode > 2)
		mode = 0;
	fg.mode = (QrFrameGenerationMode)mode;
	fg.allowAsyncCompute = CVAR_TO_BOOL (rt_framegen_async) ? QR_TRUE : QR_FALSE;
#endif
	return fg;
}

static gl_draw_frame_snapshot_t *GL_CreateDrawFrameSnapshot (const QrDrawFrameInfo *info)
{
	gl_draw_frame_snapshot_t *snapshot = Mem_Alloc (sizeof (*snapshot));
	memset (snapshot, 0, sizeof (*snapshot));
	snapshot->info = *info;

#define COPY_FRAME_PARAM(field, owned) \
	do \
	{ \
		if (snapshot->info.field != NULL) \
		{ \
			snapshot->owned = *snapshot->info.field; \
			snapshot->info.field = &snapshot->owned; \
		} \
	} while (0)

	COPY_FRAME_PARAM (pRenderResolutionParams, render_resolution);
	COPY_FRAME_PARAM (pIlluminationParams, illumination);
	COPY_FRAME_PARAM (pVolumetricParams, volumetric);
	COPY_FRAME_PARAM (pTonemappingParams, tonemapping);
	COPY_FRAME_PARAM (pBloomParams, bloom);
	COPY_FRAME_PARAM (pReflectRefractParams, reflect_refract);
	COPY_FRAME_PARAM (pSkyParams, sky);
	COPY_FRAME_PARAM (pTexturesParams, textures);
	COPY_FRAME_PARAM (pLevelFogParams, level_fog);
	COPY_FRAME_PARAM (pDebugParams, debug);

#undef COPY_FRAME_PARAM

	if (snapshot->render_resolution.pPixelizedRenderSize != NULL)
	{
		snapshot->pixelized_render_size = *snapshot->render_resolution.pPixelizedRenderSize;
		snapshot->render_resolution.pPixelizedRenderSize = &snapshot->pixelized_render_size;
	}

	if (snapshot->illumination.lightUniqueIdIgnoreFirstPersonViewerShadows != NULL)
	{
		snapshot->ignored_first_person_light_id =
			*snapshot->illumination.lightUniqueIdIgnoreFirstPersonViewerShadows;
		snapshot->illumination.lightUniqueIdIgnoreFirstPersonViewerShadows =
			&snapshot->ignored_first_person_light_id;
	}

#define COPY_POST_EFFECT(field, owned) \
	do \
	{ \
		if (snapshot->info.postEffectParams.field != NULL) \
		{ \
			snapshot->owned = *snapshot->info.postEffectParams.field; \
			snapshot->info.postEffectParams.field = &snapshot->owned; \
		} \
	} while (0)

	COPY_POST_EFFECT (pWipe, post_wipe);
	COPY_POST_EFFECT (pRadialBlur, post_radial_blur);
	COPY_POST_EFFECT (pChromaticAberration, post_chromatic_aberration);
	COPY_POST_EFFECT (pInverseBlackAndWhite, post_inverse_black_and_white);
	COPY_POST_EFFECT (pHueShift, post_hue_shift);
	COPY_POST_EFFECT (pDistortedSides, post_distorted_sides);
	COPY_POST_EFFECT (pWaves, post_waves);
	COPY_POST_EFFECT (pColorTint, post_color_tint);
	COPY_POST_EFFECT (pBloom, post_bloom);
	COPY_POST_EFFECT (pNearDof, post_near_dof);
	COPY_POST_EFFECT (pSharpen, post_sharpen);
	COPY_POST_EFFECT (pGameplayFeedback, post_gameplay_feedback);
	COPY_POST_EFFECT (pVignette, post_vignette);
	COPY_POST_EFFECT (pFilmGrain, post_film_grain);
	COPY_POST_EFFECT (pColorGrading, post_color_grading);
	COPY_POST_EFFECT (pDistortion, post_distortion);
	COPY_POST_EFFECT (pMotionBlur, post_motion_blur);
	COPY_POST_EFFECT (pScreenLiquids, post_screen_liquids);

#undef COPY_POST_EFFECT

	snapshot->smoke_render_mode = (R_SmokeGetMode () == 1)
		? QR_SMOKE_RENDER_MODE_LEGACY
		: QR_SMOKE_RENDER_MODE_VOLUMETRIC;
	snapshot->frame_generation = CaptureFrameGenerationInfo ();

	return snapshot;
}

extern float  GL_GetCameraNear (float radfovx, float radfovy);
extern float  GL_GetCameraFar (void);
extern float  r_fovx, r_fovy;
extern cvar_t r_fastsky;
extern float  skyflatcolor[3];
extern float  skyfog;
extern qboolean rt_dmg_inthisframe;
extern QrMediaType rt_cameramedia;
extern qboolean rt_lavaeffects;
extern float rt_ef_damage_pulse;
extern float rt_ef_liquid_pulse;
extern float rt_ef_pickup_pulse;

static void ResolutionToQray (QrDrawFrameRenderResolutionParams *dst, const QrExtent2D winsize)
{
	if (CVAR_TO_INT32 (rt_renderscale) > 0)
	{
		float scale = (float)CVAR_TO_INT32 (rt_renderscale) / 100.0f;
		scale = CLAMP (scale, 0.2f, 1.0f);

		const uint32_t scaled_w = (uint32_t)(scale * (float)winsize.width);
		const uint32_t scaled_h = (uint32_t)(scale * (float)winsize.height);
		dst->customRenderSize.width = q_max (2u, scaled_w & ~1u);
		dst->customRenderSize.height = q_max (2u, scaled_h);
		dst->pPixelizedRenderSize = NULL;

		return;
	}

	dst->customRenderSize = winsize;
	dst->pPixelizedRenderSize = NULL;
}

static void VID_ApplyTextureFilterParams (QrDrawFrameTexturesParams *params)
{
	VID_TexFilter_ToSamplerParams (
		CVAR_TO_INT32 (vid_trilinear),
		CVAR_TO_INT32 (vid_anisotropic),
		&params->samplerMipmapMode,
		&params->samplerAnisotropy);
}

static void GL_PopulateSkyLightShaftParams (QrDrawFrameSkyParams *sky, qboolean materials_only)
{
	sky->lightShaftsEnabled = !materials_only && CVAR_TO_BOOL (rt_light_shafts);
	sky->lightShaftsIntensity = CVAR_TO_FLOAT (rt_light_shafts_intensity);
	sky->lightShaftsResolution = CVAR_TO_UINT32 (rt_light_shafts_resolution);
	sky->lightShaftsDensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_light_shafts_density), 1.0f);
	sky->lightShaftsAlbedo = CLAMP (0.0f, CVAR_TO_FLOAT (rt_light_shafts_albedo), 1.0f);
	sky->lightShaftsLocalFogScale = CLAMP (0.0f, CVAR_TO_FLOAT (rt_light_shafts_local_fog), 16.0f);
	sky->lightShaftsEmissive.data[0] = CLAMP (0.0f, CVAR_TO_FLOAT (rt_light_shafts_emissive_r), 16.0f);
	sky->lightShaftsEmissive.data[1] = CLAMP (0.0f, CVAR_TO_FLOAT (rt_light_shafts_emissive_g), 16.0f);
	sky->lightShaftsEmissive.data[2] = CLAMP (0.0f, CVAR_TO_FLOAT (rt_light_shafts_emissive_b), 16.0f);
	sky->lightShaftsTemporal = CVAR_TO_BOOL (rt_light_shafts_temporal);
	sky->lightShaftsSun = CVAR_TO_BOOL (rt_light_shafts_sun);
	sky->lightShaftsDebug = CVAR_TO_UINT32 (rt_light_shafts_debug);
	sky->lightShaftsRayBudget = (uint32_t)CLAMP (0.0f, CVAR_TO_FLOAT (rt_light_shafts_rays), 1048576.0f);
}

static void GL_ApplyLightShaftVolumetricOverrides (QrDrawFrameVolumetricParams *vol, qboolean materials_only)
{
	vol->enable = !materials_only &&
		(CVAR_TO_UINT32 (rt_volume_type) != 0 || CVAR_TO_BOOL (rt_light_shafts));
	vol->useSimpleDepthBased = CVAR_TO_UINT32 (rt_volume_type) == 1 &&
		!CVAR_TO_BOOL (rt_light_shafts);
}

static void RT_ApplyManualPlanetCvars (QrSkyPlanet *dst)
{
	if (!CVAR_TO_BOOL (rt_sky_planet))
		return;

	const rt_planet_spec_t manual_planet = {
		.enabled = 1,
		.pitch = CVAR_TO_FLOAT (rt_sky_planet_pitch),
		.yaw = CVAR_TO_FLOAT (rt_sky_planet_yaw),
		.angular_radius = 0.16f * CLAMP (0.2f, CVAR_TO_FLOAT (rt_sky_planet_size), 3.0f),
		.albedo = { 0.88f, 0.74f, 0.56f },
		.surface_type = (QrSkyPlanetSurfaceType)CLAMP (0, CVAR_TO_INT32 (rt_sky_planet_type), 2),
		.atmo_color = { 0.55f, 0.78f, 1.0f },
		.atmo_density = 1.1f,
		.rings = CVAR_TO_BOOL (rt_sky_planet_rings) ? 1 : 0,
		.ring_tilt = CVAR_TO_FLOAT (rt_sky_planet_ring_tilt),
		.ring_inner = 1.32f,
		.ring_outer = 2.25f,
		.ring_color = { 0.86f, 0.78f, 0.66f },
		.seed = CVAR_TO_FLOAT (rt_sky_cosmic_seed),
	};
	RT_CosmicSky_ApplyPlanetSpec (dst, &manual_planet);
}

static void GL_PopulateProceduralCosmicAndCirrusParams (QrDrawFrameSkyParams *sky_params,
                                                        qboolean              materials_only)
{
	if (materials_only)
	{
		return;
	}

	sky_params->proceduralCirrusEnabled = CVAR_TO_BOOL (rt_sky_cirrus) ? 1 : 0;
	sky_params->proceduralCirrusCoverage = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_cirrus_coverage), 0.99f);
	sky_params->proceduralCirrusDensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_cirrus_density), 4.0f);
	sky_params->proceduralCirrusHeightMeters = q_max (100.0f, CVAR_TO_FLOAT (rt_sky_cirrus_height));
	sky_params->proceduralCirrusWindScale = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_cirrus_speed), 8.0f);

	const int preset_idx = RT_CosmicSky_ApplyPreset (sky_params, CVAR_TO_INT32 (rt_sky_cosmic_preset));
	if (preset_idx > 0)
	{
		RT_ApplyManualPlanetCvars (&sky_params->proceduralPlanets[0]);
		return;
	}

	const int style = CLAMP (0, CVAR_TO_INT32 (rt_sky_cosmic_style), 4);
	sky_params->proceduralCosmicStyle = (QrCosmicSkyStyle)style;
	sky_params->proceduralCosmicIntensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_cosmic_intensity), 4.0f);
	sky_params->proceduralCosmicSeed = CVAR_TO_FLOAT (rt_sky_cosmic_seed);
	sky_params->proceduralCosmicScale = CLAMP (0.15f, CVAR_TO_FLOAT (rt_sky_cosmic_scale), 4.0f);
	RT_GetCosmicPrimaryColor (sky_params->proceduralCosmicPrimaryColor.data);
	RT_GetCosmicSecondaryColor (sky_params->proceduralCosmicSecondaryColor.data);
	sky_params->proceduralSpaceFactor = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_space_factor), 1.0f);
	RT_ApplyManualPlanetCvars (&sky_params->proceduralPlanets[0]);
}

static void GL_PopulatePhysicalSkyParams (QrDrawFrameSkyParams *sky_params,
                                          qboolean              materials_only,
                                          const vec3_t          celestial_sun_dir,
                                          const vec3_t          celestial_moon_dir,
                                          const vec3_t          sun_tint,
                                          float                 celestial_rot_rad)
{
	sky_params->skyCloudsQuality = (uint32_t)CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_clouds_quality), (float)QR_SKY_CLOUDS_MAX_QUALITY);

	float *c = &sky_params->skyCubemapRotationTransform.matrix[0][0];
	// the cloud settings ride in the otherwise unused rotation matrix of this
	// sky type (keeps the public QrDrawFrameSkyParams layout unchanged)
	RT_GetSkyCloudsColor (c);
	c[3] = CVAR_TO_FLOAT (rt_sky_clouds_coverage);
	c[4] = CVAR_TO_FLOAT (rt_sky_clouds_density);
	c[5] = CVAR_TO_FLOAT (rt_sky_clouds_speed);
	c[6] = CVAR_TO_BOOL (rt_sky_clouds) ? 1.0f : 0.0f;
	c[7] = CVAR_TO_FLOAT (rt_sky_clouds_height);
	c[8] = CVAR_TO_FLOAT (rt_sky_clouds_thickness);

	vec3_t moon_color;
	RT_GetMoonColor (moon_color);
	const float moon_gain = q_max (0.0f, CVAR_TO_FLOAT (rt_sky_moon));
	VectorScale (moon_color, moon_gain, moon_color);

	const float sun_gain = CVAR_TO_FLOAT (rt_sky_sun);
	const qboolean time_sun = CVAR_TO_BOOL (rt_sky_time_enable);
	sky_params->proceduralAtmosphereConfigured = !materials_only;
	sky_params->proceduralSunEnabled =
		(sun_gain > 0.001f || time_sun || CVAR_TO_FLOAT (rt_sky_sun_disc) > 0.0f) ? 1 : 0;
	RT_VEC3_SET (sky_params->proceduralSunDirection.data, celestial_sun_dir[0], celestial_sun_dir[1], celestial_sun_dir[2]);
	RT_VEC3_SET (sky_params->proceduralSunTint.data, sun_tint[0], sun_tint[1], sun_tint[2]);
	sky_params->proceduralSunStrength = (sun_gain > 0.001f) ? sun_gain : 1.0f;
	RT_VEC3_SET (sky_params->proceduralMoonDirection.data, celestial_moon_dir[0], celestial_moon_dir[1], celestial_moon_dir[2]);
	RT_VEC3_SET (sky_params->proceduralMoonColor.data, moon_color[0], moon_color[1], moon_color[2]);
	sky_params->proceduralMoonSize = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_moon_size), 10.0f);
	sky_params->proceduralMoonPhase = CVAR_TO_FLOAT (rt_sky_moon_phase);
	sky_params->proceduralStarsEnabled = CVAR_TO_BOOL (rt_sky_stars_enable) ? 1 : 0;
	sky_params->proceduralStarDensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_stars_density), 4.0f);
	sky_params->proceduralStarIntensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_stars), 5.0f);
	sky_params->celestialRotationRadians = celestial_rot_rad;
	sky_params->atmosphereDensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_atmosphere_density), 4.0f);
	sky_params->atmosphereMie = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_mie), 4.0f);
	sky_params->atmosphereOzone = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_ozone), 4.0f);
	GL_PopulateProceduralCosmicAndCirrusParams (sky_params, materials_only);
}

static void GL_ResolveVolumetricSkySource (qboolean     usePhysicalSky,
                                           const vec3_t celestial_sun_dir,
                                           const vec3_t celestial_moon_dir,
                                           vec3_t       volume_light_color,
                                           QrFloat3D   *volume_light_dir)
{
	const qboolean time_sun_active = usePhysicalSky && CVAR_TO_BOOL (rt_sky_time_enable);
	const qboolean light_active =
		(CVAR_TO_BOOL (rt_physical_sun) || time_sun_active) &&
		(CVAR_TO_FLOAT (rt_sky_sun) > 0.001f || time_sun_active);

	if (!light_active)
	{
		vec3_t volume_light_angles;
		RT_VEC3_SET (volume_light_angles, CVAR_TO_FLOAT (rt_sky_sun_pitch), CVAR_TO_FLOAT (rt_sky_sun_yaw), 0);
		volume_light_color[0] = volume_light_color[1] = volume_light_color[2] = 0.0f;
		*volume_light_dir = RT_AnglesToDir (volume_light_angles);
		return;
	}

	if (!CVAR_TO_BOOL (rt_sky_time_enable))
	{
		vec3_t volume_light_angles;
		RT_VEC3_SET (volume_light_angles, CVAR_TO_FLOAT (rt_sky_sun_pitch), CVAR_TO_FLOAT (rt_sky_sun_yaw), 0);
		RT_GetSunColor (volume_light_color);
		*volume_light_dir = RT_AnglesToDir (volume_light_angles);
		return;
	}

	vec3_t trans;
	RT_EvalSunGroundTransmittance (celestial_sun_dir, trans);
	if (trans[0] + trans[1] + trans[2] > 1e-4f)
	{
		RT_GetSunColor (volume_light_color);
		volume_light_color[0] *= trans[0];
		volume_light_color[1] *= trans[1];
		volume_light_color[2] *= trans[2];
		RT_VEC3_SET (volume_light_dir->data, -celestial_sun_dir[0], -celestial_sun_dir[1], -celestial_sun_dir[2]);
		return;
	}

	if (celestial_moon_dir[2] > 0.0f && CVAR_TO_FLOAT (rt_sky_moon) > 0.001f)
	{
		const float phase = CVAR_TO_FLOAT (rt_sky_moon_phase);
		const float phase_scale = phase >= 0.0f
			? (0.18f + 0.82f * CLAMP (0.0f, phase, 1.0f))
			: 0.7f;
		const float moon_scale = 0.006f * q_max (0.0f, CVAR_TO_FLOAT (rt_sky_moon)) *
		                         phase_scale * q_min (1.0f, celestial_moon_dir[2] * 5.0f);
		RT_GetMoonColor (volume_light_color);
		VectorScale (volume_light_color, moon_scale, volume_light_color);
		RT_VEC3_SET (volume_light_dir->data, -celestial_moon_dir[0], -celestial_moon_dir[1], -celestial_moon_dir[2]);
		return;
	}

	volume_light_color[0] = volume_light_color[1] = volume_light_color[2] = 0.0f;
	RT_VEC3_SET (volume_light_dir->data, -celestial_sun_dir[0], -celestial_sun_dir[1], -celestial_sun_dir[2]);
}

static QrPostEffectsNearDofParams GL_BuildNearDofParams (qboolean show_near_dof)
{
	const float viewmodel_scale = CVAR_TO_FLOAT (rt_viewm_scale) > 0.0f ? CVAR_TO_FLOAT (rt_viewm_scale) : 1.0f;
	float       dof_focus = q_max (0.5f, 24.0f * viewmodel_scale);
	float       dof_radius = 48.0f;

	if (!show_near_dof)
	{
		return (QrPostEffectsNearDofParams){
			.strength = 0.0f,
			.focusDistance = dof_focus,
			.maxRadius = 0.0f,
		};
	}

	if (rt_viewmodel_depth_far > rt_viewmodel_depth_near)
	{
		dof_focus = rt_viewmodel_depth_far * 0.8f;
		if (dof_focus <= rt_viewmodel_depth_near)
			dof_focus = rt_viewmodel_depth_far * 1.02f;
		dof_focus = q_max (0.5f, dof_focus);

		const float dof_near = CLAMP (0.0f, rt_viewmodel_depth_near, dof_focus * 0.95f);
		dof_radius = 48.0f / q_max (1.0f - dof_near / dof_focus, 0.05f);
	}

	return (QrPostEffectsNearDofParams){
		.strength = CLAMP (0.0f, CVAR_TO_FLOAT (rt_dof_near), 1.0f),
		.focusDistance = dof_focus,
		.maxRadius = dof_radius,
	};
}

static QrPostEffectsGameplayFeedback GL_BuildGameplayFeedback (float suit_feedback)
{
	const float pickup_bonus = CLAMP (0.0f, (float)cl.cshifts[CSHIFT_BONUS].percent / 85.0f, 0.60f);
	const float pickup_pulse = CLAMP (0.0f, rt_ef_pickup_pulse * rt_ef_pickup_pulse * 0.60f, 0.60f);

	return (QrPostEffectsGameplayFeedback){
		.damage = CVAR_TO_BOOL (rt_ef_damage)
			? (q_max (rt_ef_damage_pulse, rt_ef_lowhealth_pulse) * CLAMP (0.0f, CVAR_TO_FLOAT (rt_ef_damage_strength), 1.0f))
			: 0.0f,
		.liquid = CVAR_TO_BOOL (rt_ef_liquid)
			? (rt_ef_liquid_pulse * CLAMP (0.0f, CVAR_TO_FLOAT (rt_ef_liquid_strength), 1.0f))
			: 0.0f,
		.pickup = q_max (pickup_bonus, pickup_pulse),
		.pickupHeight = 0.25f,
		.aberration = CLAMP (0.0f, CVAR_TO_FLOAT (rt_ef_chraber), 1.0f),
		.pickupColor = {{
			powf (1.0f, 2.2f),
			powf (0.831373f, 2.2f),
			powf (0.482353f, 2.2f),
		}},
		.suit = suit_feedback,
	};
}

static QrPostEffectsBloomParams GL_BuildBloomPostParams (void)
{
	QrPostEffectsBloomParams bloom = {0};
	bloom.intensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_bloom_intensity), 0.4f);
	bloom.isActive = CVAR_TO_BOOL (rt_bloom) && bloom.intensity > 0.0f;
	bloom.threshold = CLAMP (0.0f, CVAR_TO_FLOAT (rt_bloom_threshold), 20.0f);
	bloom.knee = CLAMP (0.0f, CVAR_TO_FLOAT (rt_bloom_knee), 1.0f);
	bloom.scatter = CLAMP (0.0f, CVAR_TO_FLOAT (rt_bloom_scatter), 1.0f);
	bloom.radius = CLAMP (0.005f, CVAR_TO_FLOAT (rt_bloom_radius), 0.15f);
	bloom.quality = (uint32_t)CLAMP (0.0f, CVAR_TO_FLOAT (rt_bloom_quality), 2.0f);
	return bloom;
}

static QrPostEffectChromaticAberration GL_BuildChromaticAberrationParams (void)
{
	const float optical_ca = CLAMP (0.0f, CVAR_TO_FLOAT (rt_chromatic_aberration), 2.0f);
	return (QrPostEffectChromaticAberration){
		.isActive = optical_ca > 0.0f,
		.transitionDurationIn = 0.0f,
		.transitionDurationOut = 0.0f,
		.intensity = optical_ca,
	};
}

static QrPostEffectsColorGradingParams GL_BuildColorGradingParams (void)
{
	return (QrPostEffectsColorGradingParams){
		.isActive = CVAR_TO_BOOL (rt_color_grading),
		.temperature = CLAMP (-1.0f, CVAR_TO_FLOAT (rt_grade_temperature), 1.0f),
		.tint = CLAMP (-1.0f, CVAR_TO_FLOAT (rt_grade_tint), 1.0f),
		.contrast = CLAMP (0.0f, CVAR_TO_FLOAT (rt_grade_contrast), 4.0f),
		.contrastPivot = CLAMP (0.01f, CVAR_TO_FLOAT (rt_grade_pivot), 1.0f),
		.saturation = CLAMP (0.0f, CVAR_TO_FLOAT (rt_grade_saturation), 4.0f),
		.vibrance = CLAMP (-1.0f, CVAR_TO_FLOAT (rt_grade_vibrance), 2.0f),
		.lift = RT_ParseFloat3Cvar (&rt_grade_lift, 0.0f),
		.gamma = RT_ParseFloat3Cvar (&rt_grade_gamma, 1.0f),
		.gain = RT_ParseFloat3Cvar (&rt_grade_gain, 1.0f),
	};
}

static QrPostEffectsDistortionParams GL_BuildDistortionParams (void)
{
	return (QrPostEffectsDistortionParams){
		.isActive = CVAR_TO_BOOL (rt_distortion),
		.heatHazeScale = CLAMP (0.0f, CVAR_TO_FLOAT (rt_distortion_heathaze), 4.0f),
		.shockwaveScale = CLAMP (0.0f, CVAR_TO_FLOAT (rt_distortion_shockwave), 4.0f),
		.vortexScale = CLAMP (0.0f, CVAR_TO_FLOAT (rt_distortion_vortex), 4.0f),
		.chromaticScale = CLAMP (0.0f, CVAR_TO_FLOAT (rt_distortion_chromatic), 4.0f),
		.maxPixelOffset = CLAMP (0.0f, CVAR_TO_FLOAT (rt_distortion_max_offset), 64.0f),
		.quality = (uint32_t)CLAMP (0, CVAR_TO_INT32 (rt_distortion_quality), 2),
	};
}

static QrPostEffectsMotionBlurParams GL_BuildMotionBlurParams (void)
{
	return (QrPostEffectsMotionBlurParams){
		.isActive = CVAR_TO_BOOL (rt_motionblur),
		.intensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_motionblur_intensity), 2.0f),
		.cameraMotionScale = CLAMP (0.0f, CVAR_TO_FLOAT (rt_motionblur_camera), 1.0f),
		.maxBlurRadiusPx = CLAMP (0.0f, CVAR_TO_FLOAT (rt_motionblur_max_radius), 64.0f),
		.sampleCount = (uint32_t)CLAMP (4, CVAR_TO_INT32 (rt_motionblur_samples), 16),
		.blurFirstPersonWeapon = CVAR_TO_BOOL (rt_motionblur_weapon),
	};
}

static float GL_SrgbToLinear (float c)
{
	const float s = CLAMP (0.0f, c, 1.0f);
	return (s <= 0.04045f) ? (s / 12.92f) : powf ((s + 0.055f) / 1.055f, 2.4f);
}

static QrFloat3D GL_GetLinearAcidTint (void)
{
	float acid_rgb[3];
	RT_GetAcidColor (acid_rgb);
	return (QrFloat3D){{
		GL_SrgbToLinear (acid_rgb[0]),
		GL_SrgbToLinear (acid_rgb[1]),
		GL_SrgbToLinear (acid_rgb[2]),
	}};
}

static QrPostEffectsScreenLiquidsParams GL_BuildScreenLiquidsParams (qboolean frozen)
{
	QrScreenLiquidsFlags flags = 0u;
	if (frozen)
		flags |= QR_SCREEN_LIQUIDS_FROZEN_BIT;
	if (rt_lavaeffects || M_ForcedUnderwater ())
		flags |= QR_SCREEN_LIQUIDS_IGNORE_CAMERA_MEDIA_BIT;

	return (QrPostEffectsScreenLiquidsParams){
		.waterEnabled = CVAR_TO_BOOL (rt_waterdrops) ? QR_TRUE : QR_FALSE,
		.waterIntensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_waterdrops_intensity), 2.0f),
		.waterDuration = CLAMP (1.0f, CVAR_TO_FLOAT (rt_waterdrops_duration), 12.0f),
		.waterDensity = CLAMP (0.25f, CVAR_TO_FLOAT (rt_waterdrops_density), 2.0f),
		.waterTint = (QrFloat3D){{1.0f, 1.0f, 1.0f}},

		.bloodEnabled = CVAR_TO_BOOL (rt_blooddrops) ? QR_TRUE : QR_FALSE,
		.bloodIntensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_blooddrops_intensity), 2.0f),
		.bloodDuration = CLAMP (1.0f, CVAR_TO_FLOAT (rt_blooddrops_duration), 24.0f),
		.bloodDensity = CLAMP (0.25f, CVAR_TO_FLOAT (rt_blooddrops_density), 2.0f),
		.bloodTint = (QrFloat3D){{0.85f, 0.032f, 0.018f}},

		.acidEnabled = CVAR_TO_BOOL (rt_aciddrops) ? QR_TRUE : QR_FALSE,
		.acidIntensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_aciddrops_intensity), 2.0f),
		.acidDuration = CLAMP (1.0f, CVAR_TO_FLOAT (rt_aciddrops_duration), 12.0f),
		.acidHitDuration = CLAMP (0.25f, CVAR_TO_FLOAT (rt_aciddrops_hit_duration), 6.0f),
		.acidDensity = CLAMP (0.25f, CVAR_TO_FLOAT (rt_aciddrops_density), 2.0f),
		.acidTint = GL_GetLinearAcidTint (),

		.flags = flags,
	};
}

static const QrPostEffectsScreenLiquidsParams *GL_ResolveScreenLiquidsPostEffect (
	QrPostEffectsScreenLiquidsParams *storage, qboolean frozen)
{
	if (cl.intermission)
		return NULL;
	*storage = GL_BuildScreenLiquidsParams (frozen);
	return storage;
}

static void GL_ResolveColorTintEffect (QrPostEffectColorTint *tint_effect)
{
	static const QrPostEffectColorTint tint_quad = {
		.isActive = true,
		.transitionDurationIn = 1.0f,
		.transitionDurationOut = 1.0f,
		.intensity = 4.0f,
		.color = {0.25f, 0.0f, 1.0f},
	};
	static const QrPostEffectColorTint tint_invuln = {
		.isActive = true,
		.transitionDurationIn = 1.0f,
		.transitionDurationOut = 1.0f,
		.intensity = 4.0f,
		.color = {1.0f, 0.0f, 0.0f},
	};
	static const QrPostEffectColorTint tint_lava = {
		.isActive = true,
		.transitionDurationIn = 0.05f,
		.transitionDurationOut = 0.5f,
		.intensity = 10.0f,
		.color = {1.0f, 0.1f, 0.0f},
	};
	static qmodel_t *prev_tint_world = NULL;
	static double    prev_tint_cl_time = 0.0;
	const double     cl_time_sec = (double)cl.time;
	if (prev_tint_world != cl.worldmodel || cl_time_sec + 0.1 < prev_tint_cl_time)
	{
		*tint_effect = (QrPostEffectColorTint){0};
	}
	prev_tint_world = cl.worldmodel;
	prev_tint_cl_time = cl_time_sec;

	tint_effect->isActive = false;
	if (cl.stats[STAT_HEALTH] > 0)
	{
		if (cl.items & IT_QUAD) *tint_effect = tint_quad;
		else if (cl.items & IT_INVULNERABILITY) *tint_effect = tint_invuln;
		else if (rt_lavaeffects) *tint_effect = tint_lava;
	}
}

/*
=================
GL_BuildEndRenderingSnapshot
=================
*/
static float VID_EffectiveRayLength (void)
{
	if (!cl.worldmodel)
		return 10000.0f;

	const float dx = cl.worldmodel->maxs[0] - cl.worldmodel->mins[0];
	const float dy = cl.worldmodel->maxs[1] - cl.worldmodel->mins[1];
	const float dz = cl.worldmodel->maxs[2] - cl.worldmodel->mins[2];
	const float diag = sqrtf (dx * dx + dy * dy + dz * dz);
	return q_max (10000.0f, diag * 2.5f);
}

static void RT_FillIdTech8Illumination (QrDrawFrameIlluminationParams *p)
{
	p->idTech8Configured = QR_TRUE;
	p->lightGridEnabled = CVAR_TO_BOOL (rt_light_grid) ? 1u : 0u;
	p->lightVolumeEnabled = CVAR_TO_BOOL (rt_light_volume) ? 1u : 0u;
	p->lightVolumeWeight = CLAMP (0.0f, CVAR_TO_FLOAT (rt_light_volume_weight), 1.0f);
	p->lightVolumeRays = (uint32_t)CLAMP (16.0f, CVAR_TO_FLOAT (rt_light_volume_rays), 64.0f);
	RT_LightVolumeLocalFill (p);
	p->radianceCacheEnabled = CVAR_TO_BOOL (rt_radiance_cache) ? 1u : 0u;
	p->radianceCacheCellSize = CLAMP (1.0f, CVAR_TO_FLOAT (rt_radiance_cache_cell), 256.0f);
	p->radianceCacheLodDistance = CLAMP (64.0f, CVAR_TO_FLOAT (rt_radiance_cache_lod), 65536.0f);
	p->radianceCacheAge = CLAMP (0.0f, CVAR_TO_FLOAT (rt_radiance_cache_age), 600.0f);
	p->radianceCacheSplitEnabled = CVAR_TO_BOOL (rt_radiance_cache_split) ? 1u : 0u;
	p->restirGiEnabled = CVAR_TO_BOOL (rt_restir_gi) ? 1u : 0u;
	p->finalGatherEnabled = CVAR_TO_BOOL (rt_final_gather) ? 1u : 0u;
	p->finalGatherQuality = (uint32_t)CLAMP (0, CVAR_TO_INT32 (rt_final_gather_quality), 1);
	p->ssdoEnabled = CVAR_TO_BOOL (rt_ssdo) ? 1u : 0u;
	p->ssdoStrength = CLAMP (0.0f, CVAR_TO_FLOAT (rt_ssdo_strength), 4.0f);
	p->ssdoRadius = CLAMP (0.0f, CVAR_TO_FLOAT (rt_ssdo_radius), 128.0f);
	p->asyncComputeEnabled = CVAR_TO_BOOL (rt_async_compute) ? 1u : 0u;
	p->transparencyFroxelEnabled = (uint32_t)CLAMP (0, CVAR_TO_INT32 (rt_transparency_froxel), 2);
	p->transparencyFroxelQuality = (uint32_t)CLAMP (0, CVAR_TO_INT32 (rt_transparency_froxel_quality), 2);
	p->transparencyFroxelBlend = CLAMP (0.0f, CVAR_TO_FLOAT (rt_transparency_froxel_blend), 1.0f);
}

static uint32_t GL_ResolveStatsDebugDrawFlags (uint32_t base_flags)
{
	uint32_t flags = base_flags | QR_DEBUG_DRAW_Q2RTX_CORE_BIT;
	if ((RT_StatsEnabled () && RT_StatsActiveTab () == RT_STATS_TAB_RAYS_WORLD) || RT_StatsRecording ())
		flags |= QR_DEBUG_DRAW_STATS_BIT;
	if (RT_StatsEnabled () || rt_bench_active)
		flags |= QR_DEBUG_DRAW_PASS_STATS_BIT;
	return flags;
}

static gl_draw_frame_snapshot_t *GL_BuildEndRenderingSnapshot (void)
{
	const QrExtent2D winsize = {.width = vid.width, .height = vid.height};

	QrDrawFrameRenderResolutionParams resolution_params = {0};
	ResolutionToQray (&resolution_params, winsize);
	UpscaleCvarsToQray (&resolution_params);

	// Single- vs double-sample NEE in the direct pass. The estimator divides by
	// the count, so both values are unbiased; the range cannot go above 2 because
	// a third sample's RNG salt would collide with the sun disk stream.
	const uint32_t nee_samples = (CVAR_TO_FLOAT (rt_nee_samples) < 1.5f) ? 1u : 2u;

	// Q2RTX-style global illumination level (pt_num_bounce_rays): 0 disables the
	// indirect pass, 1 mirrors the historical single-bounce behavior and 2 adds a
	// second indirect bounce.
	const float gi_level = CLAMP (0.0f, CVAR_TO_FLOAT (rt_gi_level), 2.0f);

	QrDrawFrameIlluminationParams illum_params = {
	    .maxBounceShadows = CVAR_TO_UINT32 (rt_shadowrays),
		// The level alone decides the bounce count, like Q2RTX pt_num_bounce_rays.
		// rt_indir2bounces is kept for config compatibility but no longer forces the
		// second bounce on at every level, which made medium and high identical.
		.enableSecondBounceForIndirect = (gi_level >= 1.5f),
		.cellWorldSize = METRIC_TO_QUAKEUNIT(2.0f),
		.directDiffuseSensitivityToChange = CVAR_TO_FLOAT (rt_sensit_dir),
		.indirectDiffuseSensitivityToChange = CVAR_TO_FLOAT (rt_sensit_indir),
		.specularSensitivityToChange = CVAR_TO_FLOAT (rt_sensit_spec),
		.polygonalLightSpotlightFactor = 2.0f,
		.q2DepthGradMode = CVAR_TO_UINT32 (rt_q2_depthgrad) != 0,
		.reflRefrEarlyOut = CVAR_TO_BOOL (rt_reflrefr_earlyout),
		.neeLightSamples = nee_samples,
		.restirEnabled = CVAR_TO_BOOL (rt_restir) ? 1u : 0u,
		.restirCandidates = (uint32_t)CLAMP (1.0f, CVAR_TO_FLOAT (rt_restir_candidates), 64.0f),
		.giBounceRays = gi_level,
		// Q2RTX pt_sun_bounce_range / sun_bounce: how far the sun reaches into an
		// indirect bounce (game units, 0 turns indirect sunlight off) and a
		// multiplier on what it delivers there. Both only affect the indirect
		// pass, and the shadow ray a bounce casts for the sun is skipped once the
		// distance falloff is zero.
		.sunBounceRange = CVAR_TO_FLOAT (rt_sky_sun_bounce_range),
		.sunBounceScale = CVAR_TO_FLOAT (rt_sky_sun_bounce_scale),
		.denoiserEnabled = CVAR_TO_BOOL (rt_denoiser),
		// Q2RTX writes 2 through its "textures" toggle (flt_fixed_albedo ~1),
		// so the unchecked state uses the same flat albedo value.
		.fixedAlbedo = CVAR_TO_BOOL (rt_no_textures) ? 2.0f : 0.0f,
		.lightUniqueIdIgnoreFirstPersonViewerShadows = NULL,
	};
	RT_FillIdTech8Illumination (&illum_params);

	QrDrawFrameBloomParams bloom_params = {
		.bloomIntensity = 0.0f,
		.inputThreshold = 0.0f,
		.bloomEmissionMultiplier = CVAR_TO_FLOAT (rt_bloom_emis_mult),
	};

	// Exposure bias is in EV and darkens the image when negative; contrast blends
	// the adaptive tone curve with Reinhard (Q2RTX tm_exposure_bias / tm_reinhard).
	QrDrawFrameTonemappingParams tonemap_params = {
		.minLogLuminance = CVAR_TO_FLOAT (rt_tonemap_min_log),
		.maxLogLuminance = CVAR_TO_FLOAT (rt_tonemap_max_log),
		.luminanceWhitePoint = CVAR_TO_FLOAT (rt_tonemap_white),
		.exposureBias = CLAMP (-3.0f, CVAR_TO_FLOAT (rt_exposure_bias), 3.0f),
		.tonemapPower = CLAMP (0.0f, CVAR_TO_FLOAT (rt_tonemap_power), 1.0f),
		.highlightDesaturation = CLAMP (0.0f, CVAR_TO_FLOAT (rt_tonemap_desat), 1.0f),
		.chromaPreservation = CLAMP (0.0f, CVAR_TO_FLOAT (rt_tonemap_chroma), 1.0f),
		.exposureSpeedUp = CVAR_TO_FLOAT (rt_exposure_speed_up),
		.exposureSpeedDown = CVAR_TO_FLOAT (rt_exposure_speed_down),
		.exposureLowPercentile = CVAR_TO_FLOAT (rt_exposure_low_percentile),
		.exposureHighPercentile = CVAR_TO_FLOAT (rt_exposure_high_percentile),
		.minAdaptedLuminance = CVAR_TO_FLOAT (rt_exposure_min_luminance),
		.maxAdaptedLuminance = CVAR_TO_FLOAT (rt_exposure_max_luminance),
		.tonemapType = (uint32_t)CLAMP (0, CVAR_TO_INT32 (rt_tonemap), (int32_t)QR_TONEMAP_MODE_MAX),
	};

	vec3_t water_color;
	vec3_t acid_color;

	RT_GetWaterColor (water_color);
	RT_GetAcidColor (acid_color);

	// a zero or a hostile value here would poison the refraction of every glass
	// surface with a division by zero, so the uniform gets a sane index
	float refr_glass = CVAR_TO_FLOAT (rt_refr_glass);

	if (!(refr_glass >= 1.0f))
		refr_glass = 1.0f;
	else if (refr_glass > 5.0f)
		refr_glass = 5.0f;

	QrDrawFrameReflectRefractParams refl_refr_params = {
		.maxReflectRefractDepth = CVAR_TO_UINT32 (rt_reflrefr_depth),
		.typeOfMediaAroundCamera = rt_cameramedia,
		.indexOfRefractionGlass = refr_glass,
		.indexOfRefractionWater = CVAR_TO_FLOAT (rt_refr_water),
		.waterWaveSpeed = METRIC_TO_QUAKEUNIT (CVAR_TO_FLOAT (rt_water_speed)),
		.waterWaveNormalStrength = CVAR_TO_FLOAT (rt_water_normstren),
		.turbWarpStrength = CVAR_TO_FLOAT (rt_turb_warp),
		.waterColor = RT_VEC3 (water_color),
		.acidColor = RT_VEC3 (acid_color),
		.waterWaveTextureDerivativesMultiplier = CVAR_TO_FLOAT (rt_water_normsharp),
		.waterTextureAreaScale = METRIC_TO_QUAKEUNIT (CVAR_TO_FLOAT (rt_water_scale)),
		.portalNormalTwirl = CVAR_TO_BOOL (rt_portal_twirl),
		.glassShadows = CVAR_TO_BOOL (rt_glass_shadows),
		.glassDenoise = CVAR_TO_BOOL (rt_glass_denoise),
		.glassParticles = CVAR_TO_BOOL (rt_glass_particles),
	};
	// because 1 quake unit is not 1 meter
	refl_refr_params.waterColor.data[0] = powf (refl_refr_params.waterColor.data[0], 1.0f / METRIC_TO_QUAKEUNIT (1.0f));
	refl_refr_params.waterColor.data[1] = powf (refl_refr_params.waterColor.data[1], 1.0f / METRIC_TO_QUAKEUNIT (1.0f));
	refl_refr_params.waterColor.data[2] = powf (refl_refr_params.waterColor.data[2], 1.0f / METRIC_TO_QUAKEUNIT (1.0f));
	refl_refr_params.acidColor.data[0] = powf (refl_refr_params.acidColor.data[0], 1.0f / METRIC_TO_QUAKEUNIT (1.0f));
	refl_refr_params.acidColor.data[1] = powf (refl_refr_params.acidColor.data[1], 1.0f / METRIC_TO_QUAKEUNIT (1.0f));
	refl_refr_params.acidColor.data[2] = powf (refl_refr_params.acidColor.data[2], 1.0f / METRIC_TO_QUAKEUNIT (1.0f));


	float skyMult = 1.0f / CLAMP (0.02f, RT_Luminance (skyflatcolor), 1.0f);
	skyMult *= CVAR_TO_FLOAT (rt_sky);

	const float skyBrightness = RT_SKY_RADIANCE_SCALE * CVAR_TO_FLOAT (rt_sky_brightness) * CVAR_TO_FLOAT (rt_brightness);

	const qboolean materials_only = CVAR_TO_BOOL (rt_materials_only);

	const int usePhysicalSky = CVAR_TO_BOOL (rt_physical_sky) != 0;

	vec3_t sky_base_color;

	if (usePhysicalSky)
	{
		// The procedural sky is a flat color and nothing else, so it is given
		// exactly the color it is set to; skyBrightness reaches it once, as the
		// multiplier the shader paints the whole sky with.
		RT_GetSkyColor (sky_base_color);
	}
	else
	{
		VectorCopy (skyflatcolor, sky_base_color);
	}

	if (materials_only)
	{
		sky_base_color[0] = sky_base_color[1] = sky_base_color[2] = 0.0f;
	}

	vec3_t sun_tint;
	RT_GetSunColor (sun_tint);
	vec3_t sun_disc_color;
	VectorScale (sun_tint, CVAR_TO_FLOAT (rt_sky_sun_disc), sun_disc_color);

	vec3_t celestial_sun_dir, celestial_moon_dir;
	float  celestial_rot_rad = 0.0f;
	RT_ComputeCelestialFrame (cl.time, celestial_sun_dir, celestial_moon_dir, &celestial_rot_rad);

	QrDrawFrameSkyParams sky_params = {
		.skyType = CVAR_TO_BOOL (r_fastsky) ? QR_SKY_TYPE_COLOR
		         : usePhysicalSky ? QR_SKY_TYPE_PROCEDURAL
		         : QR_SKY_TYPE_RASTERIZED_GEOMETRY,
		.skyColorDefault = RT_VEC3 (sky_base_color),
		.sunDiscColor = RT_VEC3 (sun_disc_color),
		.sunDiscSize = CVAR_TO_FLOAT (rt_sky_sun_size),
		.skyColorMultiplier = materials_only ? 0.0f : (usePhysicalSky ? skyBrightness : skyMult * skyBrightness),
		// The procedural sky has no tint strength any more -- its color is its
		// own -- so the slot carries the opacity the clouds are composited with
		// instead (rt_sky_clouds_alpha); see QrDrawFrameSkyParams.
		.skyColorSaturation = CVAR_TO_FLOAT (rt_sky_clouds_alpha),
		.skyAmbientLod = CVAR_TO_FLOAT (rt_sky_ambient_lod),
		.skyLightMultiplier = CVAR_TO_FLOAT (rt_sky_light_mult),
		.skyNee = CVAR_TO_FLOAT (rt_sky_nee) > 0.0f,
		.skyViewerPosition = RT_VEC3 (r_origin),
		// The shafts are the light of the procedural sky scattered through the air:
		// with the classic sky (rt_physical_sky 0) there is no sun to scatter and
		// no shafts, whatever rt_sky_godrays says.
		.godRaysEnabled = CVAR_TO_BOOL (rt_sky_godrays),
		.godRaysIntensity = CVAR_TO_FLOAT (rt_sky_godrays_intensity),
		.godRaysQuality = CVAR_TO_UINT32 (rt_sky_godrays_quality),
		.godRaysFromSkyTexture = 0,
		.godRaysSkyDirection = {{0.0f, 0.0f, 0.0f}},
		.godRaysSkyColor = {{0.0f, 0.0f, 0.0f}},
	};
	GL_PopulateSkyLightShaftParams (&sky_params, materials_only);

	if (usePhysicalSky)
	{
		GL_PopulatePhysicalSkyParams (&sky_params, materials_only, celestial_sun_dir,
		                              celestial_moon_dir, sun_tint, celestial_rot_rad);
	}
	else if (!CVAR_TO_BOOL (r_fastsky))
	{
		vec3_t brightest_dir, brightest_color;

		// A classic sky is a picture drawn from the skybox: the shafts follow the
		// brightest spot of that picture above rt_sky_godrays_sky_threshold, dressed
		// as the sun, whatever rt_physical_sun says about the level's sunlight. The
		// lookup behind it is done at load time.
		if (Sky_GetBrightestPoint (cl.time, brightest_dir, brightest_color))
		{
			RT_FIXUP_LIGHT_INTENSITY (brightest_color, true);
			VectorScale (brightest_color, RT_SUN_LIGHT_INTENSITY_SCALE, brightest_color);
			VectorScale (brightest_color, RT_SKY_RADIANCE_SCALE * CLAMP (0.0f, CVAR_TO_FLOAT (rt_sky_brightness), 10.0f), brightest_color);

			sky_params.godRaysFromSkyTexture = 1;
			RT_VEC3_SET (sky_params.godRaysSkyDirection.data, brightest_dir[0], brightest_dir[1], brightest_dir[2]);
			RT_VEC3_SET (sky_params.godRaysSkyColor.data, brightest_color[0], brightest_color[1], brightest_color[2]);
		}
	}

	vec3_t    volume_light_color;
	QrFloat3D volume_light_dir;
	GL_ResolveVolumetricSkySource (usePhysicalSky, celestial_sun_dir, celestial_moon_dir,
	                               volume_light_color, &volume_light_dir);

	VectorScale (volume_light_color, CVAR_TO_FLOAT (rt_volume_lintensity) * CVAR_TO_FLOAT (rt_brightness), volume_light_color);
	RT_APPLY_LIGHT_TINT (volume_light_color);

	vec3_t volume_ambient_color;
	VectorScale (skyflatcolor, CVAR_TO_FLOAT (rt_volume_ambient) * CVAR_TO_FLOAT (rt_brightness), volume_ambient_color);
	RT_APPLY_LIGHT_TINT (volume_ambient_color);

	if (materials_only)
	{
		volume_light_color[0] = volume_light_color[1] = volume_light_color[2] = 0.0f;
		volume_ambient_color[0] = volume_ambient_color[1] = volume_ambient_color[2] = 0.0f;
	}

	QrDrawFrameVolumetricParams volumetric_params = {
		.volumetricFar = CVAR_TO_FLOAT (rt_volume_far),
		.ambientColor = RT_VEC3 (volume_ambient_color),
		.scaterring = materials_only ? 0.0f : CVAR_TO_FLOAT (rt_volume_scatter),
		.sourceColor = RT_VEC3 (volume_light_color),
		.sourceDirection = volume_light_dir,
		.sourceAssymetry = CVAR_TO_FLOAT (rt_volume_lassymetry),
	};
	GL_ApplyLightShaftVolumetricOverrides (&volumetric_params, materials_only);

	QrDrawFrameTexturesParams texture_params = {
		.dynamicSamplerFilter = CVAR_TO_INT32 (vid_filter) == 1 ? QR_SAMPLER_FILTER_NEAREST : QR_SAMPLER_FILTER_LINEAR,
		.normalMapStrength = CVAR_TO_FLOAT (rt_normalmap_stren),
		.emissionMapBoost = CVAR_TO_FLOAT (rt_emis_mapboost) * CVAR_TO_FLOAT (rt_emis_light_intensity),
		.emissionMaxScreenColor = CVAR_TO_FLOAT (rt_emis_maxscrcolor),
		.emissionSharpMask = CVAR_TO_FLOAT (rt_emis_sharpmask),
		.talSelfLitOffset = CVAR_TO_FLOAT (rt_tal_selflit),
		.minRoughness = CVAR_TO_FLOAT (rt_roughmin),
		.emissionBlendMode = CVAR_TO_UINT32 (rt_emis_blend),
		.emissionBlendStrength = CVAR_TO_FLOAT (rt_emis_blendstr),
	};

	for (int i = 0; i < MAX_LIGHTSTYLES; i++)
		texture_params.lightStyleScales[i] = (float)d_lightstylevalue[i] * (1.0f / 256.0f);

	VID_ApplyTextureFilterParams (&texture_params);

	// Classic level fog: the worldspawn "fog" key and the `fog` console
	// command, which Arcane Dimensions also uses to drive its dynamic fog. The
	// color is passed as it is, without an sRGB decoding, the same way the
	// classic renderer blended it into the framebuffer and the same way
	// Sky_DrawSky above hands it to the sky. The density is divided by the 64
	// the classic renderer scaled it with, so that a density of 0.05, a
	// mid-range value for the shipped maps, fades the far plane into the fog
	// instead of everything. A density of 0 draws no level fog.
	float level_fog_color[4];
	Fog_GetColor (level_fog_color);

	const qboolean level_fog_active = Fog_Enabled () && Fog_GetDensity () > 0;

	QrDrawFrameLevelFogParams level_fog_params = {
		.color = RT_VEC3 (level_fog_color),
		.density = (level_fog_active && !materials_only) ? Fog_GetDensity () / 64.0f : 0.0f,
		.skyBlend = (level_fog_active && !materials_only) ? skyfog : 0.0f,
	};

	static QrPostEffectColorTint tint_effect = {0}; // static, so prev state's transition durations are preserved
	GL_ResolveColorTintEffect (&tint_effect);
	rt_dmg_inthisframe = false;

	QrPostEffectsBloomParams bloom_effect = GL_BuildBloomPostParams ();

	const qboolean show_near_dof =
		!cl.intermission && CVAR_TO_BOOL (r_drawviewmodel) && cl.stats[STAT_HEALTH] > 0;
	QrPostEffectsNearDofParams near_dof_effect = GL_BuildNearDofParams (show_near_dof);

	static QrPostEffectsSharpenParams sharpen_effect = {0};
	sharpen_effect.strength = CLAMP (0.0f, CVAR_TO_FLOAT (rt_sharpen_strength), 1.0f);
	sharpen_effect.isActive = sharpen_effect.strength > 0.0f;

	const float suit_feedback = (cl.stats[STAT_HEALTH] > 0) ? rt_ef_suit_pulse : 0.0f;
	QrPostEffectsGameplayFeedback feedback_effect = GL_BuildGameplayFeedback (suit_feedback);

	QrPostEffectsVignetteParams vignette_effect = {
		.intensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_vignette) + suit_feedback * 0.25f, 1.0f),
		.start = CLAMP (0.0f, CVAR_TO_FLOAT (rt_vignette_start), 0.99f),
		.end = CLAMP (0.01f, CVAR_TO_FLOAT (rt_vignette_end), 2.0f),
		.roundness = CLAMP (0.0f, CVAR_TO_FLOAT (rt_vignette_roundness), 1.0f),
	};

	QrPostEffectsFilmGrainParams filmgrain_effect = {
		.intensity = CLAMP (0.0f, CVAR_TO_FLOAT (rt_filmgrain), 1.0f),
		.size = CLAMP (0.25f, CVAR_TO_FLOAT (rt_filmgrain_size), 8.0f),
	};

	QrPostEffectRadialBlur radial_effect = {
		.isActive = (cl.items & (IT_QUAD | IT_INVULNERABILITY)) && cl.stats[STAT_HEALTH] > 0,
		.transitionDurationIn = 1.0f,
		.transitionDurationOut = 2.0f,
	};

	QrPostEffectWaves waves_effect = {
		.isActive = rt_cameramedia != QR_MEDIA_TYPE_VACUUM,
		.transitionDurationIn = 0.1f,
		.transitionDurationOut = 0.75f,
		.amplitude = CVAR_TO_FLOAT (rt_ef_waves_stren) * 0.01f,
		.speed = 1.0f,
		.xMultiplier = 0.5f,
	};

	QrPostEffectChromaticAberration chromatic_aberration_effect = GL_BuildChromaticAberrationParams ();
	QrPostEffectsColorGradingParams color_grading_effect = GL_BuildColorGradingParams ();
	QrPostEffectsDistortionParams distortion_effect = GL_BuildDistortionParams ();
	QrPostEffectsMotionBlurParams motion_blur_effect = GL_BuildMotionBlurParams ();
	QrPostEffectsScreenLiquidsParams screen_liquids_effect;

	QrDrawFrameDebugParams debug_params = {
		.drawFlags = GL_ResolveStatsDebugDrawFlags (CVAR_TO_UINT32 (rt_debugflags)),
	};

	const float ray_length = VID_EffectiveRayLength ();
	float cameranear = GL_GetCameraNear (DEG2RAD (r_fovx), DEG2RAD (r_fovy));
	float camerafar = q_max (GL_GetCameraFar (), ray_length);

	// Photocam and observer can freeze the world clock; keep a
	// continuous render clock synced to cl.time on map changes and advance it
	// monotonically only when unfrozen so toggling pause never teleports clouds.
	static rt_render_clock_t rt_render_clock = {0};
	const qboolean           held_clock = RT_RenderClockHeld (cl.paused, PhotoCam_Frozen (), Observer_Frozen ()) != 0;
	const double             frame_time = RT_RenderClockStep (
		&rt_render_clock, cl.worldmodel, (double)cl.time, (uint32_t)SDL_GetTicks (), held_clock);

	QrDrawFrameInfo info = {
		.worldUpVector = {0, 0, 1},
		.fovYRadians = DEG2RAD (r_fovy),
		.cameraNear = cameranear,
		.cameraFar = camerafar,
		.rayLength = ray_length,
		.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_WORLD_1_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT,
		.disableRayTracedGeometry = false,
		.disableRasterization = false,
		.currentTime = frame_time,
		.disableEyeAdaptation = false,
		.forceAntiFirefly = CVAR_TO_BOOL (rt_antifirefly),
		.pRenderResolutionParams = &resolution_params,
		.pIlluminationParams = &illum_params,
		.pVolumetricParams = &volumetric_params,
		.pBloomParams = &bloom_params,
		.pTonemappingParams = &tonemap_params,
		.pReflectRefractParams = &refl_refr_params,
		.pSkyParams = &sky_params,
		.pTexturesParams = &texture_params,
		.pLevelFogParams = &level_fog_params,
		.postEffectParams =
			{
				.pChromaticAberration = &chromatic_aberration_effect,
				.pWaves = (CVAR_TO_INT32(r_waterwarp) == 1) ? &waves_effect : NULL,
				.pColorTint = cl.intermission ? NULL : &tint_effect,
				.pRadialBlur = cl.intermission ? NULL : &radial_effect,
				.pBloom = &bloom_effect,
				.pNearDof = show_near_dof ? &near_dof_effect : NULL,
				.pSharpen = &sharpen_effect,
				.pVignette = &vignette_effect,
				.pFilmGrain = &filmgrain_effect,
				.localExposure = CLAMP (0.0f, CVAR_TO_FLOAT (rt_local_exposure), 1.0f),
				.pGameplayFeedback = cl.intermission ? NULL : &feedback_effect,
				.pColorGrading = &color_grading_effect,
				.pDistortion = &distortion_effect,
				.pMotionBlur = &motion_blur_effect,
				.pScreenLiquids = GL_ResolveScreenLiquidsPostEffect (&screen_liquids_effect, held_clock),
			},
		.pDebugParams = &debug_params,
		.renderUiOnly = RT_ShouldRenderUiOnly (cl.worldmodel != NULL, cls.signon == SIGNONS),
		.enableCpuProfiling = RT_StatsEnabled () || rt_bench_active,
	};
	memcpy (info.view, vulkan_globals.view_matrix, 16 * sizeof(float));

	return GL_CreateDrawFrameSnapshot (&info);
}

gl_end_rendering_context_t *GL_CreateEndRenderingContext (void)
{
	gl_end_rendering_context_t *context = Mem_Alloc (sizeof (*context));
	memset (context, 0, sizeof (*context));
	return context;
}

void GL_CaptureEndRenderingSnapshot (gl_end_rendering_context_t *context)
{
	assert (context != NULL);
	assert (context->snapshot == NULL);
	context->snapshot = GL_BuildEndRenderingSnapshot ();
}

static void GL_EndRenderingTask (end_rendering_parms_t *parms)
{
	Atomic_StoreUInt32 (&rt_end_task_running, 1);

	if (parms->delay_ms > 0)
		SDL_Delay (parms->delay_ms);

	assert (parms->context != NULL);
	gl_draw_frame_snapshot_t *snapshot = parms->context->snapshot;
	assert (snapshot != NULL);

	VID_SubmitPendingScreenshot ();

	QR_CHECK (qrSetSmokeRenderMode (vulkan_globals.instance, snapshot->smoke_render_mode));
	QR_CHECK (qrSetFrameGeneration (vulkan_globals.instance, &snapshot->frame_generation));

	double prof_start = RT_Prof_Begin ();
	QrResult r = qrDrawFrame (vulkan_globals.instance, &snapshot->info);
	QR_CHECK (r);

	if (parms->serial != 0)
	{
		QrFrameStats            stats = {0};
		QrIdTech8GpuTimings     id8 = {0};
		QrComposePostGpuTimings cp = {0};
		const qboolean stats_valid = (r == QR_SUCCESS && snapshot->info.enableCpuProfiling) &&
		                             qrGetFrameStatsEx (vulkan_globals.instance, &stats) == QR_SUCCESS && stats.cpuTimingValid;
		const qboolean id8_valid = stats_valid && qrGetIdTech8GpuTimings (vulkan_globals.instance, &id8) == QR_SUCCESS;
		const qboolean cp_valid = stats_valid && qrGetComposePostGpuTimings (vulkan_globals.instance, &cp) == QR_SUCCESS;

		RT_Prof_EndTaskRecord (parms->serial, prof_start, stats_valid ? &stats : NULL,
		                       id8_valid ? &id8 : NULL, cp_valid ? &cp : NULL);
	}
	else
	{
		RT_Prof_End (RT_PROF_DRAWFRAME, prof_start);
		if (r == QR_SUCCESS && snapshot->info.enableCpuProfiling)
			RT_Prof_RecordRenderer ();
	}

	Mem_Free (snapshot);
	Mem_Free (parms->context);
	Atomic_StoreUInt32 (&rt_end_task_running, 0);
}

/*
=================
GL_EndRendering
=================
*/
task_handle_t GL_EndRendering (gl_end_rendering_context_t *context)
{
	assert (context != NULL);

	if (++rt_end_task_serial == 0)
		rt_end_task_serial = 1;
	rt_end_task_current_serial = rt_end_task_serial;

	qrProfilerSubmitAsync ();

	end_rendering_parms_t parms = {
		.serial = rt_end_task_current_serial,
		.delay_ms = (uint32_t)q_max (0.0f, CVAR_TO_FLOAT (rt_end_task_delay_ms)),
		.context = context,
	};
	return Task_AllocateAndAssignFunc ((task_func_t)GL_EndRenderingTask, &parms, sizeof (parms));
}

/*
=================
GL_WaitForDeviceIdle
=================
*/
void GL_WaitForDeviceIdle (void)
{
	assert(!Tasks_IsWorker());
	GL_SynchronizeEndRenderingTask ();
}

/*
=================
VID_Shutdown
=================
*/
void VID_Shutdown (void)
{
	if (vid_initialized)
	{
		Cursor_Shutdown ();

		if (vulkan_globals.instance != QR_NULL_HANDLE)
		{
			GL_SynchronizeEndRenderingTask ();
		    QR_GUI_Shutdown ();
		    qrProfilerShutdown ();
		    rt_prof_scopes_ready = false;
		    RT_MAT_Shutdown ();
		    RT_LIGHT_Shutdown ();
		    RT_WEAPONS_Shutdown ();
		    TexMgr_DrainDeferredMaterials (true);
		    QrResult r = qrDestroyInstance (vulkan_globals.instance);
			QR_CHECK (r);
			VID_CleanupReadbackBuffer ();

			Mem_Free (vulkan_globals.primary_cb_context.batch_indices);
			Mem_Free (vulkan_globals.primary_cb_context.batch_verts);
			for (int i = 0; i < CBX_NUM; i++)
			{
				Mem_Free (vulkan_globals.secondary_cb_contexts[i].batch_indices);
				Mem_Free (vulkan_globals.secondary_cb_contexts[i].batch_verts);
			}
			for (int i = 0; i < vulkan_globals.num_worker_cb_contexts; i++)
			{
				Mem_Free (vulkan_globals.worker_cb_contexts[i].batch_indices);
				Mem_Free (vulkan_globals.worker_cb_contexts[i].batch_verts);
				vulkan_globals.worker_cb_contexts[i].batch_indices = NULL;
				vulkan_globals.worker_cb_contexts[i].batch_verts = NULL;
			}
			vulkan_globals.num_worker_cb_contexts = 0;
		}

		SDL_QuitSubSystem (SDL_INIT_VIDEO);
		draw_context = NULL;
		PL_VID_Shutdown ();
	}
}

/*
===================================================================

MAIN WINDOW

===================================================================
*/

/*
================
ClearAllStates
================
*/
static void ClearAllStates (void)
{
	Key_ClearStates ();
	IN_ClearStates ();
}

//==========================================================================
//
//  COMMANDS
//
//==========================================================================

/*
=================
VID_DescribeCurrentMode_f
=================
*/
static void VID_DescribeCurrentMode_f (void)
{
	if (draw_context)
		Con_Printf (
			"%dx%dx%d %dHz %s\n", VID_GetCurrentWidth (), VID_GetCurrentHeight (), VID_GetCurrentBPP (), VID_GetCurrentRefreshRate (),
			VID_GetFullscreen () ? ((int)vid_fullscreen.value >= 2 ? "fullscreen exclusive" : "fullscreen") : "windowed");
}

/*
=================
VID_DescribeModes_f -- johnfitz -- changed formatting, and added refresh rates after each mode.
=================
*/
static void VID_DescribeModes_f (void)
{
	int i;
	int lastwidth, lastheight, count;

	lastwidth = lastheight = count = 0;

	for (i = 0; i < nummodes; i++)
	{
		if (lastwidth != modelist[i].width || lastheight != modelist[i].height)
		{
			if (count > 0)
				Con_SafePrintf ("\n");
			Con_SafePrintf ("   %4i x %4i : %i", modelist[i].width, modelist[i].height, modelist[i].refreshrate);
			lastwidth = modelist[i].width;
			lastheight = modelist[i].height;
			count++;
		}
	}
	Con_Printf ("\n%i modes\n", count);
}

//==========================================================================
//
//  INIT
//
//==========================================================================

/*
=================
VID_InitModelist
=================
*/
static void VID_InitModelist (void)
{
	const int sdlmodes = SDL_GetNumDisplayModes (0);
	int       i;

	modelist = Mem_Realloc (modelist, sizeof (vmode_t) * sdlmodes);
	nummodes = 0;
	for (i = 0; i < sdlmodes; i++)
	{
		SDL_DisplayMode mode;

		if (SDL_GetDisplayMode (0, i, &mode) == 0)
		{
			modelist[nummodes].width = mode.w;
			modelist[nummodes].height = mode.h;
			modelist[nummodes].refreshrate = mode.refresh_rate;
			nummodes++;
		}
	}
}

static void RT_SunPreset_f (cvar_t *var)
{
	const int preset = CLAMP (0, CVAR_TO_INT32 (rt_sky_sun_preset), 7);

	if (preset == 0)
	{
		return;
	}

	static const int presets[8][3] = {
		{0, 0, 0},
		{255, 214, 163},
		{255, 235, 200},
		{255, 246, 230},
		{255, 178, 92},
		{200, 216, 255},
		{168, 118, 218},
		{140, 180, 255},
	};

	Cvar_Set ("rt_sky_sun_color", va ("%d %d %d", presets[preset][0], presets[preset][1], presets[preset][2]));
}

extern atomic_uint32_t rt_require_static_submit;

static void RT_LightStylesChanged_f (cvar_t *var)
{
	(void)var;
	Atomic_StoreUInt32 (&rt_require_static_submit, true);
}

static void RT_BrushPersistentChanged_f (cvar_t *var)
{
	(void)var;
	Atomic_StoreUInt32 (&rt_require_static_submit, true);
}

static void RT_EmissiveLimitsChanged_f (cvar_t *var)
{
	(void)var;
	Atomic_StoreUInt32 (&rt_require_static_submit, true);
}

static void RT_DtalCollectChanged_f (cvar_t *var)
{
	(void)var;
	RT_DtalRequestRebuild ();
}

static void RT_DtalLodChanged_f (cvar_t *var)
{
	(void)var;
	RT_DtalLodRequestRebuild ();
}

// Both diagnostics run on the current map, so they do not wait for a map reload.
static void RT_WorldCensusChanged_f (cvar_t *var)
{
	(void)var;
	RT_WorldCensus ();
}

static QrFogVolume rt_fog_volumes[QR_MAX_FOG_VOLUMES];

static void RT_Fog_ParsePoint (const char *s, float *out)
{
	if (!strcmp (s, "here"))
	{
		VectorCopy (r_origin, out);
		return;
	}

	if (3 != sscanf (s, "%f,%f,%f", &out[0], &out[1], &out[2]))
	{
		Con_Printf ("invalid coordinates '%s'\n", s);
	}
}

static uint32_t RT_Fog_ParseSoftFace (const char *s)
{
	if (!strcmp (s, "xa")) return 1;
	if (!strcmp (s, "xb")) return 2;
	if (!strcmp (s, "ya")) return 3;
	if (!strcmp (s, "yb")) return 4;
	if (!strcmp (s, "za")) return 5;
	if (!strcmp (s, "zb")) return 6;
	return 0;
}

static const char *RT_Fog_SoftFaceName (uint32_t softface)
{
	static const char *names[] = {"none", "xa", "xb", "ya", "yb", "za", "zb"};
	if (softface > 6)
	{
		softface = 0;
	}
	return names[softface];
}

static void RT_Fog_PrintVolume (int index, const QrFogVolume *vol)
{
	Con_Printf ("fog -v %d -a %.2f,%.2f,%.2f -b %.2f,%.2f,%.2f -c %.2f,%.2f,%.2f -d %.0f -f %s\n",
	            index,
	            vol->pointA.data[0], vol->pointA.data[1], vol->pointA.data[2],
	            vol->pointB.data[0], vol->pointB.data[1], vol->pointB.data[2],
	            vol->color.data[0], vol->color.data[1], vol->color.data[2],
	            vol->halfExtinctionDistance,
	            RT_Fog_SoftFaceName (vol->softface));
}

static void RT_Fog_Cmd (void)
{
	const int argc = Cmd_Argc ();
	if (argc <= 1)
	{
		Con_Printf ("usage: fog -v <index> -a <x,y,z|here> -b <x,y,z|here> -c <r,g,b> -d <distance> -f <none|xa|xb|ya|yb|za|zb>\n");
		Con_Printf ("       fog <density> <r> <g> <b>                      set the level fog\n");
		return;
	}

	// The name is shared with the classic Quake fog command, which is also how
	// mods set fog at runtime ("fog <density> <r> <g> <b>", as Arcane
	// Dimensions does). Every option of the volume editor starts with a dash,
	// so a first argument that does not is left to the classic handler.
	if (Cmd_Argv (1)[0] != '-')
	{
		Fog_FogCommand_f ();
		return;
	}

	int          index = -1;
	QrFogVolume *vol   = NULL;

	for (int i = 1; i < argc; i++)
	{
		const char *arg = Cmd_Argv (i);

		if (!strcmp (arg, "-h"))
		{
			Con_Printf ("Set parameters of a Q2RTX-style fog volume.\n");
			return;
		}
		else if (!strcmp (arg, "-v") && i + 1 < argc)
		{
			index = atoi (Cmd_Argv (++i));
			if (index < 0 || index >= QR_MAX_FOG_VOLUMES)
			{
				Con_Printf ("invalid volume index '%d'\n", index);
				return;
			}
			vol = &rt_fog_volumes[index];
		}
		else if (!strcmp (arg, "-a") && i + 1 < argc)
		{
			if (!vol) goto no_volume;
			RT_Fog_ParsePoint (Cmd_Argv (++i), vol->pointA.data);
		}
		else if (!strcmp (arg, "-b") && i + 1 < argc)
		{
			if (!vol) goto no_volume;
			RT_Fog_ParsePoint (Cmd_Argv (++i), vol->pointB.data);
		}
		else if (!strcmp (arg, "-c") && i + 1 < argc)
		{
			if (!vol) goto no_volume;
			RT_Fog_ParsePoint (Cmd_Argv (++i), vol->color.data);
		}
		else if (!strcmp (arg, "-d") && i + 1 < argc)
		{
			if (!vol) goto no_volume;
			vol->halfExtinctionDistance = atof (Cmd_Argv (++i));
		}
		else if (!strcmp (arg, "-f") && i + 1 < argc)
		{
			if (!vol) goto no_volume;
			vol->softface = RT_Fog_ParseSoftFace (Cmd_Argv (++i));
		}
		else if (!strcmp (arg, "-p"))
		{
			if (!vol) goto no_volume;
			RT_Fog_PrintVolume (index, vol);
		}
		else if (!strcmp (arg, "-r"))
		{
			if (!vol) goto no_volume;
			memset (vol, 0, sizeof (*vol));
		}
		else if (!strcmp (arg, "-R"))
		{
			memset (rt_fog_volumes, 0, sizeof (rt_fog_volumes));
		}
		else
		{
			Con_Printf ("unknown fog option '%s'\n", arg);
			return;
		}
	}

	qrSetFogVolumes (vulkan_globals.instance, QR_MAX_FOG_VOLUMES, rt_fog_volumes);
	return;

no_volume:
	Con_Printf ("volume not specified\n");
}

static void RT_ParticleResolveCacheChanged_f (cvar_t *var)
{
	RT_PointClusterCacheSetEnabled (CVAR_TO_BOOL (*var));
}

/*
===================
VID_Init
===================
*/
void VID_Init (void)
{
	static char vid_center[] = "SDL_VIDEO_CENTERED=center";
	int         p, width, height, refreshrate;
	int         display_width, display_height, display_refreshrate;
	qboolean    fullscreen;
	const char *read_vars[] = {"vid_fullscreen",        "vid_width",    "vid_height", "vid_refreshrate", "vid_vsync",
	                           "vid_desktopfullscreen", "vid_borderless"};
#define num_readvars (sizeof (read_vars) / sizeof (read_vars[0]))

	Cvar_RegisterVariable (&vid_fullscreen);  // johnfitz
	Cvar_RegisterVariable (&vid_width);       // johnfitz
	Cvar_RegisterVariable (&vid_height);      // johnfitz
	Cvar_RegisterVariable (&vid_refreshrate); // johnfitz
	Cvar_RegisterVariable (&vid_vsync);       // johnfitz
	Cvar_SetCallback (&vid_vsync, VID_Vsync_f);
	Cvar_RegisterVariable (&vid_maxframelatency);
	Cvar_RegisterVariable (&vid_filter);
	Cvar_RegisterVariable (&vid_anisotropic);
	Cvar_RegisterVariable (&vid_trilinear);
	Cvar_RegisterVariable (&vid_desktopfullscreen); // QuakeSpasm
	Cvar_RegisterVariable (&vid_borderless);        // QuakeSpasm
	Cvar_RegisterVariable (&vid_palettize);

	Cvar_SetCallback (&vid_fullscreen, VID_Changed_f);
	Cvar_SetCallback (&vid_width, VID_Changed_f);
	Cvar_SetCallback (&vid_height, VID_Changed_f);
	Cvar_SetCallback (&vid_refreshrate, VID_Changed_f);
	Cvar_SetCallback (&vid_desktopfullscreen, VID_Changed_f);
	Cvar_SetCallback (&vid_borderless, VID_Changed_f);

	// RT
	{
		RT_ColorInit ();

#define CVAR_DEF_T(name, default_value) Cvar_RegisterVariable (&name);
		CVAR_DEF_LIST (CVAR_DEF_T)
#undef CVAR_DEF_T

		RT_LockCvar (&rt_enable_pvs);
		RT_LockCvar (&rt_nee_samples);
		/* Keep rt_restir, rt_restir_candidates, and rt_reflrefr_depth unlocked for menu/benchmark tuning. */

		Cvar_RegisterVariable (&rt_upload_trace);

		/* Legacy cluster list toggles are unlocked and default OFF while id Tech 8 Light Grid is active. */

		Cvar_SetROM ("rt_globallight_mult", "10");

		Cvar_RegisterVariable (&rt_light_report_filter);
		Cvar_RegisterVariable (&r_particles_overflow);

		Cvar_SetCallback (&rt_particle_resolve_cache, RT_ParticleResolveCacheChanged_f);
		RT_ParticleResolveCacheChanged_f (&rt_particle_resolve_cache);

		// The panels cvar is archived and used to hold any set of panels; the command
		// takes a level now, so a value left by the old form --- or typed by hand --- is
		// folded into the panels of the level it asks for as it is set.
		Cvar_SetCallback (&rt_stats_panels, RT_StatsPanelsFixup);

		// The color settings are read per light, so they watch their cvar instead of
		// comparing its string on every read. Registered after the cvars, which is
		// where VID_Init has them.
		for (size_t i = 0; i < countof (rt_colors); i++)
		{
			Cvar_SetCallback (rt_colors[i].cvar, RT_ColorChanged_f);
		}
	}

	Cvar_SetCallback (&rt_sky_sun_preset, RT_SunPreset_f);
	Cvar_SetCallback (&rt_sky_clouds_quality, VID_CloudsQuality_f);
	VID_CloudsQuality_f (&rt_sky_clouds_quality);
	Cvar_SetCallback (&rt_framegen, VID_FrameGen_f);
	Cvar_SetCallback (&rt_light_styles, RT_LightStylesChanged_f);
	Cvar_SetCallback (&rt_light_styles_reach, RT_LightStylesChanged_f);
	Cvar_SetCallback (&rt_brush_persistent, RT_BrushPersistentChanged_f);
	Cvar_SetCallback (&rt_alias_persistent, RT_BrushPersistentChanged_f);
	Cvar_SetCallback (&rt_dtal_minarea, RT_DtalCollectChanged_f);
	Cvar_SetCallback (&rt_dtal_maxpolys, RT_EmissiveLimitsChanged_f);
	Cvar_SetCallback (&rt_dtal_clearance, RT_EmissiveLimitsChanged_f);
	Cvar_SetCallback (&rt_dtal_groups, RT_EmissiveLimitsChanged_f);
	Cvar_SetCallback (&rt_dtal_spacing, RT_EmissiveLimitsChanged_f);
	Cvar_SetCallback (&rt_dtal_proxy, RT_DtalCollectChanged_f);
	Cvar_SetCallback (&rt_dtal_proxy_minarea, RT_DtalCollectChanged_f);
	Cvar_SetCallback (&rt_dtal_maxgroups, RT_DtalCollectChanged_f);
	Cvar_SetCallback (&rt_dtal_lod_start, RT_DtalLodChanged_f);
	Cvar_SetCallback (&rt_dtal_lod_screen, RT_DtalLodChanged_f);
	Cvar_SetCallback (&rt_dtal_lod_maxbands, RT_DtalLodChanged_f);
	Cvar_SetCallback (&rt_worldcensus, RT_WorldCensusChanged_f);

	Cmd_AddCommand ("vid_unlock", VID_Unlock);     // johnfitz
	Cmd_AddCommand ("vid_restart", VID_Restart_f); // johnfitz
	Cmd_AddCommand ("vid_test", VID_Test);         // johnfitz
	Cmd_AddCommand ("vid_describecurrentmode", VID_DescribeCurrentMode_f);
	Cmd_AddCommand ("vid_describemodes", VID_DescribeModes_f);
	RT_Distortion_Init ();

#ifdef _DEBUG
	Cmd_AddCommand ("create_palette_octree", CreatePaletteOctree_f);
#endif

	putenv (vid_center); /* SDL_putenv is problematic in versions <= 1.2.9 */

	if (SDL_InitSubSystem (SDL_INIT_VIDEO) < 0)
		Sys_Error ("Couldn't init SDL video: %s", SDL_GetError ());

	{
		SDL_DisplayMode mode;
		if (SDL_GetDesktopDisplayMode (0, &mode) != 0)
			Sys_Error ("Could not get desktop display mode: %s\n", SDL_GetError ());

		display_width = mode.w;
		display_height = mode.h;
		display_refreshrate = mode.refresh_rate;
	}

	if (CFG_OpenConfig ("config.cfg") == 0)
	{
		CFG_ReadCvars (read_vars, num_readvars);
		CFG_CloseConfig ();
	}
	CFG_ReadCvarOverrides (read_vars, num_readvars);

	VID_InitModelist ();

	width = (int)vid_width.value;
	height = (int)vid_height.value;
	refreshrate = (int)vid_refreshrate.value;
	fullscreen = (int)vid_fullscreen.value;

	if (COM_CheckParm ("-current"))
	{
		width = display_width;
		height = display_height;
		refreshrate = display_refreshrate;
		fullscreen = true;
	}
	else
	{
		p = COM_CheckParm ("-width");
		if (p && p < com_argc - 1)
		{
			width = atoi (com_argv[p + 1]);

			if (!COM_CheckParm ("-height"))
				height = width * 3 / 4;
		}

		p = COM_CheckParm ("-height");
		if (p && p < com_argc - 1)
		{
			height = atoi (com_argv[p + 1]);

			if (!COM_CheckParm ("-width"))
				width = height * 4 / 3;
		}

		p = COM_CheckParm ("-refreshrate");
		if (p && p < com_argc - 1)
			refreshrate = atoi (com_argv[p + 1]);

		if (COM_CheckParm ("-window") || COM_CheckParm ("-w"))
			fullscreen = false;
		else if (COM_CheckParm ("-fullscreen") || COM_CheckParm ("-f"))
			fullscreen = true;
	}

	if (width <= 0 || height <= 0)
	{
		width = display_width;
		height = display_height;
		refreshrate = display_refreshrate;
		fullscreen = false;
	}

	if (!VID_ValidMode (width, height, refreshrate, fullscreen))
	{
		width = (int)vid_width.value;
		height = (int)vid_height.value;
		refreshrate = (int)vid_refreshrate.value;
		fullscreen = (int)vid_fullscreen.value;
	}

	if (!VID_ValidMode (width, height, refreshrate, fullscreen))
	{
		width = 640;
		height = 480;
		refreshrate = display_refreshrate;
		fullscreen = false;
	}

	vid_initialized = true;

	vid.colormap = host_colormap;
	vid.fullbright = 256 - LittleLong (*((int *)vid.colormap + 2048));

	VID_SetMode (width, height, refreshrate, fullscreen);

	// set window icon
	PL_SetWindowIcon ();

	Con_Printf ("\nRay tracing Initialization\n");
	GL_InitInstance ();
	Cursor_Init ();

	// johnfitz -- removed code creating "glquake" subdirectory

	vid_menucmdfn = VID_Menu_f; // johnfitz
	vid_menudrawfn = VID_MenuDraw;
	vid_menukeyfn = VID_MenuKey;

	VID_Gamma_Init (); // johnfitz
	VID_Menu_Init ();  // johnfitz

	// QuakeSpasm: current vid settings should override config file settings.
	// so we have to lock the vid mode from now until after all config files are read.
	vid_locked = true;
}

static void VID_UpdateMouseGrab (void)
{
	if (RT_WpnCalib_CursorActive () && key_dest == key_game)
	{
		IN_FreeCursorForGui ();
		SDL_ShowCursor (SDL_DISABLE);
		return;
	}

	if (key_dest == key_console || key_dest == key_menu)
	{
		if (modestate == MS_WINDOWED)
			IN_Deactivate (true);
		else if (modestate == MS_FULLSCREEN)
			IN_Activate ();
	}
}

/*
===================
VID_Restart
===================
*/
static void VID_Restart (qboolean set_mode)
{
	GL_SynchronizeEndRenderingTask ();

	int      width, height, refreshrate;
	qboolean fullscreen;

	width = (int)vid_width.value;
	height = (int)vid_height.value;
	refreshrate = (int)vid_refreshrate.value;
	fullscreen = vid_fullscreen.value ? true : false;

	//
	// validate new mode
	//
	if (set_mode && !VID_ValidMode (width, height, refreshrate, fullscreen))
	{
		Con_Printf ("%dx%d %dHz %s is not a valid mode\n", width, height, refreshrate, fullscreen ? "fullscreen" : "windowed");
		return;
	}

	scr_initialized = false;

	GL_WaitForDeviceIdle ();

	//
	// set new mode
	//
	if (set_mode)
		VID_SetMode (width, height, refreshrate, fullscreen);

	// conwidth and conheight need to be recalculated
	if (vid.width > 0 && vid.height > 0)
	{
		vid.conwidth = (scr_conwidth.value > 0) ? (int)scr_conwidth.value : (scr_conscale.value > 0) ? (int)(vid.width / scr_conscale.value) : vid.width;
		vid.conwidth = CLAMP (320, vid.conwidth, vid.width);
		vid.conwidth &= 0xFFFFFFF8;
		vid.conheight = vid.conwidth * vid.height / vid.width;
	}
	//
	// keep cvars in line with actual mode
	//
	VID_SyncCvars ();

	Cursor_Init ();

	Con_Printf ("Video: %dx%d at %d Hz, vsync %s\n", vid.width, vid.height, vid_display_refresh,
	            VID_VsyncModeName ((int)vid_vsync.value));

	//
	// update mouse grab
	//
	VID_UpdateMouseGrab ();

	SCR_UpdateRelativeScale ();

	scr_initialized = true;
}

/*
===================
VID_Restart_f -- johnfitz -- change video modes on the fly
===================
*/
static void VID_Restart_f (void)
{
	if (vid_locked || !vid_changed)
		return;
	VID_Restart (true);
}

/*
===================
VID_Toggle
new proc by S.A., called by alt-return key binding.
===================
*/
void VID_Toggle (void)
{
	qboolean toggleWorked;
	Uint32   flags = 0;

	S_ClearBuffer ();

	if (!VID_GetFullscreen ())
	{
		flags = vid_desktopfullscreen.value ? SDL_WINDOW_FULLSCREEN_DESKTOP : SDL_WINDOW_FULLSCREEN;
	}

	toggleWorked = SDL_SetWindowFullscreen (draw_context, flags) == 0;
	if (toggleWorked)
	{
		modestate = VID_GetFullscreen () ? MS_FULLSCREEN : MS_WINDOWED;

		VID_SyncCvars ();

		Cursor_Init ();

		// update mouse grab
		VID_UpdateMouseGrab ();
	}
}

#define UPSCALER_OFF   0
#define UPSCALER_FSR31 1
#define UPSCALER_FSR4  2
#define UPSCALER_DLSS  3

static int GetUpscalerDefaultQuality (int type)
{
	return (type == UPSCALER_FSR31 || type == UPSCALER_FSR4) ? 2 : 1;
}

// For settings that are not applied during vid_restart
typedef struct
{
	int host_maxfps;
	int upscaler_type;
	int upscaler_quality;
	int framegen_mode;
} vid_menu_settings_t;

static vid_menu_settings_t menu_settings;

/*
================
VID_SyncCvars -- johnfitz -- set vid cvars to match current video mode
================
*/
void VID_SyncCvars (void)
{
	if (draw_context)
	{
		if (!VID_GetDesktopFullscreen ())
		{
			Cvar_SetValueQuick (&vid_width, VID_GetCurrentWidth ());
			Cvar_SetValueQuick (&vid_height, VID_GetCurrentHeight ());
		}
		Cvar_SetValueQuick (&vid_refreshrate, VID_GetCurrentRefreshRate ());
		Cvar_SetQuick (&vid_fullscreen, VID_GetFullscreen () ? ((int)vid_fullscreen.value >= 2 ? "2" : "1") : "0");
		// don't sync vid_desktopfullscreen, it's a user preference that
		// should persist even if we are in windowed mode.
	}

	vid_display_refresh = VID_GetCurrentRefreshRate ();

	menu_settings.host_maxfps = CLAMP (0, host_maxfps.value, 1000);
	{
		int fsr31 = CVAR_TO_INT32 (rt_upscale_fsr31);
		int dlss = CVAR_TO_INT32 (rt_upscale_dlss);
		int fsr4 = CVAR_TO_INT32 (rt_upscale_fsr4);
		if (fsr4 > 0 && IsFsr4UpscalerRuntimeAvailable ())
		{
			menu_settings.upscaler_type = UPSCALER_FSR4;
			menu_settings.upscaler_quality = CLAMP (0, fsr4, 5);
		}
		else if (fsr31 > 0) { menu_settings.upscaler_type = UPSCALER_FSR31; menu_settings.upscaler_quality = CLAMP (0, fsr31, 5); }
		else if (dlss > 0)  { menu_settings.upscaler_type = UPSCALER_DLSS;  menu_settings.upscaler_quality = CLAMP (0, dlss, 4); }
		else if (fsr4 > 0)  { menu_settings.upscaler_type = UPSCALER_FSR4;  menu_settings.upscaler_quality = 0; }
		else                { menu_settings.upscaler_type = UPSCALER_OFF;   menu_settings.upscaler_quality = 0; }
	}
#ifdef _WIN32
	menu_settings.framegen_mode = CLAMP (0, CVAR_TO_INT32 (rt_framegen), 2);
#else
	menu_settings.framegen_mode = 0;
#endif

	vid_changed = false;
}

//==========================================================================
//
//  NEW VIDEO MENU -- johnfitz
//
//==========================================================================

enum
{
	VID_OPT_MODE,
	VID_OPT_REFRESHRATE,
	VID_OPT_FULLSCREEN,
	VID_OPT_APPLY,

	VID_OPT_UPSCALER,
	VID_OPT_UPSCALER_QUALITY,
	VID_OPT_FRAMEGEN,

	VID_OPT_VSYNC,
	VID_OPT_MAX_FPS,

	VID_OPT_FOV,
	VID_OPT_FOV_ADAPT,

	VIDEO_OPTIONS_ITEMS
};

static int video_options_cursor = 0;

typedef struct
{
	int width, height;
} vid_menu_mode;

// TODO: replace these fixed-length arrays with hunk_allocated buffers
static vid_menu_mode vid_menu_modes[MAX_MODE_LIST];
static int           vid_menu_nummodes = 0;

static int vid_menu_rates[MAX_RATES_LIST];
static int vid_menu_numrates = 0;

/*
================
VID_Menu_Init
================
*/
static void VID_Menu_Init (void)
{
	int i, j, h, w;

	for (i = 0; i < nummodes; i++)
	{
		w = modelist[i].width;
		h = modelist[i].height;

		for (j = 0; j < vid_menu_nummodes; j++)
		{
			if (vid_menu_modes[j].width == w && vid_menu_modes[j].height == h)
				break;
		}

		if (j == vid_menu_nummodes)
		{
			vid_menu_modes[j].width = w;
			vid_menu_modes[j].height = h;
			vid_menu_nummodes++;
		}
	}
}

/*
================
VID_Menu_RebuildRateList

regenerates rate list based on current vid_width, vid_height
================
*/
static void VID_Menu_RebuildRateList (void)
{
	int i, j, r;

	vid_menu_numrates = 0;

	for (i = 0; i < nummodes; i++)
	{
		// rate list is limited to rates available with current width/height
		if (modelist[i].width != vid_width.value || modelist[i].height != vid_height.value)
			continue;

		r = modelist[i].refreshrate;

		for (j = 0; j < vid_menu_numrates; j++)
		{
			if (vid_menu_rates[j] == r)
				break;
		}

		if (j == vid_menu_numrates)
		{
			vid_menu_rates[j] = r;
			vid_menu_numrates++;
		}
	}

	// if there are no valid fullscreen refreshrates for this width/height, just pick one
	if (vid_menu_numrates == 0)
	{
		Cvar_SetValue ("vid_refreshrate", (float)modelist[0].refreshrate);
		return;
	}

	// if vid_refreshrate is not in the new list, change vid_refreshrate
	for (i = 0; i < vid_menu_numrates; i++)
		if (vid_menu_rates[i] == (int)(vid_refreshrate.value))
			break;

	if (i == vid_menu_numrates)
		Cvar_SetValue ("vid_refreshrate", (float)vid_menu_rates[0]);
}

/*
================
VID_Menu_ChooseNextMode

chooses next resolution in order, then updates vid_width and
vid_height cvars, then updates refreshrate lists
================
*/
static void VID_Menu_ChooseNextMode (int dir)
{
	if (vid_menu_nummodes > 0)
	{
		const int num_modes = CLAMP (1, vid_menu_nummodes, MAX_MODE_LIST);
		int       i;
		for (i = 0; i < num_modes; i++)
		{
			if (vid_menu_modes[i].width == vid_width.value && vid_menu_modes[i].height == vid_height.value)
				break;
		}

		if (i == num_modes) // can't find it in list, so it must be a custom windowed res
		{
			i = 0;
		}
		else
		{
			i = CLAMP (0, i + dir, num_modes - 1);
		}

		Cvar_SetValueQuick (&vid_width, (float)vid_menu_modes[i].width);
		Cvar_SetValueQuick (&vid_height, (float)vid_menu_modes[i].height);
		VID_Menu_RebuildRateList ();
	}
}

static void VID_Menu_ChooseNextVsync (int dir)
{
	if (!RT_CanChangeVsyncMode (IsFrameGenEffectivelyActive () ? 1 : 0))
	{
		if ((int)vid_vsync.value != VID_VSYNC_ON)
			Cvar_SetValueQuick (&vid_vsync, (float)VID_VSYNC_ON);
		return;
	}

	int mode = (int)vid_vsync.value + dir;

	if (mode < VID_VSYNC_ADAPTIVE)
		mode = VID_VSYNC_OFF;
	else if (mode > VID_VSYNC_OFF)
		mode = VID_VSYNC_ADAPTIVE;

	Cvar_SetValueQuick (&vid_vsync, (float)mode);
}

/*
================
VID_Menu_GetFullscreenMode -- 0 windowed, 1 borderless, 2 fullscreen, 3 exclusive
================
*/
static int VID_Menu_GetFullscreenMode (void)
{
	const int fullscreen = (int)vid_fullscreen.value;

	if (fullscreen <= 0)
		return 0;
	if (fullscreen >= 2)
		return 3;

	return CVAR_TO_BOOL (vid_desktopfullscreen) ? 1 : 2;
}

/*
================
VID_Menu_ChooseNextFullscreen
================
*/
static void VID_Menu_ChooseNextFullscreen (int dir)
{
	int mode = VID_Menu_GetFullscreenMode () + dir;

	if (mode < 0)
		mode = 3;
	else if (mode > 3)
		mode = 0;

	switch (mode)
	{
	case 0:
		Cvar_SetValueQuick (&vid_desktopfullscreen, 0.0f);
		Cvar_SetValueQuick (&vid_fullscreen, 0.0f);
		break;
	case 1:
		Cvar_SetValueQuick (&vid_desktopfullscreen, 1.0f);
		Cvar_SetValueQuick (&vid_fullscreen, 1.0f);
		break;
	case 2:
		Cvar_SetValueQuick (&vid_desktopfullscreen, 0.0f);
		Cvar_SetValueQuick (&vid_fullscreen, 1.0f);
		break;
	default:
		Cvar_SetValueQuick (&vid_desktopfullscreen, 0.0f);
		Cvar_SetValueQuick (&vid_fullscreen, 2.0f);
		break;
	}
}

/*
================
VID_Menu_ChooseNextMaxFPS
================
*/
static void VID_Menu_ChooseNextMaxFPS (int dir)
{
	menu_settings.host_maxfps = CLAMP (0, ((menu_settings.host_maxfps + (dir * 10)) / 10) * 10, 1000);
}

/*
================
VID_Menu_ChooseNextRate

chooses next refresh rate in order, then updates vid_refreshrate cvar
================
*/
static void VID_Menu_ChooseNextRate (int dir)
{
	int i;

	// no fullscreen rates for the current size (custom windowed mode, etc.)
	if (vid_menu_numrates <= 0)
		return;

	for (i = 0; i < vid_menu_numrates; i++)
	{
		if (vid_menu_rates[i] == vid_refreshrate.value)
			break;
	}

	if (i == vid_menu_numrates) // can't find it in list
	{
		i = 0;
	}
	else
	{
		i += dir;
		if (i >= vid_menu_numrates)
			i = 0;
		else if (i < 0)
			i = vid_menu_numrates - 1;
	}

	Cvar_SetValue ("vid_refreshrate", (float)vid_menu_rates[i]);
}


static qboolean VID_Menu_GetDesktopDisplayMode (SDL_DisplayMode *mode)
{
	int idx = draw_context ? SDL_GetWindowDisplayIndex (draw_context) : 0;
	if (idx < 0)
		idx = 0;
	return SDL_GetDesktopDisplayMode (idx, mode) == 0;
}

static qboolean IsMenuUpscalerTypeAvailable (int type)
{
	switch (type)
	{
	case UPSCALER_FSR31: return qrIsRenderUpscaleTechniqueAvailable (vulkan_globals.instance, QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3) != 0;
	case UPSCALER_FSR4:  return true;
	case UPSCALER_DLSS:  return qrIsRenderUpscaleTechniqueAvailable (vulkan_globals.instance, QR_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS) != 0;
	default:             return true;
	}
}

static int GetMenuUpscalerMaxQuality (int type)
{
	if (!IsMenuUpscalerTypeAvailable (type))
		return 0;
	switch (type)
	{
	case UPSCALER_FSR31: return 5;
	case UPSCALER_FSR4:  return IsFsr4UpscalerRuntimeAvailable () ? 5 : 0;
	case UPSCALER_DLSS:  return 4;
	default:             return 0;
	}
}

static void VID_Menu_ChooseNextAA (int vidopt, int dir)
{
	const int prev_type = menu_settings.upscaler_type;

	if (vidopt == VID_OPT_UPSCALER)
	{
		do {
			menu_settings.upscaler_type += dir < 0 ? -1 : 1;
			if (menu_settings.upscaler_type < 0) menu_settings.upscaler_type = UPSCALER_DLSS;
			if (menu_settings.upscaler_type > UPSCALER_DLSS) menu_settings.upscaler_type = UPSCALER_OFF;
		} while (!IsMenuUpscalerTypeAvailable (menu_settings.upscaler_type));

		if (menu_settings.upscaler_type != prev_type)
		{
			menu_settings.upscaler_quality = (menu_settings.upscaler_type == UPSCALER_OFF)
				? 0 : GetUpscalerDefaultQuality (menu_settings.upscaler_type);
		}
	}
	else if (vidopt == VID_OPT_UPSCALER_QUALITY)
	{
		const int maxq = GetMenuUpscalerMaxQuality (menu_settings.upscaler_type);
		if (maxq > 0)
		{
			menu_settings.upscaler_quality += dir < 0 ? -1 : 1;
			menu_settings.upscaler_quality = CLAMP (1, menu_settings.upscaler_quality, maxq);
		}
	}
}


/*
================
VID_Menu_StepFloatCvar -- step a float cvar in 0.1 increments, clamped
================
*/
static void VID_Menu_StepFloatCvar (cvar_t *var, float step, float minval, float maxval)
{
	float v = CLAMP (minval, var->value + step, maxval);

	// snap to the displayed precision so the value cannot drift
	v = floorf (v * 10.0f + 0.5f) / 10.0f;

	Cvar_SetValueQuick (var, v);
}

static void VID_Menu_ApplyUpscaler (int vidopt, int dir)
{
	VID_Menu_ChooseNextAA (vidopt, dir);

	if (menu_settings.upscaler_type == UPSCALER_FSR4 && !IsFsr4UpscalerRuntimeAvailable ())
		return;

	int q = menu_settings.upscaler_quality;
	if (menu_settings.upscaler_type != UPSCALER_OFF && q < 1)
		q = GetUpscalerDefaultQuality (menu_settings.upscaler_type);
	Cvar_SetValueQuick (&rt_upscale_fsr4, (menu_settings.upscaler_type == UPSCALER_FSR4) ? q : 0);
	Cvar_SetValueQuick (&rt_upscale_fsr31, (menu_settings.upscaler_type == UPSCALER_FSR31) ? q : 0);
	Cvar_SetValueQuick (&rt_upscale_dlss, (menu_settings.upscaler_type == UPSCALER_DLSS) ? q : 0);
}

static void VID_Menu_DrawUpscaler (cb_context_t *cbx, int y)
{
	const char *name = "Off";

	M_Print (cbx, MENU_LABEL_X, y, "Upscaler");
	switch (menu_settings.upscaler_type)
	{
	case UPSCALER_FSR31: name = "AMD FSR 3.1"; break;
	case UPSCALER_FSR4:  name = "AMD FSR 4"; break;
	case UPSCALER_DLSS:  name = "Nvidia DLSS"; break;
	default:             break;
	}
	M_Print (cbx, MENU_VALUE_X, y, name);
}

static void VID_Menu_DrawUpscalerQuality (cb_context_t *cbx, int y)
{
	QrRenderUpscaleTechnique tech;
	int q = menu_settings.upscaler_quality;

	M_Print (cbx, MENU_LABEL_X, y, "Preset");
	if (menu_settings.upscaler_type == UPSCALER_OFF)
	{
		M_Print (cbx, MENU_VALUE_X, y, "---");
		return;
	}
	if (menu_settings.upscaler_type == UPSCALER_FSR4 && !IsFsr4UpscalerRuntimeAvailable ())
	{
		M_Print (cbx, MENU_VALUE_X, y, "Not available");
		return;
	}
	switch (menu_settings.upscaler_type)
	{
	case UPSCALER_FSR31: tech = QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3; break;
	case UPSCALER_FSR4:  tech = QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4; break;
	case UPSCALER_DLSS:  tech = QR_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS; break;
	default:             tech = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST; q = 0; break;
	}
	if (q < 1 && menu_settings.upscaler_type != UPSCALER_OFF)
		q = GetUpscalerDefaultQuality (menu_settings.upscaler_type);
	M_Print (cbx, MENU_VALUE_X, y, GetUpscalerOptionName (q, tech));
}

static void VID_Menu_CycleFrameGen (int dir)
{
	const int cur = CLAMP (0, menu_settings.framegen_mode, 2);
	const int next = (cur + (dir < 0 ? 2 : 1)) % 3;
	menu_settings.framegen_mode = next;
#ifdef _WIN32
	if (next == 0 || IsFrameGenModeRuntimeAvailable (next))
		Cvar_SetValueQuick (&rt_framegen, (float)next);
#endif
}

static void VID_Menu_DrawFrameGen (cb_context_t *cbx, int y)
{
	const int mode = CLAMP (0, menu_settings.framegen_mode, 2);
	const char *label;

	M_Print (cbx, MENU_LABEL_X, y, "Frame generation");
#ifndef _WIN32
	if (mode == QR_FRAME_GENERATION_MODE_FSR4)
		label = "FSR 4: Not available on Linux";
	else if (mode == QR_FRAME_GENERATION_MODE_FSR3)
		label = "FSR 3: Not available on Linux";
	else
		label = "Not available on Linux";
#else
	if (mode == QR_FRAME_GENERATION_MODE_FSR4)
		label = IsFrameGenModeRuntimeAvailable (mode) ? "AMD FSR 4" : "FSR 4: Not available";
	else if (mode == QR_FRAME_GENERATION_MODE_FSR3)
		label = IsFrameGenModeRuntimeAvailable (mode) ? "AMD FSR 3" : "FSR 3: Not available";
	else
		label = "Off";
#endif
	M_Print (cbx, MENU_VALUE_X, y, label);
}

static void VID_Menu_Adjust (int dir)
{
	switch (video_options_cursor)
	{
	case VID_OPT_MODE:
		if (VID_Menu_GetFullscreenMode () != 1)
			VID_Menu_ChooseNextMode (-dir);
		M_ClearPreview ();
		break;
	case VID_OPT_REFRESHRATE:
		if (VID_Menu_GetFullscreenMode () != 1)
			VID_Menu_ChooseNextRate (-dir);
		M_ClearPreview ();
		break;
	case VID_OPT_FULLSCREEN:
		VID_Menu_ChooseNextFullscreen (dir);
		M_ClearPreview ();
		break;
	case VID_OPT_VSYNC:
		VID_Menu_ChooseNextVsync (dir);
		M_ClearPreview ();
		break;
	case VID_OPT_MAX_FPS:
		VID_Menu_ChooseNextMaxFPS (dir);
		Cvar_SetValueQuick (&host_maxfps, menu_settings.host_maxfps);
		M_ClearPreview ();
		break;
	case VID_OPT_UPSCALER:
	case VID_OPT_UPSCALER_QUALITY:
		VID_Menu_ApplyUpscaler (video_options_cursor, dir);
		M_BeginWorldPreview (video_options_cursor);
		break;
	case VID_OPT_FRAMEGEN:
		VID_Menu_CycleFrameGen (dir);
		M_ClearPreview ();
		break;
	case VID_OPT_FOV:
		VID_Menu_StepFloatCvar (&scr_fov, dir * 5.0f, 60.0f, 140.0f);
		M_BeginWorldPreview (video_options_cursor);
		break;
	case VID_OPT_FOV_ADAPT:
		Cvar_SetValueQuick (&scr_fov_adapt, !CVAR_TO_BOOL (scr_fov_adapt));
		M_BeginWorldPreview (video_options_cursor);
		break;
	default:
		break;
	}
}

/*
================
VID_MenuKey
================
*/
static void VID_MenuKey (int key)
{
	if (key == K_MOUSE2 || key == K_ESCAPE || key == K_BBUTTON || key == K_BACKSPACE)
	{
		VID_SyncCvars (); // sync cvars before leaving menu. FIXME: there are other ways to leave menu
		M_ClearPreview ();
		S_LocalSound ("misc/menu1.wav");
		M_Menu_Options_f ();

		return;
	}

	switch (key)
	{
	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		video_options_cursor--;
		if (video_options_cursor < 0)
			video_options_cursor = VIDEO_OPTIONS_ITEMS - 1;
		break;

	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		video_options_cursor++;
		if (video_options_cursor >= VIDEO_OPTIONS_ITEMS)
			video_options_cursor = 0;
		break;

	case K_ENTER:
	case K_KP_ENTER:
	case K_MOUSE1:
		m_entersound = true;
		if (video_options_cursor == VID_OPT_APPLY)
		{
			M_ClearPreview ();
			Cbuf_AddText ("vid_restart\n");
		}
		else
		{
			VID_Menu_Adjust (1);
		}
		break;

	case K_LEFTARROW:
		S_LocalSound ("misc/menu3.wav");
		VID_Menu_Adjust (-1);
		break;

	case K_RIGHTARROW:
		S_LocalSound ("misc/menu3.wav");
		VID_Menu_Adjust (1);
		break;

	default:
		break;
	}
}

void M_Menu_Video_f (void)
{
	VID_Menu_f ();
}

void M_Video_Draw (cb_context_t *cbx)
{
	VID_MenuDraw (cbx);
}

void M_Video_Key (int key)
{
	VID_MenuKey (key);
}

int M_Video_GetCursor (void)
{
	return video_options_cursor;
}

static void VID_MenuDrawUpscalerSection (cb_context_t *cbx, int opt, int y)
{
	switch (opt)
	{
	case VID_OPT_UPSCALER:
		VID_Menu_DrawUpscaler (cbx, y);
		break;
	case VID_OPT_UPSCALER_QUALITY:
		VID_Menu_DrawUpscalerQuality (cbx, y);
		break;
	case VID_OPT_FRAMEGEN:
		VID_Menu_DrawFrameGen (cbx, y);
		break;
	default:
		break;
	}
}

static const char *VID_Menu_GetVsyncLabel (void)
{
	if (!RT_CanChangeVsyncMode (IsFrameGenEffectivelyActive () ? 1 : 0))
		return "vsync (Frame Gen)";
	return VID_VsyncModeName ((int)vid_vsync.value);
}

static void VID_MenuDrawResolutionRow (cb_context_t *cbx, int y)
{
	M_Print (cbx, MENU_LABEL_X, y, "Resolution");
	if (VID_Menu_GetFullscreenMode () == 1)
	{
		SDL_DisplayMode mode;
		if (VID_Menu_GetDesktopDisplayMode (&mode))
			M_Print (cbx, MENU_VALUE_X, y, va ("desktop (%dx%d)", mode.w, mode.h));
		else
			M_Print (cbx, MENU_VALUE_X, y, "desktop");
	}
	else if ((int)vid_width.value <= 0 || (int)vid_height.value <= 0)
		M_Print (cbx, MENU_VALUE_X, y, "desktop");
	else
		M_Print (cbx, MENU_VALUE_X, y, va ("%ix%i", (int)vid_width.value, (int)vid_height.value));
}

static void VID_MenuDrawRefreshRateRow (cb_context_t *cbx, int y)
{
	M_Print (cbx, MENU_LABEL_X, y, "Refresh rate");
	if (VID_Menu_GetFullscreenMode () == 1)
	{
		SDL_DisplayMode mode;
		if (VID_Menu_GetDesktopDisplayMode (&mode))
			M_Print (cbx, MENU_VALUE_X, y, va ("%i Hz", mode.refresh_rate));
		else
			M_Print (cbx, MENU_VALUE_X, y, "desktop");
	}
	else
		M_Print (cbx, MENU_VALUE_X, y, va ("%i Hz", (int)vid_refreshrate.value));
}

static void VID_MenuDrawRow (cb_context_t *cbx, int opt, int y)
{
	static const char *const names[4] = {"windowed", "borderless", "fullscreen", "exclusive"};

	switch (opt)
	{
	case VID_OPT_MODE:
		VID_MenuDrawResolutionRow (cbx, y);
		break;
	case VID_OPT_REFRESHRATE:
		VID_MenuDrawRefreshRateRow (cbx, y);
		break;
	case VID_OPT_FULLSCREEN:
		M_Print (cbx, MENU_LABEL_X, y, "Display mode");
		M_Print (cbx, MENU_VALUE_X, y, names[VID_Menu_GetFullscreenMode ()]);
		break;
	case VID_OPT_APPLY:
		M_Print (cbx, MENU_LABEL_X, y, vid_changed ? "Apply *" : "Apply");
		break;
	case VID_OPT_VSYNC:
		M_Print (cbx, MENU_LABEL_X, y, "Vertical sync");
		M_Print (cbx, MENU_VALUE_X, y, VID_Menu_GetVsyncLabel ());
		break;
	case VID_OPT_MAX_FPS:
		M_Print (cbx, MENU_LABEL_X, y, "Max FPS");
		if (menu_settings.host_maxfps <= 0)
			M_Print (cbx, MENU_VALUE_X, y, "no limit");
		else
			M_Print (cbx, MENU_VALUE_X, y, va ("%d", menu_settings.host_maxfps));
		break;
	case VID_OPT_FOV:
		M_Print (cbx, MENU_LABEL_X, y, "Field of view");
		M_Print (cbx, MENU_VALUE_X, y, va ("%d", (int)scr_fov.value));
		break;
	case VID_OPT_FOV_ADAPT:
		M_Print (cbx, MENU_LABEL_X, y, "Adaptive FOV");
		M_DrawCheckbox (cbx, MENU_VALUE_X, y, CVAR_TO_BOOL (scr_fov_adapt));
		break;
	default:
		VID_MenuDrawUpscalerSection (cbx, opt, y);
		break;
	}
}

/*
================
VID_MenuDraw
================
*/
static void VID_MenuDraw (cb_context_t *cbx)
{
	int i, y;
	int row_y[VIDEO_OPTIONS_ITEMS];

	M_DrawOptionsHeader (cbx, "Video Options");

	y = MENU_TOP;

	// options
	for (i = 0; i < VIDEO_OPTIONS_ITEMS; i++)
	{
		if (i == VID_OPT_UPSCALER || i == VID_OPT_VSYNC || i == VID_OPT_FOV)
			y += CHARACTER_SIZE;

		M_PreviewRow (cbx, i, y);
		VID_MenuDrawRow (cbx, i, y);

		row_y[i] = y;

		y += CHARACTER_SIZE;
	}

	Draw_SetOpacity (1.0f - M_MenuPreviewFraction ());
	for (i = 0; i < VIDEO_OPTIONS_ITEMS; i++)
		M_Mouse_UpdateCursor (&video_options_cursor, MENU_CURSOR_X, MENU_MOUSE_RIGHT, row_y[i], CHARACTER_SIZE, i);

	M_DrawOptionsCursor (cbx, row_y[video_options_cursor]);
}

/*
================
VID_Menu_f
================
*/
static void VID_Menu_f (void)
{
	M_MenuChanged ();
	M_ClearPreview ();
	IN_Deactivate (modestate == MS_WINDOWED);
	key_dest = key_menu;
	m_state = m_video;
	m_entersound = true;

	// set all the cvars to match the current mode when entering the menu
	VID_SyncCvars ();

	// set up bpp and rate lists based on current cvars
	VID_Menu_RebuildRateList ();
}

/*
==============================================================================

SCREEN SHOTS

==============================================================================
*/

typedef enum
{
	SCR_FMT_PNG = 0,
	SCR_FMT_TGA = 1,
	SCR_FMT_JPG = 2
} scr_shot_fmt_t;

static struct
{
	qboolean       queued;
	qboolean       retried;
	uint64_t       request_id;
	uint32_t       width;
	uint32_t       height;
	uint32_t       row_pitch;
	scr_shot_fmt_t fmt;
	char           name[MAX_OSPATH];
	QrResult       submit_error;
	byte          *buf;
	uint64_t       buf_cap;
} scr_readback = {0};

static qboolean SCR_ParseScreenshotFormat (const char *ext, scr_shot_fmt_t *out_fmt)
{
	if (!ext || !ext[0] || !q_strcasecmp (ext, "png"))
	{
		*out_fmt = SCR_FMT_PNG;
		return true;
	}
	if (!q_strcasecmp (ext, "tga"))
	{
		*out_fmt = SCR_FMT_TGA;
		return true;
	}
	if (!q_strcasecmp (ext, "jpg"))
	{
		*out_fmt = SCR_FMT_JPG;
		return true;
	}
	return false;
}

static qboolean SCR_SanitizeScreenshotName (const char *arg, char *out, size_t out_sz, scr_shot_fmt_t *out_fmt)
{
	if (!arg || !arg[0] || arg[0] == '.' || strstr (arg, "..") ||
	    strchr (arg, '/') || strchr (arg, '\\') || strchr (arg, ':'))
		return false;

	const char *dot = strrchr (arg, '.');
	const char *ext = dot ? (dot + 1) : "";
	if (!SCR_ParseScreenshotFormat (ext, out_fmt))
		return false;

	if (dot)
		q_strlcpy (out, arg, out_sz);
	else
		q_snprintf (out, out_sz, "%s.png", arg);
	return strlen (out) < out_sz;
}

static qboolean SCR_WriteReadbackImage (void)
{
	const uint32_t w = scr_readback.width;
	const uint32_t h = scr_readback.height;
	const size_t   row_bytes = (size_t)w * 4u;
	byte          *packed = (byte *)Mem_Alloc ((size_t)h * row_bytes);

	for (uint32_t y = 0; y < h; y++)
	{
		const byte *src = scr_readback.buf + (size_t)y * (size_t)scr_readback.row_pitch;
		byte       *dst = packed + (size_t)y * row_bytes;
		for (uint32_t x = 0; x < w; x++)
		{
			dst[x * 4u + 0u] = src[x * 4u + 0u];
			dst[x * 4u + 1u] = src[x * 4u + 1u];
			dst[x * 4u + 2u] = src[x * 4u + 2u];
			dst[x * 4u + 3u] = 255u;
		}
	}

	qboolean ok = false;
	if (scr_readback.fmt == SCR_FMT_TGA)
		ok = Image_WriteTGA (scr_readback.name, packed, (int)w, (int)h, 32, true);
	else if (scr_readback.fmt == SCR_FMT_JPG)
		ok = Image_WriteJPG (scr_readback.name, packed, (int)w, (int)h, 32, 90, true);
	else
		ok = Image_WritePNG (scr_readback.name, packed, (int)w, (int)h, 32, true);

	Mem_Free (packed);
	return ok;
}

static void VID_SubmitPendingScreenshot (void)
{
	if (!scr_readback.queued || scr_readback.request_id != 0 || vulkan_globals.instance == QR_NULL_HANDLE)
		return;

	uint32_t w = 0, h = 0, row_pitch = 0;
	uint64_t buf_size = 0;
	QrResult r = qrGetFrameReadbackRequirements (
		vulkan_globals.instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM, QR_TRUE,
		&w, &h, &row_pitch, &buf_size);
	if (r == QR_FRAME_NOT_READY)
		return;
	if (r != QR_SUCCESS || buf_size == 0)
	{
		scr_readback.submit_error = (r != QR_SUCCESS) ? r : QR_WRONG_ARGUMENT;
		scr_readback.queued = false;
		return;
	}

	if (buf_size > scr_readback.buf_cap)
	{
		scr_readback.buf = (byte *)Mem_Realloc (scr_readback.buf, (size_t)buf_size);
		scr_readback.buf_cap = buf_size;
	}

	QrFrameReadbackInfo rb = {
		.width = w,
		.height = h,
		.rowPitch = row_pitch,
		.bufferSize = buf_size,
		.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM,
		.includeUi = QR_TRUE,
		.pDst = scr_readback.buf,
		.frameId = QR_FRAME_ID_LATEST,
	};
	uint64_t req_id = 0;
	r = qrRequestFrameReadback (vulkan_globals.instance, &rb, &req_id);
	if (r == QR_FRAME_NOT_READY || r == QR_READBACK_BUSY)
		return;
	if (r != QR_SUCCESS)
	{
		scr_readback.submit_error = r;
		scr_readback.queued = false;
		return;
	}

	scr_readback.request_id = req_id;
	scr_readback.width = w;
	scr_readback.height = h;
	scr_readback.row_pitch = row_pitch;
	scr_readback.queued = false;
}

static void VID_PollAsyncScreenshot (void)
{
	if (scr_readback.submit_error != QR_SUCCESS)
	{
		Con_Printf ("screenshot: failed (%s)\n", qrGetResultDescription (scr_readback.submit_error));
		scr_readback.submit_error = QR_SUCCESS;
		scr_readback.retried = false;
	}

	if (scr_readback.request_id == 0 || vulkan_globals.instance == QR_NULL_HANDLE)
		return;

	QrBool32 done = QR_FALSE;
	QrResult r = qrGetFrameReadbackStatus (vulkan_globals.instance, scr_readback.request_id, &done);
	if (r == QR_SUCCESS && !done)
		return;

	if (r != QR_SUCCESS)
	{
		scr_readback.request_id = 0;
		if (!scr_readback.retried)
		{
			scr_readback.retried = true;
			scr_readback.queued = true;
			return;
		}
		scr_readback.retried = false;
		Con_Printf ("screenshot: failed (%s)\n", qrGetResultDescription (r));
		return;
	}

	scr_readback.request_id = 0;
	scr_readback.retried = false;
	if (SCR_WriteReadbackImage ())
		Con_Printf ("Wrote %s/%s\n", com_gamedir, scr_readback.name);
	else
		Con_Printf ("screenshot: couldn't write %s/%s\n", com_gamedir, scr_readback.name);
}

static void VID_CleanupReadbackBuffer (void)
{
	scr_readback.queued = false;
	scr_readback.retried = false;
	scr_readback.request_id = 0;
	scr_readback.submit_error = QR_SUCCESS;
	Mem_Free (scr_readback.buf);
	scr_readback.buf = NULL;
	scr_readback.buf_cap = 0;
}

/*
==================
SCR_ScreenShot_f -- schedules an asynchronous frame readback screenshot in com_gamedir
==================
*/
void SCR_ScreenShot_f (void)
{
	static int     screenshotNumber;
	char           name[MAX_OSPATH];
	scr_shot_fmt_t fmt = SCR_FMT_PNG;

	if (vulkan_globals.instance == NULL)
	{
		Con_Printf ("screenshot: the renderer is not initialized\n");
		return;
	}

	GL_SynchronizeEndRenderingTask ();
	if (scr_readback.queued || scr_readback.request_id != 0)
	{
		Con_Printf ("screenshot: async capture already in progress\n");
		return;
	}

	if (Cmd_Argc () >= 2)
	{
		if (!SCR_SanitizeScreenshotName (Cmd_Argv (1), name, sizeof (name), &fmt))
		{
			Con_Printf ("screenshot: invalid filename\n");
			return;
		}
	}
	else
	{
		int i;
		for (i = screenshotNumber; i < screenshotNumber + 10000; i++)
		{
			q_snprintf (name, sizeof (name), "screenshot%04d.png", i);
			if (!COM_FileExists (name, NULL))
				break;
		}
		screenshotNumber = i + 1;
	}

	Sys_mkdir (com_gamedir);
	q_strlcpy (scr_readback.name, name, sizeof (scr_readback.name));
	scr_readback.fmt = fmt;
	scr_readback.retried = false;
	scr_readback.submit_error = QR_SUCCESS;
	scr_readback.queued = true;
}
