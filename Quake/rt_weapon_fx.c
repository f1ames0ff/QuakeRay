/*
Copyright (C) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>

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

#include "rt_weapon_fx.h"
#include "photocam.h"
#include "observer.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

extern cvar_t rt_viewm_scale;
extern cvar_t r_smoke;

cvar_t rt_weapon_heat = {"rt_weapon_heat", "1", CVAR_ARCHIVE};

enum
{
	RT_WFX_NONE = 0,
	RT_WFX_SHOTGUN,
	RT_WFX_SUPER_SHOTGUN,
	RT_WFX_NAILGUN,
	RT_WFX_SUPER_NAILGUN,
	RT_WFX_GRENADE_LAUNCHER,
	RT_WFX_ROCKET_LAUNCHER,
	RT_WFX_LIGHTNING,
	RT_WFX_COUNT
};

typedef struct
{
	float    heat_per_ammo;
	float    cool_rate;
	float    smoke_threshold;
	float    smoke_alpha_scale;
	qboolean continuous;
} rt_wfx_spec_t;

static const rt_wfx_spec_t rt_wfx_specs[RT_WFX_COUNT] = {
	[RT_WFX_NONE]             = {0.0f,    0.20f,  1.0f,  0.0f,  false},
	[RT_WFX_SHOTGUN]          = {0.050f,  0.055f, 0.18f, 1.0f,  false},
	[RT_WFX_SUPER_SHOTGUN]    = {0.0300f, 0.055f, 0.18f, 1.1f,  false},
	[RT_WFX_NAILGUN]          = {0.017f,  0.075f, 0.38f, 0.95f, true},
	[RT_WFX_SUPER_NAILGUN]    = {0.0050f, 0.050f, 0.25f, 1.05f, true},
	[RT_WFX_GRENADE_LAUNCHER] = {0.11f,   0.080f, 0.40f, 0.90f, false},
	[RT_WFX_ROCKET_LAUNCHER]  = {0.11f,   0.080f, 0.40f, 0.95f, false},
	[RT_WFX_LIGHTNING]        = {0.024f,  0.10f,  0.55f, 0.45f, true},
};

typedef struct
{
	float threshold;
	float front_frac;
	float a_tip;
	float r_peak;
	float g_peak;
	float b_peak;
	float haze_radius;
	float haze_height;
	float haze_strength;
} rt_wfx_glow_style_t;

#define RT_WFX_GLOW_ALPHA_MIN 0.48f

static const rt_wfx_glow_style_t rt_wfx_glow_styles[RT_WFX_COUNT] = {
	[RT_WFX_SHOTGUN]       = {0.35f, 0.25f, 0.96f, 0.064f, 0.0058f, 0.0007f, 6.5f,  13.0f, 0.55f},
	[RT_WFX_SUPER_SHOTGUN] = {0.35f, 0.24f, 0.94f, 0.066f, 0.0062f, 0.0007f, 7.5f,  13.5f, 0.58f},
	[RT_WFX_SUPER_NAILGUN] = {0.35f, 0.17f, 0.90f, 0.072f, 0.0076f, 0.0008f, 9.5f,  15.0f, 0.62f},
	[RT_WFX_LIGHTNING]     = {0.25f, 0.22f, 1.00f, 0.085f, 0.0076f, 0.0009f, 10.5f, 17.0f, 0.90f},
};

static const rt_wfx_glow_style_t *RT_WeaponFX_GetGlowStyle (int kind)
{
	if (kind <= RT_WFX_NONE || kind >= RT_WFX_COUNT)
		return NULL;

	const rt_wfx_glow_style_t *style = &rt_wfx_glow_styles[kind];
	return (style->front_frac > 0.0f) ? style : NULL;
}

#define RT_WFX_MAX_MUZZLES 3

typedef struct
{
	const qmodel_t   *model;
	const aliashdr_t *hdr;
	const QrVertex   *rtvertices;
	float             min_x;
	float             max_x;
	float             tip_min_y;
	float             tip_max_y;
	float             tip_min_z;
	float             tip_max_z;
	float             muzzle_local[RT_WFX_MAX_MUZZLES][3];
	float             haze_local[3];
	int               muzzle_count;
	qboolean          valid;
} rt_wfx_geom_cache_t;

static float               rt_wfx_heat[RT_WFX_COUNT];
static double              rt_wfx_last_fire_time[RT_WFX_COUNT];
static double              rt_wfx_clock;
static double              rt_wfx_prev_realtime;
static qboolean            rt_wfx_clock_init;
static int                 rt_wfx_prev_kind;
static int                 rt_wfx_prev_ammo;
static int                 rt_wfx_prev_frame;
static double              rt_wfx_next_smoke_time;
static rt_wfx_geom_cache_t rt_wfx_geom_cache;
static const qmodel_t     *rt_wfx_muzzle_model;
static vec3_t              rt_wfx_muzzle_world[RT_WFX_MAX_MUZZLES];
static vec3_t              rt_wfx_muzzle_cam_fru;
static vec3_t              rt_wfx_haze_world;
static int                 rt_wfx_muzzle_count;
static int                 rt_wfx_muzzle_cursor;
static qboolean            rt_wfx_muzzle_valid;

static float RT_WeaponFX_RandRange (float lo, float hi)
{
	return lo + (hi - lo) * ((rand () & 0x7FFF) / 32767.0f);
}

static int RT_WeaponFX_ClassifyModelName (const char *name)
{
	if (!name || !name[0])
		return RT_WFX_NONE;

	if (q_strcasestr (name, "v_shot2") != NULL)
		return RT_WFX_SUPER_SHOTGUN;
	if (q_strcasestr (name, "v_shot") != NULL)
		return RT_WFX_SHOTGUN;
	if (q_strcasestr (name, "v_nail2") != NULL)
		return RT_WFX_SUPER_NAILGUN;
	if (q_strcasestr (name, "v_nail") != NULL)
		return RT_WFX_NAILGUN;
	if (q_strcasestr (name, "v_rock2") != NULL)
		return RT_WFX_ROCKET_LAUNCHER;
	if (q_strcasestr (name, "v_rock") != NULL)
		return RT_WFX_GRENADE_LAUNCHER;
	if (q_strcasestr (name, "v_light") != NULL)
		return RT_WFX_LIGHTNING;

	return RT_WFX_NONE;
}

static int RT_WeaponFX_ResolveActiveKind (void)
{
	if (cl.viewent.model && cl.viewent.model->name[0])
	{
		if (q_strcasestr (cl.viewent.model->name, "v_axe") != NULL)
			return RT_WFX_NONE;

		const int by_name = RT_WeaponFX_ClassifyModelName (cl.viewent.model->name);
		if (by_name != RT_WFX_NONE)
			return by_name;
	}

	switch (cl.stats[STAT_ACTIVEWEAPON])
	{
	case IT_SHOTGUN:          return RT_WFX_SHOTGUN;
	case IT_SUPER_SHOTGUN:    return RT_WFX_SUPER_SHOTGUN;
	case IT_NAILGUN:          return RT_WFX_NAILGUN;
	case IT_SUPER_NAILGUN:    return RT_WFX_SUPER_NAILGUN;
	case IT_GRENADE_LAUNCHER: return RT_WFX_GRENADE_LAUNCHER;
	case IT_ROCKET_LAUNCHER:  return RT_WFX_ROCKET_LAUNCHER;
	case IT_LIGHTNING:        return RT_WFX_LIGHTNING;
	default:                  return RT_WFX_NONE;
	}
}

static void RT_WeaponFX_ResetHeatArray (void)
{
	for (int i = 0; i < RT_WFX_COUNT; i++)
	{
		rt_wfx_heat[i] = 0.0f;
	}
}

typedef struct
{
	double sum_all[3];
	float  min_x;
	float  max_x;
	float  tip_cutoff;
	float  min_y;
	float  max_y;
	float  min_z;
	float  max_z;
	float  haze_max_z;
	int    tip_count;
	int    center_count;
} rt_wfx_tip_stats_t;

static void RT_WeaponFX_FindXBounds (const aliashdr_t *hdr, const QrVertex *pose0, int num_verts,
                                     float *out_min_x, float *out_max_x)
{
	float all_min_x = FLT_MAX;
	float pos_min_x = FLT_MAX;
	float max_x = -FLT_MAX;

	for (int i = 0; i < num_verts; i++)
	{
		const float x = pose0[i].position[0];
		const float model_x = x * hdr->scale[0] + hdr->scale_origin[0];
		if (x < all_min_x)
			all_min_x = x;
		if (model_x >= 0.0f && x < pos_min_x)
			pos_min_x = x;
		if (x > max_x)
			max_x = x;
	}

	*out_min_x = (pos_min_x < FLT_MAX && (max_x - pos_min_x) > 1e-3f) ? pos_min_x : all_min_x;
	*out_max_x = max_x;
}

static int RT_WeaponFX_CountCenterTips (const QrVertex *pose0,
                                        int             num_verts,
                                        float           tip_cutoff,
                                        float           mid_y,
                                        float           span_y)
{
	if (!(span_y > 1e-3f))
	{
		return 0;
	}

	int center_count = 0;
	for (int i = 0; i < num_verts; i++)
	{
		const float *pos = pose0[i].position;
		if (pos[0] >= tip_cutoff && fabsf (pos[1] - mid_y) < 0.12f * span_y)
		{
			center_count++;
		}
	}
	return center_count;
}

static qboolean RT_WeaponFX_FindTipStats (const aliashdr_t *hdr, const QrVertex *pose0, int num_verts,
                                          rt_wfx_tip_stats_t *out)
{
	*out = (rt_wfx_tip_stats_t){0};
	RT_WeaponFX_FindXBounds (hdr, pose0, num_verts, &out->min_x, &out->max_x);

	const float span_x = out->max_x - out->min_x;
	if (!(span_x > 1e-4f))
	{
		return false;
	}

	out->tip_cutoff = out->max_x - 0.04f * span_x;
	const float haze_cutoff = out->max_x - 0.06f * span_x;
	out->min_y = FLT_MAX;
	out->max_y = -FLT_MAX;
	out->min_z = FLT_MAX;
	out->max_z = -FLT_MAX;
	out->haze_max_z = -FLT_MAX;

	for (int i = 0; i < num_verts; i++)
	{
		const float *pos = pose0[i].position;
		if (pos[0] >= haze_cutoff)
		{
			out->haze_max_z = q_max (out->haze_max_z, pos[2]);
		}
		if (pos[0] >= out->tip_cutoff)
		{
			out->sum_all[0] += (double)pos[0];
			out->sum_all[1] += (double)pos[1];
			out->sum_all[2] += (double)pos[2];
			out->min_y = q_min (out->min_y, pos[1]);
			out->max_y = q_max (out->max_y, pos[1]);
			out->min_z = q_min (out->min_z, pos[2]);
			out->max_z = q_max (out->max_z, pos[2]);
			out->tip_count++;
		}
	}

	if (out->tip_count <= 0)
	{
		return false;
	}

	if (!(out->haze_max_z > -FLT_MAX))
	{
		out->haze_max_z = out->max_z;
	}

	const float span_y = out->max_y - out->min_y;
	const float mid_y = 0.5f * (out->min_y + out->max_y);
	out->center_count = RT_WeaponFX_CountCenterTips (pose0, num_verts, out->tip_cutoff, mid_y, span_y);
	return true;
}

static void RT_WeaponFX_CollectLightningMuzzles (const QrVertex           *pose0,
                                                 int                       num_verts,
                                                 const rt_wfx_tip_stats_t *stats,
                                                 rt_wfx_geom_cache_t      *cache)
{
	const float span_y = stats->max_y - stats->min_y;
	const float mid_y = 0.5f * (stats->min_y + stats->max_y);
	double      sum_b[3][3] = {{0.0}};
	int         cnt_b[3] = {0, 0, 0};

	for (int i = 0; i < num_verts; i++)
	{
		const float *pos = pose0[i].position;
		if (pos[0] < stats->tip_cutoff)
			continue;

		int bucket = 1;
		if (pos[1] < mid_y - 0.25f * span_y)
			bucket = 0;
		else if (pos[1] > mid_y + 0.25f * span_y)
			bucket = 2;

		sum_b[bucket][0] += (double)pos[0];
		sum_b[bucket][1] += (double)pos[1];
		sum_b[bucket][2] += (double)pos[2];
		cnt_b[bucket]++;
	}

	for (int b = 0; b < 3; b++)
	{
		if (cnt_b[b] > 0)
		{
			const int out_idx = cache->muzzle_count++;
			cache->muzzle_local[out_idx][0] = (float)(sum_b[b][0] / (double)cnt_b[b]);
			cache->muzzle_local[out_idx][1] = (float)(sum_b[b][1] / (double)cnt_b[b]);
			cache->muzzle_local[out_idx][2] = (float)(sum_b[b][2] / (double)cnt_b[b]);
		}
	}
}

static void RT_WeaponFX_CollectDualMuzzles (const QrVertex           *pose0,
                                            int                       num_verts,
                                            const rt_wfx_tip_stats_t *stats,
                                            rt_wfx_geom_cache_t      *cache)
{
	const float span_y = stats->max_y - stats->min_y;
	const float mid_y = 0.5f * (stats->min_y + stats->max_y);
	double      sum_b[2][3] = {{0.0}};
	int         cnt_b[2] = {0, 0};

	for (int i = 0; i < num_verts; i++)
	{
		const float *pos = pose0[i].position;
		if (pos[0] < stats->tip_cutoff)
			continue;

		if (pos[1] < mid_y - 0.05f * span_y)
		{
			sum_b[0][0] += (double)pos[0];
			sum_b[0][1] += (double)pos[1];
			sum_b[0][2] += (double)pos[2];
			cnt_b[0]++;
		}
		else if (pos[1] > mid_y + 0.05f * span_y)
		{
			sum_b[1][0] += (double)pos[0];
			sum_b[1][1] += (double)pos[1];
			sum_b[1][2] += (double)pos[2];
			cnt_b[1]++;
		}
	}

	for (int b = 0; b < 2; b++)
	{
		if (cnt_b[b] > 0)
		{
			const int out_idx = cache->muzzle_count++;
			cache->muzzle_local[out_idx][0] = (float)(sum_b[b][0] / (double)cnt_b[b]);
			cache->muzzle_local[out_idx][1] = (float)(sum_b[b][1] / (double)cnt_b[b]);
			cache->muzzle_local[out_idx][2] = (float)(sum_b[b][2] / (double)cnt_b[b]);
		}
	}
}

static void RT_WeaponFX_PopulateMuzzles (const QrVertex           *pose0,
                                         int                       num_verts,
                                         int                       kind,
                                         const rt_wfx_tip_stats_t *stats,
                                         rt_wfx_geom_cache_t      *cache)
{
	const float span_y = stats->max_y - stats->min_y;
	cache->muzzle_count = 0;

	if (kind == RT_WFX_LIGHTNING && span_y > 1e-3f)
	{
		RT_WeaponFX_CollectLightningMuzzles (pose0, num_verts, stats, cache);
	}
	else if (span_y > 1e-3f && (stats->center_count == 0 || kind == RT_WFX_SUPER_SHOTGUN))
	{
		RT_WeaponFX_CollectDualMuzzles (pose0, num_verts, stats, cache);
	}

	if (cache->muzzle_count == 0)
	{
		cache->muzzle_count = 1;
		cache->muzzle_local[0][0] = (float)(stats->sum_all[0] / (double)stats->tip_count);
		cache->muzzle_local[0][1] = (float)(stats->sum_all[1] / (double)stats->tip_count);
		cache->muzzle_local[0][2] = (float)(stats->sum_all[2] / (double)stats->tip_count);
		if (kind == RT_WFX_SUPER_NAILGUN && stats->max_z > cache->muzzle_local[0][2])
		{
			cache->muzzle_local[0][2] += 0.35f * (stats->max_z - cache->muzzle_local[0][2]);
		}
	}
}

static const rt_wfx_geom_cache_t *RT_WeaponFX_EnsureGeomCache (const qmodel_t *model, const aliashdr_t *hdr)
{
	if (rt_wfx_geom_cache.valid && rt_wfx_geom_cache.model == model &&
	    rt_wfx_geom_cache.hdr == hdr && model && rt_wfx_geom_cache.rtvertices == model->rtvertices)
		return &rt_wfx_geom_cache;

	rt_wfx_geom_cache = (rt_wfx_geom_cache_t){0};
	rt_wfx_geom_cache.model = model;
	rt_wfx_geom_cache.hdr = hdr;
	rt_wfx_geom_cache.rtvertices = model ? model->rtvertices : NULL;

	if (!model || !model->rtvertices || !hdr || hdr->numverts_vbo <= 0)
		return &rt_wfx_geom_cache;

	const QrVertex    *pose0 = model->rtvertices;
	rt_wfx_tip_stats_t stats;
	if (!RT_WeaponFX_FindTipStats (hdr, pose0, hdr->numverts_vbo, &stats))
		return &rt_wfx_geom_cache;

	rt_wfx_geom_cache.min_x = stats.min_x;
	rt_wfx_geom_cache.max_x = stats.max_x;
	rt_wfx_geom_cache.tip_min_y = stats.min_y;
	rt_wfx_geom_cache.tip_max_y = stats.max_y;
	rt_wfx_geom_cache.tip_min_z = stats.min_z;
	rt_wfx_geom_cache.tip_max_z = stats.max_z;
	rt_wfx_geom_cache.haze_local[0] = stats.max_x - 0.06f * (stats.max_x - stats.min_x);
	rt_wfx_geom_cache.haze_local[1] = 0.5f * (stats.min_y + stats.max_y);
	rt_wfx_geom_cache.haze_local[2] = stats.haze_max_z;
	RT_WeaponFX_PopulateMuzzles (pose0, hdr->numverts_vbo, RT_WeaponFX_ClassifyModelName (model->name),
	                             &stats, &rt_wfx_geom_cache);
	rt_wfx_geom_cache.valid = true;
	return &rt_wfx_geom_cache;
}

static void RT_WeaponFX_TestHeat_f (void)
{
	float level = Cmd_Argc () > 1 ? (float)atof (Cmd_Argv (1)) : 1.0f;
	level = CLAMP (0.0f, level, 1.0f);

	const int kind = RT_WeaponFX_ResolveActiveKind ();
	if (kind == RT_WFX_NONE)
	{
		Con_Printf ("weapon_heat: no heat-capable active weapon\n");
		return;
	}

	rt_wfx_heat[kind] = level;
	rt_wfx_last_fire_time[kind] = rt_wfx_clock - 0.35;
	rt_wfx_next_smoke_time = rt_wfx_clock;
	Con_Printf ("weapon_heat: slot %d set to %.2f\n", kind, level);
}

void RT_WeaponFX_Init (void)
{
	static qboolean is_registered = false;
	if (is_registered)
		return;
	is_registered = true;

	Cvar_RegisterVariable (&rt_weapon_heat);
	Cmd_AddCommand ("rt_test_weapon_heat", RT_WeaponFX_TestHeat_f);
}

void RT_WeaponFX_InvalidateGeomCache (void)
{
	rt_wfx_geom_cache = (rt_wfx_geom_cache_t){0};
	rt_wfx_muzzle_model = NULL;
	rt_wfx_muzzle_count = 0;
	rt_wfx_muzzle_valid = false;
}

void RT_WeaponFX_Clear (void)
{
	RT_WeaponFX_ResetHeatArray ();
	for (int i = 0; i < RT_WFX_COUNT; i++)
	{
		rt_wfx_last_fire_time[i] = 0.0;
	}
	RT_WeaponFX_InvalidateGeomCache ();

	rt_wfx_clock = 0.0;
	rt_wfx_prev_realtime = realtime;
	rt_wfx_clock_init = false;
	rt_wfx_prev_kind = RT_WFX_NONE;
	rt_wfx_prev_ammo = 0;
	rt_wfx_prev_frame = 0;
	rt_wfx_next_smoke_time = 0.0;
	for (int m = 0; m < RT_WFX_MAX_MUZZLES; m++)
	{
		rt_wfx_muzzle_world[m][0] = 0.0f;
		rt_wfx_muzzle_world[m][1] = 0.0f;
		rt_wfx_muzzle_world[m][2] = 0.0f;
	}
	rt_wfx_haze_world[0] = 0.0f;
	rt_wfx_haze_world[1] = 0.0f;
	rt_wfx_haze_world[2] = 0.0f;
	rt_wfx_muzzle_cursor = 0;
}

static void RT_WeaponFX_ResetRuntimeState (void)
{
	RT_WeaponFX_ResetHeatArray ();
	rt_wfx_prev_kind = RT_WFX_NONE;
	rt_wfx_prev_ammo = 0;
	rt_wfx_prev_frame = 0;
	rt_wfx_muzzle_count = 0;
	rt_wfx_muzzle_valid = false;
}

static void RT_WeaponFX_AccumulateFireHeat (int active_kind, int cur_ammo, int cur_frame)
{
	if (active_kind == RT_WFX_NONE || active_kind != rt_wfx_prev_kind)
	{
		return;
	}

	const rt_wfx_spec_t *spec = &rt_wfx_specs[active_kind];
	int                  rounds = 0;

	if (cur_ammo < rt_wfx_prev_ammo && (rt_wfx_prev_ammo - cur_ammo) <= 4)
	{
		rounds = rt_wfx_prev_ammo - cur_ammo;
	}
	else if (cur_frame > 0 && cur_frame != rt_wfx_prev_frame)
	{
		if (spec->continuous || cur_frame == 1)
		{
			rounds = (active_kind == RT_WFX_SUPER_SHOTGUN || active_kind == RT_WFX_SUPER_NAILGUN) ? 2 : 1;
		}
	}

	if (rounds > 0)
	{
		rt_wfx_heat[active_kind] = CLAMP (0.0f, rt_wfx_heat[active_kind] + (float)rounds * spec->heat_per_ammo, 1.0f);
		rt_wfx_last_fire_time[active_kind] = rt_wfx_clock;
	}
}

static qboolean RT_WeaponFX_ContentsIsLiquid (int contents)
{
	return contents == CONTENTS_WATER || contents == CONTENTS_SLIME || contents == CONTENTS_LAVA;
}

static qboolean RT_WeaponFX_PointInLiquid (const vec3_t pos)
{
	if (cl.worldmodel == NULL || cl.worldmodel->nodes == NULL)
		return false;

	const mleaf_t *leaf = Mod_PointInLeaf ((float *)pos, cl.worldmodel);
	return leaf != NULL && RT_WeaponFX_ContentsIsLiquid (leaf->contents);
}

static qboolean RT_WeaponFX_IsSubmerged (void)
{
	if (cl.inwater)
		return true;
	if (r_viewleaf != NULL && RT_WeaponFX_ContentsIsLiquid (r_viewleaf->contents))
		return true;
	if (r_vieworg_valid && RT_WeaponFX_PointInLiquid (r_origin))
		return true;
	if (rt_wfx_muzzle_valid && rt_wfx_muzzle_count > 0)
	{
		for (int m = 0; m < rt_wfx_muzzle_count; m++)
		{
			if (RT_WeaponFX_PointInLiquid (rt_wfx_muzzle_world[m]))
				return true;
		}
	}
	return false;
}

static void RT_WeaponFX_CoolAllWeapons (double dt)
{
	const qboolean submerged = RT_WeaponFX_IsSubmerged ();
	const float    water_cool = submerged ? 6.0f : 1.0f;
	for (int k = 1; k < RT_WFX_COUNT; k++)
	{
		if (rt_wfx_heat[k] > 0.0f && (submerged || (rt_wfx_clock - rt_wfx_last_fire_time[k]) > 0.20))
		{
			rt_wfx_heat[k] = q_max (0.0f, rt_wfx_heat[k] - rt_wfx_specs[k].cool_rate * water_cool * (float)dt);
		}
	}
}

static qboolean RT_WeaponFX_CanEmitBarrelSmoke (int active_kind)
{
	if (active_kind == RT_WFX_NONE || !CVAR_TO_BOOL (r_smoke) || RT_WeaponFX_IsSubmerged () || chase_active.value != 0.0f ||
	    PhotoCam_Active () || Observer_Active () || r_drawviewmodel.value == 0.0f ||
	    !rt_wfx_muzzle_valid || rt_wfx_muzzle_count <= 0 || rt_wfx_muzzle_model != cl.viewent.model)
	{
		return false;
	}
	return true;
}

static void RT_WeaponFX_SpawnSmokeWisp (int active_kind)
{
	const rt_wfx_spec_t *spec = &rt_wfx_specs[active_kind];
	const float          heat = rt_wfx_heat[active_kind];
	if (heat <= spec->smoke_threshold || rt_wfx_clock < rt_wfx_next_smoke_time)
		return;

	const float intensity = CLAMP (0.0f, (heat - spec->smoke_threshold) / q_max (1.0f - spec->smoke_threshold, 1e-3f), 1.0f);
	const float since_fire = (float)(rt_wfx_clock - rt_wfx_last_fire_time[active_kind]);
	const float post_fire_factor = 0.20f + 0.80f * CLAMP (0.0f, (since_fire - 0.10f) / 0.28f, 1.0f);
	float       interval = 0.15f - 0.075f * intensity;
	if (rt_wfx_muzzle_count > 1)
	{
		interval /= (0.72f * (float)rt_wfx_muzzle_count);
	}
	rt_wfx_next_smoke_time = rt_wfx_clock + (double)interval;

	const int   m_idx = (rt_wfx_muzzle_cursor++) % rt_wfx_muzzle_count;
	const float *muzzle_pos = rt_wfx_muzzle_world[m_idx];
	const float vm_scale = CVAR_TO_FLOAT (rt_viewm_scale) > 0.0f ? CVAR_TO_FLOAT (rt_viewm_scale) : 1.0f;
	const float jitter_scale = (rt_wfx_muzzle_count > 1) ? 0.70f : 1.0f;
	const float size_scale = (rt_wfx_muzzle_count > 1) ? 0.82f : 1.0f;
	vec3_t      org, vel;

	org[0] = muzzle_pos[0] + RT_WeaponFX_RandRange (-0.28f, 0.28f) * vm_scale * jitter_scale;
	org[1] = muzzle_pos[1] + RT_WeaponFX_RandRange (-0.28f, 0.28f) * vm_scale * jitter_scale;
	org[2] = muzzle_pos[2] + 0.55f * vm_scale;
	if (RT_WeaponFX_PointInLiquid (org))
		return;

	vel[0] = cl.velocity[0] * 0.30f + RT_WeaponFX_RandRange (-1.5f, 1.5f) * vm_scale * jitter_scale;
	vel[1] = cl.velocity[1] * 0.30f + RT_WeaponFX_RandRange (-1.5f, 1.5f) * vm_scale * jitter_scale;
	vel[2] = cl.velocity[2] * 0.30f + (10.0f + 4.5f * intensity) * vm_scale;

	const float size = (1.55f + 0.35f * intensity) * vm_scale * size_scale;
	const float growth = (4.8f + 1.4f * intensity) * vm_scale;
	const float lifetime = (0.75f + 0.30f * intensity) * RT_WeaponFX_RandRange (0.85f, 1.15f);
	const float alpha = (0.115f + 0.175f * intensity) * spec->smoke_alpha_scale * post_fire_factor;

	R_SmokeSpawnBarrelWisp (org, vel, size, growth, lifetime, alpha);
}

void RT_WeaponFX_Update (void)
{
	if (cls.state != ca_connected || cls.signon != SIGNONS || cl.intermission || cl.stats[STAT_HEALTH] <= 0)
	{
		RT_WeaponFX_ResetRuntimeState ();
		return;
	}

	const double rt = realtime;
	if (!rt_wfx_clock_init)
	{
		rt_wfx_prev_realtime = rt;
		rt_wfx_clock_init = true;
		return;
	}

	const qboolean frozen = cl.paused || PhotoCam_Frozen () || Observer_Frozen ();
	double         dt = rt - rt_wfx_prev_realtime;
	rt_wfx_prev_realtime = rt;
	if (frozen || dt <= 0.0)
		return;
	if (dt > 0.1)
		dt = 0.1;

	rt_wfx_clock += dt;

	const int active_kind = RT_WeaponFX_ResolveActiveKind ();
	const int cur_ammo = cl.stats[STAT_AMMO];
	const int cur_frame = cl.viewent.frame;

	if (!CVAR_TO_BOOL (rt_weapon_heat))
	{
		RT_WeaponFX_ResetHeatArray ();
		rt_wfx_prev_kind = active_kind;
		rt_wfx_prev_ammo = cur_ammo;
		rt_wfx_prev_frame = cur_frame;
		return;
	}

	RT_WeaponFX_AccumulateFireHeat (active_kind, cur_ammo, cur_frame);
	rt_wfx_prev_kind = active_kind;
	rt_wfx_prev_ammo = cur_ammo;
	rt_wfx_prev_frame = cur_frame;

	RT_WeaponFX_CoolAllWeapons (dt);

	if (RT_WeaponFX_CanEmitBarrelSmoke (active_kind))
	{
		RT_WeaponFX_SpawnSmokeWisp (active_kind);
	}
}

static void RT_WeaponFX_TransformPoint (const QrTransform *transform, const float local[3], vec3_t out_world)
{
	const float lx = local[0];
	const float ly = local[1];
	const float lz = local[2];

	out_world[0] = transform->matrix[0][0] * lx + transform->matrix[0][1] * ly + transform->matrix[0][2] * lz + transform->matrix[0][3];
	out_world[1] = transform->matrix[1][0] * lx + transform->matrix[1][1] * ly + transform->matrix[1][2] * lz + transform->matrix[1][3];
	out_world[2] = transform->matrix[2][0] * lx + transform->matrix[2][1] * ly + transform->matrix[2][2] * lz + transform->matrix[2][3];
}

void RT_WeaponFX_CaptureViewmodelMuzzle (const qmodel_t *model, const aliashdr_t *hdr, const QrTransform *transform)
{
	if (!model || !hdr || !transform)
	{
		rt_wfx_muzzle_count = 0;
		rt_wfx_muzzle_valid = false;
		return;
	}

	const rt_wfx_geom_cache_t *cache = RT_WeaponFX_EnsureGeomCache (model, hdr);
	if (!cache->valid || cache->muzzle_count <= 0)
	{
		rt_wfx_muzzle_count = 0;
		rt_wfx_muzzle_valid = false;
		return;
	}

	for (int m = 0; m < cache->muzzle_count; m++)
	{
		RT_WeaponFX_TransformPoint (transform, cache->muzzle_local[m], rt_wfx_muzzle_world[m]);
	}
	RT_WeaponFX_TransformPoint (transform, cache->haze_local, rt_wfx_haze_world);
	rt_wfx_muzzle_count = cache->muzzle_count;
	rt_wfx_muzzle_model = model;
	{
		double sx = 0.0, sy = 0.0, sz = 0.0;
		for (int m = 0; m < cache->muzzle_count; m++)
		{
			sx += (double)rt_wfx_muzzle_world[m][0];
			sy += (double)rt_wfx_muzzle_world[m][1];
			sz += (double)rt_wfx_muzzle_world[m][2];
		}
		const float inv = 1.0f / (float)cache->muzzle_count;
		const vec3_t delta = {
			(float)(sx * inv) - r_refdef.vieworg[0],
			(float)(sy * inv) - r_refdef.vieworg[1],
			(float)(sz * inv) - r_refdef.vieworg[2],
		};
		rt_wfx_muzzle_cam_fru[0] = DotProduct (delta, vpn);
		rt_wfx_muzzle_cam_fru[1] = DotProduct (delta, vright);
		rt_wfx_muzzle_cam_fru[2] = DotProduct (delta, vup);
	}
	rt_wfx_muzzle_valid = true;
}

qboolean RT_WeaponFX_GetActiveMuzzleLocal (vec3_t out_cam_fru)
{
	if (!rt_wfx_muzzle_valid || rt_wfx_muzzle_count <= 0 || rt_wfx_muzzle_model != cl.viewent.model)
		return false;

	VectorCopy (rt_wfx_muzzle_cam_fru, out_cam_fru);
	return true;
}

static float RT_WeaponFX_ComputeGlow (int kind)
{
	const rt_wfx_glow_style_t *style = RT_WeaponFX_GetGlowStyle (kind);
	if (style == NULL || style->threshold >= 1.0f)
		return 0.0f;

	const float heat = rt_wfx_heat[kind];
	if (heat <= style->threshold)
		return 0.0f;

	const float g = CLAMP (0.0f, (heat - style->threshold) / (1.0f - style->threshold), 1.0f);
	return g * g * (3.0f - 2.0f * g);
}

static int RT_WeaponFX_ValidateHeatInputs (const qmodel_t *model, const aliashdr_t *hdr,
                                           const QrVertex *poseVerts, int numVerts, int firstVert)
{
	if (!CVAR_TO_BOOL (rt_weapon_heat) || !model || !hdr || !poseVerts || numVerts <= 0 || firstVert < 0 ||
	    !model->rtvertices || firstVert + numVerts > hdr->numverts_vbo)
	{
		return RT_WFX_NONE;
	}
	const int kind = RT_WeaponFX_ClassifyModelName (model->name);
	return RT_WeaponFX_GetGlowStyle (kind) != NULL ? kind : RT_WFX_NONE;
}

static QrVertex *RT_WeaponFX_AcquireScratch (int numVerts)
{
	static THREAD_LOCAL QrVertex *heated_scratch = NULL;
	static THREAD_LOCAL int       heated_scratch_cap = 0;

	if (numVerts > heated_scratch_cap)
	{
		const int new_cap = ((numVerts + 255) / 256) * 256;
		Mem_Free (heated_scratch);
		heated_scratch = (QrVertex *)Mem_Alloc ((size_t)new_cap * sizeof (QrVertex));
		heated_scratch_cap = new_cap;
	}
	return heated_scratch;
}

static qboolean RT_WeaponFX_InBarrelCrossSection (const rt_wfx_geom_cache_t *cache, const float pos[3])
{
	const float span_y = cache->tip_max_y - cache->tip_min_y;
	if (span_y > 1e-4f &&
	    (pos[1] < cache->tip_min_y - 0.15f * span_y || pos[1] > cache->tip_max_y + 0.15f * span_y))
	{
		return false;
	}

	const float span_z = cache->tip_max_z - cache->tip_min_z;
	if (span_z > 1e-4f && pos[2] < cache->tip_min_z - 0.15f * span_z)
	{
		return false;
	}

	return true;
}

qboolean RT_WeaponFX_BuildHeatedVertices (const qmodel_t *model, const aliashdr_t *hdr, const QrVertex *poseVerts,
                                          int numVerts, int firstVert, const QrVertex **outVerts)
{
	if (!outVerts)
		return false;
	*outVerts = NULL;

	const int kind = RT_WeaponFX_ValidateHeatInputs (model, hdr, poseVerts, numVerts, firstVert);
	const rt_wfx_glow_style_t *style = RT_WeaponFX_GetGlowStyle (kind);
	if (style == NULL)
		return false;

	const float tip_glow = RT_WeaponFX_ComputeGlow (kind);
	if (tip_glow <= 1e-4f)
		return false;

	const rt_wfx_geom_cache_t *cache = RT_WeaponFX_EnsureGeomCache (model, hdr);
	if (!cache->valid)
		return false;

	const float span_x = cache->max_x - cache->min_x;
	const float front_zone = style->front_frac * span_x;
	if (!(front_zone > 1e-4f))
		return false;

	const float    front_start = cache->max_x - front_zone;
	const float    r_lin = style->r_peak * tip_glow;
	const float    g_lin = style->g_peak * tip_glow * tip_glow;
	const float    b_lin = style->b_peak * tip_glow * tip_glow;
	const uint8_t  r = (uint8_t)CLAMP (0, (int)(255.0f * sqrtf (CLAMP (0.0f, r_lin, 1.0f)) + 0.5f), 255);
	const uint8_t  gg = (uint8_t)CLAMP (0, (int)(255.0f * sqrtf (CLAMP (0.0f, g_lin, 1.0f)) + 0.5f), 255);
	const uint8_t  b = (uint8_t)CLAMP (0, (int)(255.0f * sqrtf (CLAMP (0.0f, b_lin, 1.0f)) + 0.5f), 255);
	const uint32_t cold_color = RT_PackColorToUint32 (r, gg, b, 0u);
	const float    a_tip_now = RT_WFX_GLOW_ALPHA_MIN + (style->a_tip - RT_WFX_GLOW_ALPHA_MIN) * (0.65f + 0.35f * tip_glow);

	QrVertex       *heated_scratch = RT_WeaponFX_AcquireScratch (numVerts);
	const QrVertex *pose0_verts = model->rtvertices + firstVert;
	for (int i = 0; i < numVerts; i++)
	{
		heated_scratch[i] = poseVerts[i];
		const float *p0 = pose0_verts[i].position;
		const float  t = CLAMP (0.0f, (p0[0] - front_start) / front_zone, 1.0f);
		if (t <= 1e-4f || !RT_WeaponFX_InBarrelCrossSection (cache, p0))
		{
			heated_scratch[i].packedColor = cold_color;
		}
		else
		{
			const float   a_mask = RT_WFX_GLOW_ALPHA_MIN + (a_tip_now - RT_WFX_GLOW_ALPHA_MIN) * t;
			const uint8_t a = (uint8_t)CLAMP (0, (int)(255.0f * a_mask + 0.5f), 255);
			heated_scratch[i].packedColor = RT_PackColorToUint32 (r, gg, b, a);
		}
	}

	*outVerts = heated_scratch;
	return true;
}

static qboolean RT_WeaponFX_CanShowHeatHaze (void)
{
	if (cls.state != ca_connected || cls.signon != SIGNONS || cl.intermission || cl.stats[STAT_HEALTH] <= 0)
		return false;

	if (!CVAR_TO_BOOL (rt_weapon_heat) || chase_active.value != 0.0f || r_drawviewmodel.value == 0.0f ||
	    PhotoCam_Active () || Observer_Active ())
	{
		return false;
	}

	if (RT_WeaponFX_IsSubmerged () || !rt_wfx_muzzle_valid || rt_wfx_muzzle_count <= 0 ||
	    rt_wfx_muzzle_model != cl.viewent.model)
	{
		return false;
	}

	return true;
}

qboolean RT_WeaponFX_GetHeatHaze (vec3_t outOrigin, float *outRadius, float *outHeight, float *outStrength)
{
	if (!outOrigin || !outRadius || !outHeight || !outStrength)
		return false;

	if (!RT_WeaponFX_CanShowHeatHaze ())
		return false;

	const int                  kind = RT_WeaponFX_ResolveActiveKind ();
	const rt_wfx_glow_style_t *style = RT_WeaponFX_GetGlowStyle (kind);
	const float                tip_glow = RT_WeaponFX_ComputeGlow (kind);
	if (style == NULL || tip_glow <= 1e-4f)
		return false;

	vec3_t center;
	VectorCopy (rt_wfx_haze_world, center);
	if (RT_WeaponFX_PointInLiquid (center))
		return false;

	const float vm_scale = CVAR_TO_FLOAT (rt_viewm_scale) > 0.0f ? CVAR_TO_FLOAT (rt_viewm_scale) : 1.0f;
	VectorCopy (center, outOrigin);
	*outRadius = style->haze_radius * vm_scale;
	*outHeight = style->haze_height * vm_scale;
	*outStrength = style->haze_strength * tip_glow;
	return true;
}
