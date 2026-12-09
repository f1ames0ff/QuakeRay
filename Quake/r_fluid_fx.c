// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//

#include "quakedef.h"
#include "photocam.h"
#include "observer.h"
#include "r_fluid_fx.h"
#include "r_fluid_fx_math.h"

#include <math.h>
#include <string.h>

extern cvar_t r_particles;

cvar_t rt_fluid_splashes = {"rt_fluid_splashes", "1", CVAR_ARCHIVE};

/* Main-thread only: updated during CL_RelinkEntities, CL_ParseTEnt, and map load/clear. */
static fluid_entity_state_t  s_entity_states[MAX_EDICTS];
static fluid_splash_budget_t s_splash_budget;
static const qmodel_t       *s_prev_axe_model = NULL;
static int                   s_prev_axe_frame = -1;

static int FluidFX_Enabled (void)
{
	return CVAR_TO_BOOL (rt_fluid_splashes) &&
	       CVAR_TO_INT32 (r_particles) != 0 &&
	       vulkan_globals.instance != NULL &&
	       cl.worldmodel != NULL &&
	       cl.worldmodel->nodes != NULL &&
	       cl.worldmodel->leafs != NULL;
}

static int32_t ContentsToMediumKind (int contents)
{
	if (contents == CONTENTS_WATER)
		return QR_PARTICLE_MEDIUM_WATER;
	if (contents == CONTENTS_SLIME)
		return QR_PARTICLE_MEDIUM_SLIME;
	if (contents == CONTENTS_LAVA)
		return QR_PARTICLE_MEDIUM_LAVA;
	return QR_PARTICLE_MEDIUM_AIR;
}

static int SampleWorldMediumKind (const float pos[3], void *unused)
{
	(void)unused;
	if (cl.worldmodel == NULL || cl.worldmodel->nodes == NULL || cl.worldmodel->leafs == NULL)
		return QR_PARTICLE_MEDIUM_AIR;

	vec3_t pt;
	VectorCopy (pos, pt);
	const mleaf_t *leaf = Mod_PointInLeaf (pt, cl.worldmodel);
	if (leaf == NULL)
		return QR_PARTICLE_MEDIUM_AIR;
	return ContentsToMediumKind (leaf->contents);
}

static float ClampUnit (float v, float lo, float hi)
{
	if (!isfinite (v))
		return lo;
	if (v < lo)
		return lo;
	if (v > hi)
		return hi;
	return v;
}

static void ResetEntityAndAxeState (int clear_volumes)
{
	memset (s_entity_states, 0, sizeof (s_entity_states));
	R_FluidFX_ResetBudget (&s_splash_budget, 1);
	s_prev_axe_model = NULL;
	s_prev_axe_frame = -1;
	if (clear_volumes && vulkan_globals.instance != NULL)
		qrSetMediumVolumes (vulkan_globals.instance, 0u, NULL);
}

static void ResolveLinearLiquidTint (int32_t medium, QrBool32 *out_use_custom, QrFloat3D *out_color)
{
	float srgb[3] = {1.0f, 1.0f, 1.0f};
	if (medium == QR_PARTICLE_MEDIUM_WATER)
	{
		RT_GetWaterColor (srgb);
	}
	else if (medium == QR_PARTICLE_MEDIUM_SLIME)
	{
		RT_GetAcidColor (srgb);
	}
	else
	{
		*out_use_custom = QR_FALSE;
		memset (out_color, 0, sizeof (*out_color));
		return;
	}

	*out_use_custom = QR_TRUE;
	for (int i = 0; i < 3; i++)
	{
		const float c = ClampUnit (srgb[i], 0.01f, 1.0f);
		out_color->data[i] = c * c;
	}
}

static void SubmitLiquidSplash (int32_t medium, const float hit_pos[3], const float normal[3],
                                const float velocity[3], float size_scale, float impact_energy,
                                QrLiquidSplashFlags extra_flags)
{
	if (!FluidFX_Enabled () || hit_pos == NULL || normal == NULL)
		return;

	if (medium != QR_PARTICLE_MEDIUM_WATER &&
	    medium != QR_PARTICLE_MEDIUM_SLIME &&
	    medium != QR_PARTICLE_MEDIUM_LAVA)
		return;

	if (!R_FluidFX_TryAcceptSplashBudget (&s_splash_budget, hit_pos, medium, impact_energy, cl.time))
		return;

	vec3_t safe_pos = {
		hit_pos[0] + 2.0f * normal[0],
		hit_pos[1] + 2.0f * normal[1],
		hit_pos[2] + 2.0f * normal[2],
	};

	QrLiquidSplashInfo splash;
	memset (&splash, 0, sizeof (splash));
	splash.medium = (QrParticleMediumKind)medium;
	splash.origin.data[0] = hit_pos[0];
	splash.origin.data[1] = hit_pos[1];
	splash.origin.data[2] = hit_pos[2];
	splash.normal.data[0] = normal[0];
	splash.normal.data[1] = normal[1];
	splash.normal.data[2] = normal[2];
	if (velocity != NULL)
	{
		splash.velocity.data[0] = velocity[0];
		splash.velocity.data[1] = velocity[1];
		splash.velocity.data[2] = velocity[2];
	}
	splash.cluster = (uint32_t)RT_ParticleClusterAt (safe_pos);
	splash.sizeScale = size_scale;
	splash.impactEnergy = impact_energy;
	splash.emissionScale = 1.0f;
	ResolveLinearLiquidTint (medium, &splash.useCustomColor, &splash.customColor);
	splash.flags = extra_flags;

	if (medium == QR_PARTICLE_MEDIUM_SLIME)
	{
		vec3_t delta;
		VectorSubtract (hit_pos, r_refdef.vieworg, delta);
		if (VectorLength (delta) < 96.0f)
			splash.flags |= QR_LIQUID_SPLASH_SCREEN_DROPS_BIT;
	}

	qrSpawnLiquidSplash (vulkan_globals.instance, &splash);
}

static int FindTransitionOnSegment (const float start[3], const float end[3],
                                      float out_hit_pos[3], float out_normal[3],
                                      int32_t *out_medium)
{
	vec3_t delta;
	VectorSubtract (end, start, delta);
	const float len = VectorLength (delta);
	if (len <= 1e-4f || len > 4096.0f)
		return 0;

	int steps = (int)ceilf (len / 8.0f);
	if (steps < 1)
		steps = 1;
	if (steps > 512)
		steps = 512;

	float   prev_pt[3] = {start[0], start[1], start[2]};
	int32_t prev_k = SampleWorldMediumKind (prev_pt, NULL);
	for (int s = 1; s <= steps; s++)
	{
		const float t = (float)s / (float)steps;
		float       cur_pt[3] = {
			start[0] + delta[0] * t,
			start[1] + delta[1] * t,
			start[2] + delta[2] * t,
		};
		const int32_t cur_k = SampleWorldMediumKind (cur_pt, NULL);
		if ((prev_k == QR_PARTICLE_MEDIUM_AIR) != (cur_k == QR_PARTICLE_MEDIUM_AIR))
		{
			int     air_to_liq = 0;
			int32_t surf_k = QR_PARTICLE_MEDIUM_AIR;
			if (!R_FluidFX_BinarySearchCrossing (SampleWorldMediumKind, NULL, prev_pt, cur_pt,
			                                     prev_k, cur_k, out_hit_pos, &surf_k, &air_to_liq))
			{
				return 0;
			}
			float air_hint[3] = {0.0f, 0.0f, 1.0f};
			if (air_to_liq)
			{
				air_hint[0] = -delta[0];
				air_hint[1] = -delta[1];
				air_hint[2] = -delta[2];
			}
			else
			{
				air_hint[0] = delta[0];
				air_hint[1] = delta[1];
				air_hint[2] = delta[2];
			}
			R_FluidFX_ProbeSurfaceNormal (SampleWorldMediumKind, NULL, out_hit_pos, air_hint, out_normal);
			*out_medium = surf_k;
			return 1;
		}
		VectorCopy (cur_pt, prev_pt);
		prev_k = cur_k;
	}
	return 0;
}

void R_FluidFX_Init (void)
{
	Cvar_RegisterVariable (&rt_fluid_splashes);
	ResetEntityAndAxeState (0);
}

void R_FluidFX_Clear (void)
{
	ResetEntityAndAxeState (1);
}

void R_FluidFX_OnMapLoad (void)
{
	ResetEntityAndAxeState (1);

	if (vulkan_globals.instance == NULL || cl.worldmodel == NULL ||
	    cl.worldmodel->leafs == NULL || cl.worldmodel->numleafs <= 0)
		return;

	const int      num_leafs = cl.worldmodel->numleafs;
	const qboolean have_edge_leaf = (cl.worldmodel->numleafs_lump > num_leafs);
	size_t         capacity = 0u;
	for (int i = 1; i <= num_leafs; i++)
	{
		if (i == num_leafs && !have_edge_leaf)
			continue;
		if (ContentsToMediumKind (cl.worldmodel->leafs[i].contents) != QR_PARTICLE_MEDIUM_AIR)
			capacity++;
	}
	if (capacity == 0u)
		return;

	fluid_leaf_box_t *boxes = (fluid_leaf_box_t *)Mem_Alloc (capacity * sizeof (fluid_leaf_box_t));
	size_t            box_count = 0u;
	for (int i = 1; i <= num_leafs; i++)
	{
		if (i == num_leafs && !have_edge_leaf)
			continue;
		const mleaf_t *leaf = &cl.worldmodel->leafs[i];
		const int32_t  kind = ContentsToMediumKind (leaf->contents);
		if (kind == QR_PARTICLE_MEDIUM_AIR)
			continue;

		fluid_leaf_box_t *b = &boxes[box_count++];
		b->kind = kind;
		b->mins[0] = leaf->minmaxs[0];
		b->mins[1] = leaf->minmaxs[1];
		b->mins[2] = leaf->minmaxs[2];
		b->maxs[0] = leaf->minmaxs[3];
		b->maxs[1] = leaf->minmaxs[4];
		b->maxs[2] = leaf->minmaxs[5];
	}

	QrMediumVolume vols[QR_MAX_MEDIUM_VOLUMES];
	const uint32_t vol_count = R_FluidFX_MergeLeafBoxes (boxes, box_count, vols, QR_MAX_MEDIUM_VOLUMES);
	Mem_Free (boxes);

	if (vol_count > 0u)
		qrSetMediumVolumes (vulkan_globals.instance, vol_count, vols);
}

void R_FluidFX_BeginFrame (void)
{
	R_FluidFX_ResetBudget (&s_splash_budget, 0);
}

static void ComputeEntitySampleBounds (int entnum, const entity_t *ent,
                                       float out_feet[3], float out_center[3],
                                       float out_top[3], float *out_rad_xy,
                                       float *out_height)
{
	if (entnum == cl.viewentity)
	{
		out_feet[0] = ent->origin[0];
		out_feet[1] = ent->origin[1];
		out_feet[2] = ent->origin[2] - 22.0f;
		out_center[0] = ent->origin[0];
		out_center[1] = ent->origin[1];
		out_center[2] = ent->origin[2] + 4.0f;
		out_top[0] = ent->origin[0];
		out_top[1] = ent->origin[1];
		out_top[2] = ent->origin[2] + 26.0f;
		*out_rad_xy = 16.0f;
		*out_height = 48.0f;
		return;
	}

	const qmodel_t *m = ent->model;
	float           dx = m->maxs[0] - m->mins[0];
	float           dy = m->maxs[1] - m->mins[1];
	float           dz = m->maxs[2] - m->mins[2];
	if (dx <= 1.0f && dy <= 1.0f && dz <= 1.0f)
	{
		VectorCopy (ent->origin, out_feet);
		VectorCopy (ent->origin, out_center);
		VectorCopy (ent->origin, out_top);
		*out_rad_xy = 6.0f;
		*out_height = 8.0f;
		return;
	}

	const float mid_x = ent->origin[0] + 0.5f * (m->mins[0] + m->maxs[0]);
	const float mid_y = ent->origin[1] + 0.5f * (m->mins[1] + m->maxs[1]);
	const float z_min = ent->origin[2] + m->mins[2];
	const float z_max = ent->origin[2] + m->maxs[2];
	const float rad_xy = ClampUnit (0.5f * fmaxf (dx, dy), 5.0f, 56.0f);
	const float height = ClampUnit (dz, 6.0f, 96.0f);

	out_feet[0] = mid_x;
	out_feet[1] = mid_y;
	out_feet[2] = (m->type == mod_brush) ? (z_min + 2.0f) : z_min;
	out_center[0] = mid_x;
	out_center[1] = mid_y;
	out_center[2] = 0.5f * (z_min + z_max);
	out_top[0] = mid_x;
	out_top[1] = mid_y;
	out_top[2] = z_max;
	*out_rad_xy = rad_xy;
	*out_height = height;
}

static int ShouldSkipEntityTracking (int entnum, const entity_t *ent)
{
	if (!FluidFX_Enabled () || cl.paused || PhotoCam_Frozen () || Observer_Frozen ())
		return 1;
	if (entnum <= 0 || entnum >= MAX_EDICTS || ent == NULL || ent->model == NULL)
		return 1;
	if (ent->model->type == mod_brush &&
	    ent->origin[0] == 0.0f && ent->origin[1] == 0.0f && ent->origin[2] == 0.0f)
		return 1;
	return 0;
}

static void TryFastProjectileSurfaceTrace (const entity_t *ent,
                                           const float prev_center[3],
                                           const float center[3],
                                           float rad_xy,
                                           double prev_time)
{
	if (ent->model->type != mod_alias || cl.time <= prev_time || (cl.time - prev_time) > 0.25)
		return;

	vec3_t delta;
	VectorSubtract (center, prev_center, delta);
	const float dist = VectorLength (delta);
	if (dist > 16.0f && dist <= 256.0f)
	{
		const float scale = ClampUnit (rad_xy / 20.0f, 0.25f, 1.2f);
		R_FluidFX_OnHitscanTrace (prev_center, center, scale, 1.15f);
	}
}

void R_FluidFX_TrackEntity (int entnum, const entity_t *ent)
{
	if (ShouldSkipEntityTracking (entnum, ent))
		return;

	fluid_entity_sample_t sample;
	memset (&sample, 0, sizeof (sample));
	ComputeEntitySampleBounds (entnum, ent, sample.feet, sample.center, sample.top,
	                           &sample.radius_xy, &sample.height);

	fluid_entity_state_t *st = &s_entity_states[entnum];
	float                 prev_center[3];
	VectorCopy (st->prev_center, prev_center);
	const uint8_t was_valid = st->valid;
	const int32_t prev_feet_kind = st->prev_feet_kind;
	const double  prev_time = st->last_update_time;

	sample.feet_kind = SampleWorldMediumKind (sample.feet, NULL);
	sample.top_kind = SampleWorldMediumKind (sample.top, NULL);
	float above_top[3] = {sample.top[0], sample.top[1], sample.top[2] + 10.0f};
	sample.top_above_kind = SampleWorldMediumKind (above_top, NULL);
	sample.time_now = cl.time;

	fluid_entity_action_t action;
	R_FluidFX_EvaluateEntityCrossing (st, &sample, &action);

	if (action.kind != FLUID_ACTION_NONE)
	{
		float   hit_pos[3], normal[3];
		int32_t surf_kind = QR_PARTICLE_MEDIUM_AIR;
		if (FindTransitionOnSegment (action.seg_start, action.seg_end, hit_pos, normal, &surf_kind))
		{
			SubmitLiquidSplash (surf_kind, hit_pos, normal, action.velocity,
			                    action.size_scale, action.impact_energy, action.flags);
		}
		return;
	}

	if (was_valid && prev_feet_kind == QR_PARTICLE_MEDIUM_AIR &&
	    sample.feet_kind == QR_PARTICLE_MEDIUM_AIR)
	{
		TryFastProjectileSurfaceTrace (ent, prev_center, sample.center, sample.radius_xy, prev_time);
	}
}

static int CanCheckAxeSplash (void)
{
	return FluidFX_Enabled () && cls.state == ca_connected && cls.signon == SIGNONS &&
	       !cl.intermission && cl.stats[STAT_HEALTH] > 0 && !cl.paused &&
	       !PhotoCam_Frozen () && !Observer_Frozen ();
}

void R_FluidFX_CheckAxeSplash (void)
{
	if (!CanCheckAxeSplash ())
	{
		s_prev_axe_model = NULL;
		s_prev_axe_frame = -1;
		return;
	}

	const int       weap_idx = cl.stats[STAT_WEAPON];
	const qmodel_t *vm = (weap_idx > 0 && weap_idx < MAX_MODELS) ? cl.model_precache[weap_idx] : cl.viewent.model;
	const int       cur_frame = cl.stats[STAT_WEAPONFRAME];
	if (vm == NULL || strstr (vm->name, "axe") == NULL)
	{
		s_prev_axe_model = vm;
		s_prev_axe_frame = cur_frame;
		return;
	}

	const qboolean same_model = (s_prev_axe_model == vm);
	const qboolean swing_impact =
		same_model && cur_frame != s_prev_axe_frame && (cur_frame == 1 || cur_frame == 5);
	s_prev_axe_model = vm;
	s_prev_axe_frame = cur_frame;

	if (!swing_impact)
		return;

	vec3_t fwd, right, up, end_pos;
	AngleVectors (r_refdef.viewangles, fwd, right, up);
	VectorMA (r_refdef.vieworg, 68.0f, fwd, end_pos);
	R_FluidFX_OnHitscanTrace (r_refdef.vieworg, end_pos, 0.60f, 1.15f);
}

void R_FluidFX_OnHitscanTrace (const float start[3], const float end[3],
                               float size_scale, float impact_energy)
{
	if (!FluidFX_Enabled () || start == NULL || end == NULL)
		return;

	float   hit_pos[3], normal[3];
	int32_t surf_kind = QR_PARTICLE_MEDIUM_AIR;
	if (!FindTransitionOnSegment (start, end, hit_pos, normal, &surf_kind))
		return;

	vec3_t dir, vel;
	VectorSubtract (end, start, dir);
	if (VectorNormalize (dir) > 1e-4f)
		VectorScale (dir, 140.0f, vel);
	else
		VectorCopy (vec3_origin, vel);

	SubmitLiquidSplash (surf_kind, hit_pos, normal, vel, size_scale, impact_energy, 0u);
}

void R_FluidFX_OnGunshot (const float hit_pos[3], int count)
{
	if (!FluidFX_Enabled () || hit_pos == NULL)
		return;

	const float scale = ClampUnit (0.34f + 0.012f * (float)count, 0.35f, 0.80f);
	const int32_t hit_kind = SampleWorldMediumKind (hit_pos, NULL);
	if (cls.signon == SIGNONS && SampleWorldMediumKind (r_refdef.vieworg, NULL) == QR_PARTICLE_MEDIUM_AIR)
	{
		vec3_t delta, fwd, right, up;
		VectorSubtract (hit_pos, r_refdef.vieworg, delta);
		const float dist = VectorLength (delta);
		if (dist > 8.0f && dist < 2048.0f)
		{
			AngleVectors (r_refdef.viewangles, fwd, right, up);
			if (DotProduct (delta, fwd) / dist > 0.65f)
			{
				float   surf_pos[3], normal[3];
				int32_t surf_kind = QR_PARTICLE_MEDIUM_AIR;
				if (FindTransitionOnSegment (r_refdef.vieworg, hit_pos, surf_pos, normal, &surf_kind))
				{
					vec3_t dir, vel;
					VectorScale (delta, 1.0f / dist, dir);
					VectorScale (dir, 180.0f, vel);
					SubmitLiquidSplash (surf_kind, surf_pos, normal, vel, scale, 1.15f, 0u);
					return;
				}
			}
		}
	}

	if (hit_kind != QR_PARTICLE_MEDIUM_AIR)
	{
		float up_end[3] = {hit_pos[0], hit_pos[1], hit_pos[2] + 192.0f};
		float surf_pos[3], normal[3];
		int32_t surf_kind = QR_PARTICLE_MEDIUM_AIR;
		if (FindTransitionOnSegment (hit_pos, up_end, surf_pos, normal, &surf_kind))
		{
			SubmitLiquidSplash (surf_kind, surf_pos, normal, NULL, scale, 1.05f, 0u);
		}
	}
}

void R_FluidFX_OnSpikeImpact (const float pos[3], int super_spike)
{
	R_FluidFX_OnProjectileImpact (pos, super_spike ? 0.50f : 0.36f, super_spike ? 1.25f : 1.00f);
}

void R_FluidFX_OnProjectileImpact (const float pos[3], float size_scale, float impact_energy)
{
	if (!FluidFX_Enabled () || pos == NULL)
		return;

	if (SampleWorldMediumKind (pos, NULL) == QR_PARTICLE_MEDIUM_AIR)
		return;

	float   up_end[3] = {pos[0], pos[1], pos[2] + 96.0f};
	float   surf_pos[3], normal[3];
	int32_t surf_kind = QR_PARTICLE_MEDIUM_AIR;
	if (FindTransitionOnSegment (pos, up_end, surf_pos, normal, &surf_kind))
	{
		SubmitLiquidSplash (surf_kind, surf_pos, normal, NULL, size_scale, impact_energy, 0u);
	}
}

void R_FluidFX_OnBeam (const float start[3], const float end[3])
{
	R_FluidFX_OnHitscanTrace (start, end, 0.55f, 1.30f);
}

void R_FluidFX_OnExplosion (const float org[3], float radius, int is_tar)
{
	if (!FluidFX_Enabled () || org == NULL || radius <= 0.0f)
		return;

	const float base_scale = is_tar ? 2.5f : 2.2f;
	const float base_energy = is_tar ? 2.3f : 2.0f;
	const int32_t org_kind = SampleWorldMediumKind (org, NULL);

	float   probe_end[3], hit_pos[3], normal[3];
	int32_t surf_kind = QR_PARTICLE_MEDIUM_AIR;
	if (org_kind != QR_PARTICLE_MEDIUM_AIR)
	{
		probe_end[0] = org[0];
		probe_end[1] = org[1];
		probe_end[2] = org[2] + radius;
		if (!FindTransitionOnSegment (org, probe_end, hit_pos, normal, &surf_kind))
			return;
	}
	else
	{
		probe_end[0] = org[0];
		probe_end[1] = org[1];
		probe_end[2] = org[2] - radius * 0.85f;
		if (!FindTransitionOnSegment (org, probe_end, hit_pos, normal, &surf_kind))
			return;
	}

	vec3_t delta;
	VectorSubtract (hit_pos, org, delta);
	const float dist = VectorLength (delta);
	const float atten = ClampUnit (1.0f - (dist / (radius * 1.15f)) * 0.55f, 0.45f, 1.0f);
	SubmitLiquidSplash (surf_kind, hit_pos, normal, NULL,
	                    base_scale * atten, base_energy * atten, 0u);
}

void R_FluidFX_OnLavaSplash (const float org[3])
{
	if (!FluidFX_Enabled () || org == NULL)
		return;

	static const float kUp[3] = {0.0f, 0.0f, 1.0f};
	static const float kOffsets[4][2] = {
		{32.0f, 0.0f},
		{-32.0f, 0.0f},
		{0.0f, 32.0f},
		{0.0f, -32.0f},
	};

	float   surf_pos[3] = {org[0], org[1], org[2]};
	float   normal[3] = {0.0f, 0.0f, 1.0f};
	int32_t surf_kind = SampleWorldMediumKind (org, NULL);
	if (surf_kind == QR_PARTICLE_MEDIUM_AIR)
		surf_kind = QR_PARTICLE_MEDIUM_LAVA;

	float   probe_hi[3] = {org[0], org[1], org[2] + 64.0f};
	float   probe_lo[3] = {org[0], org[1], org[2] - 64.0f};
	float   found_pos[3], found_normal[3];
	int32_t found_kind = QR_PARTICLE_MEDIUM_AIR;
	if (FindTransitionOnSegment (probe_hi, probe_lo, found_pos, found_normal, &found_kind))
	{
		VectorCopy (found_pos, surf_pos);
		VectorCopy (found_normal, normal);
		surf_kind = found_kind;
	}
	else
	{
		VectorCopy (kUp, normal);
	}

	SubmitLiquidSplash (surf_kind, surf_pos, normal, NULL, 2.4f, 2.2f, 0u);
	for (int i = 0; i < 4; i++)
	{
		float ring_pos[3] = {
			surf_pos[0] + kOffsets[i][0],
			surf_pos[1] + kOffsets[i][1],
			surf_pos[2],
		};
		SubmitLiquidSplash (surf_kind, ring_pos, normal, NULL, 1.4f, 1.6f, 0u);
	}
}
