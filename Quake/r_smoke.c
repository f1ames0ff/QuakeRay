/*
Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>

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

#include "quakedef.h"
#include "gl_heap.h"
#include "photocam.h"
#include "observer.h"

extern cvar_t r_smoke;
extern cvar_t rt_viewm_scale;

#define SMOKE_MAXPUFFS        2048
#define BARREL_SMOKE_MAXPUFFS 64

typedef struct smokePuff_s
{
	vec3_t      org;
	vec3_t      vel;

	int         cluster;

	float       birth;
	float       lifeJitter;

	float       sizeScale;
	float       sizeJitter;

	float       seed;
	float       alphaScale;
} smokePuff_t;

typedef struct barrelSmokeWisp_s
{
	vec3_t org;
	vec3_t vel;

	int cluster;

	float age;
	float lifetime;

	float size;
	float growth;

	float seed;
	float alpha;
	float density;

	byte color[3];
} barrelSmokeWisp_t;

static smokePuff_t       smoke_puffs[SMOKE_MAXPUFFS];
static int               smoke_count;
static int               smoke_sorted[SMOKE_MAXPUFFS];

static barrelSmokeWisp_t barrel_smoke_puffs[BARREL_SMOKE_MAXPUFFS];
static int               barrel_smoke_count;
static int               barrel_smoke_sorted[BARREL_SMOKE_MAXPUFFS];

cvar_t r_smoke         = {"r_smoke", "2", CVAR_ARCHIVE};
cvar_t r_smoke_max     = {"r_smoke_max", "2048", CVAR_ARCHIVE};
cvar_t r_smoke_life    = {"r_smoke_life", "1.8", CVAR_ARCHIVE};
cvar_t r_smoke_size    = {"r_smoke_size", "16", CVAR_ARCHIVE};
cvar_t r_smoke_growth  = {"r_smoke_growth", "88", CVAR_ARCHIVE};
cvar_t r_smoke_alpha   = {"r_smoke_alpha", "1", CVAR_ARCHIVE};
cvar_t r_smoke_density = {"r_smoke_density", "1.6", CVAR_ARCHIVE};
cvar_t r_smoke_color   = {"r_smoke_color", "0.4 0.4 0.4", CVAR_ARCHIVE};
cvar_t r_smoke_drift   = {"r_smoke_drift", "128", CVAR_ARCHIVE};
cvar_t r_smoke_rise    = {"r_smoke_rise", "64", CVAR_ARCHIVE};
cvar_t r_smoke_damp    = {"r_smoke_damp", "5", CVAR_ARCHIVE};
cvar_t r_smoke_spacing = {"r_smoke_spacing", "5", CVAR_ARCHIVE};

cvar_t r_smoke_shape      = {"r_smoke_shape", "0.05", CVAR_ARCHIVE};
cvar_t r_smoke_medium     = {"r_smoke_medium", "0.1", CVAR_ARCHIVE};
cvar_t r_smoke_detail     = {"r_smoke_detail", "0.1", CVAR_ARCHIVE};
cvar_t r_smoke_wind       = {"r_smoke_wind", "8", CVAR_ARCHIVE};
cvar_t r_smoke_displace   = {"r_smoke_displace", "1.0", CVAR_ARCHIVE};
cvar_t r_smoke_breakup    = {"r_smoke_breakup", "0.25", CVAR_ARCHIVE};
cvar_t r_smoke_edge_power = {"r_smoke_edge_power", "2", CVAR_ARCHIVE};
cvar_t r_smoke_edge_gain  = {"r_smoke_edge_gain", "1", CVAR_ARCHIVE};

static void R_SmokePuff_f (void);

#define SMOKE_TRAIL_SCALE_ROCKET   0.22f
#define SMOKE_TRAIL_SCALE_LAVABALL 0.25f
#define SMOKE_TRAIL_SCALE_GRENADE  0.18f

static float SmokeRandom (void)
{
	return (rand () & 0x7FFF) / 32767.0f;
}

static float SmokeRandomRange (float lo, float hi)
{
	return lo + (hi - lo) * SmokeRandom ();
}

static qboolean R_SmokePointInSolid (const vec3_t pos)
{
	if (cl.worldmodel == NULL || cl.worldmodel->nodes == NULL)
		return false;

	return Mod_PointInLeaf ((float *)pos, cl.worldmodel)->contents == CONTENTS_SOLID;
}

static qboolean R_SmokePointInLiquid (const vec3_t pos)
{
	if (cl.worldmodel == NULL || cl.worldmodel->nodes == NULL)
		return false;

	const int contents = Mod_PointInLeaf ((float *)pos, cl.worldmodel)->contents;
	return contents == CONTENTS_WATER || contents == CONTENTS_SLIME || contents == CONTENTS_LAVA;
}

static void R_SmokeGetColor (float out[3])
{
	if (sscanf (r_smoke_color.string, "%f %f %f", &out[0], &out[1], &out[2]) != 3)
	{
		out[0] = out[1] = out[2] = 0.45f;
	}

	for (int i = 0; i < 3; i++)
		out[i] = CLAMP (0.0f, out[i], 1.0f);
}

static int R_SmokeGetMax (void)
{
	return CLAMP (0, CVAR_TO_INT32 (r_smoke_max), SMOKE_MAXPUFFS);
}

int R_SmokeGetMode (void)
{
	const int mode = (int)floorf (r_smoke.value + 0.5f);
	if (mode <= 0)
		return 0;
	if (mode == 1)
		return 1;
	return 2;
}

static int R_SmokeOldest (void)
{
	int oldest = 0;

	for (int i = 1; i < smoke_count; i++)
	{
		if (smoke_puffs[i].birth < smoke_puffs[oldest].birth)
			oldest = i;
	}

	return oldest;
}

static void R_SmokeSpawn (const vec3_t org, const vec3_t vel, float sizeScale, float alphaScale)
{
	int index;
	int max;

	if (R_SmokePointInSolid (org))
		return;

	max = R_SmokeGetMax ();
	if (max <= 0)
		return;

	if (smoke_count < max)
		index = smoke_count++;
	else
		index = R_SmokeOldest ();

	smokePuff_t *p = &smoke_puffs[index];

	VectorCopy (org, p->org);
	VectorCopy (vel, p->vel);
	p->cluster = RT_ParticleClusterAt (org);

	p->birth      = (float)cl.time;
	p->lifeJitter = SmokeRandomRange (0.75f, 1.25f);
	p->sizeScale  = q_max (0.01f, sizeScale);
	p->sizeJitter = SmokeRandomRange (0.7f, 1.3f);
	p->seed       = SmokeRandom ();
	p->alphaScale = CLAMP (0.0f, alphaScale, 1.5f);
}

void R_SmokeSpawnBarrelWisp (const vec3_t org, const vec3_t vel, float size, float growth, float lifetime, float alpha)
{
	int index;

	if (!CVAR_TO_BOOL (r_smoke) || lifetime <= 0.0f || alpha <= 0.0f || R_SmokePointInLiquid (org))
		return;

	if (barrel_smoke_count < BARREL_SMOKE_MAXPUFFS)
	{
		index = barrel_smoke_count++;
	}
	else
	{
		index = 0;
		float best_progress = -1.0f;
		for (int i = 0; i < barrel_smoke_count; i++)
		{
			const float progress = barrel_smoke_puffs[i].age / q_max (barrel_smoke_puffs[i].lifetime, 1e-4f);
			if (progress > best_progress)
			{
				best_progress = progress;
				index = i;
			}
		}
	}

	int cluster = RT_ParticleClusterAt (org);
	if (cluster <= 0)
		cluster = RT_ParticleClusterAt (r_origin);

	barrelSmokeWisp_t *p = &barrel_smoke_puffs[index];
	VectorCopy (org, p->org);
	VectorCopy (vel, p->vel);
	p->cluster  = cluster;
	p->age      = 0.0f;
	p->lifetime = lifetime;
	p->size     = q_max (0.15f, size);
	p->growth   = q_max (0.0f, growth);
	p->seed     = SmokeRandom ();
	p->alpha    = CLAMP (0.0f, alpha, 1.0f);
	p->density  = 1.35f;
	p->color[0] = 178;
	p->color[1] = 182;
	p->color[2] = 190;
}

void R_SmokeInit (void)
{
	Cvar_RegisterVariable (&r_smoke);
	Cvar_RegisterVariable (&r_smoke_max);
	Cvar_RegisterVariable (&r_smoke_life);
	Cvar_RegisterVariable (&r_smoke_size);
	Cvar_RegisterVariable (&r_smoke_growth);
	Cvar_RegisterVariable (&r_smoke_alpha);
	Cvar_RegisterVariable (&r_smoke_density);
	Cvar_RegisterVariable (&r_smoke_color);
	Cvar_RegisterVariable (&r_smoke_drift);
	Cvar_RegisterVariable (&r_smoke_rise);
	Cvar_RegisterVariable (&r_smoke_damp);
	Cvar_RegisterVariable (&r_smoke_spacing);
	Cvar_RegisterVariable (&r_smoke_shape);
	Cvar_RegisterVariable (&r_smoke_medium);
	Cvar_RegisterVariable (&r_smoke_detail);
	Cvar_RegisterVariable (&r_smoke_wind);
	Cvar_RegisterVariable (&r_smoke_displace);
	Cvar_RegisterVariable (&r_smoke_breakup);
	Cvar_RegisterVariable (&r_smoke_edge_power);
	Cvar_RegisterVariable (&r_smoke_edge_gain);

	Cmd_AddCommand ("smoke_puff", R_SmokePuff_f);

	smoke_count = 0;
	barrel_smoke_count = 0;
}

void R_SmokeClear (void)
{
	smoke_count = 0;
	barrel_smoke_count = 0;
}

float R_SmokeTrailScale (const char *modelName, int trailType)
{
	if (trailType == 1)
		return SMOKE_TRAIL_SCALE_GRENADE;

	if (trailType != 0)
		return 0.0f;

	if (modelName != NULL && q_strcasestr (modelName, "lavaball") != NULL)
		return SMOKE_TRAIL_SCALE_LAVABALL;

	return SMOKE_TRAIL_SCALE_ROCKET;
}

void R_SmokeTrail (const vec3_t start, const vec3_t end, float sizeScale)
{
	vec3_t delta, dir, vel, org, baseOrg;
	float  len, spacing, alphaScale, jitter;
	int    count, i;

	if (!CVAR_TO_BOOL (r_smoke))
		return;

	if (sizeScale <= 0.0f)
		return;

	VectorSubtract (end, start, delta);
	len = VectorLength (delta);
	if (len < 0.01f)
		return;

	VectorScale (delta, 1.0f / len, dir);

	spacing = q_max (0.75f, r_smoke_spacing.value * sizeScale * 4.5f);
	if (len < spacing)
	{
		if (SmokeRandom () * spacing > len)
			return;
		count = 1;
	}
	else
	{
		count = (int)(len / spacing);
		if (count > 48)
			count = 48;
	}

	jitter = q_max (0.0f, r_smoke_drift.value) * 0.35f;
	const float posJitter = q_min (2.0f, r_smoke_size.value * sizeScale * 0.55f);

	for (i = 0; i < count; i++)
	{
		const float t = (i + 0.5f) / count;
		const float trailAlphaScale = (sizeScale < 0.15f) ? 0.55f : 0.72f;

		VectorMA ((vec_t *)start, t, delta, baseOrg);
		org[0] = baseOrg[0] + SmokeRandomRange (-posJitter, posJitter);
		org[1] = baseOrg[1] + SmokeRandomRange (-posJitter, posJitter);
		org[2] = baseOrg[2] + SmokeRandomRange (-posJitter, posJitter);
		if (R_SmokePointInSolid (org))
		{
			if (!R_SmokePointInSolid (baseOrg))
			{
				VectorCopy (baseOrg, org);
			}
			else
			{
				VectorMA ((vec_t *)start, t * 0.35f, delta, org);
				if (R_SmokePointInSolid (org))
					continue;
			}
		}

		VectorScale (dir, -r_smoke_drift.value, vel);
		vel[2] += r_smoke_rise.value;
		vel[0] += SmokeRandomRange (-jitter, jitter);
		vel[1] += SmokeRandomRange (-jitter, jitter);
		vel[2] += SmokeRandomRange (-jitter, jitter);

		alphaScale = trailAlphaScale * SmokeRandomRange (0.75f, 1.05f);

		R_SmokeSpawn (org, vel, sizeScale, alphaScale);
	}
}

static void R_SmokeTrimMax (void)
{
	const int maxPuffs = R_SmokeGetMax ();
	while (smoke_count > maxPuffs && smoke_count > 0)
	{
		const int oldest = R_SmokeOldest ();
		smoke_puffs[oldest] = smoke_puffs[--smoke_count];
	}
}

static void R_SmokeAdvancePuff (smokePuff_t *p, float dt, float damp)
{
	VectorScale (p->vel, damp, p->vel);
	vec3_t nextOrg;
	VectorMA (p->org, dt, p->vel, nextOrg);
	if (!R_SmokePointInSolid (nextOrg))
	{
		VectorCopy (nextOrg, p->org);
	}
	else
	{
		vec3_t slideHoriz = {nextOrg[0], nextOrg[1], p->org[2]};
		vec3_t slideVert = {p->org[0], p->org[1], nextOrg[2]};
		if (!R_SmokePointInSolid (slideHoriz))
		{
			VectorCopy (slideHoriz, p->org);
			p->vel[2] = 0.0f;
		}
		else if (!R_SmokePointInSolid (slideVert))
		{
			VectorCopy (slideVert, p->org);
			p->vel[0] = 0.0f;
			p->vel[1] = 0.0f;
		}
		else
		{
			VectorCopy (vec3_origin, p->vel);
		}
	}

	const int cluster = RT_ParticleClusterAt (p->org);
	if (cluster > 0)
		p->cluster = cluster;
}

void R_SmokeUpdate (void)
{
	float dt;
	int   i;

	if (!CVAR_TO_BOOL (r_smoke))
	{
		smoke_count = 0;
		barrel_smoke_count = 0;
		rt_particles_smoke = 0;
		return;
	}

	R_SmokeTrimMax ();

	dt = (float)q_max (0.0, cl.time - cl.oldtime);

	const float damp = expf (-q_max (0.0f, r_smoke_damp.value) * dt);
	const float liveLife = q_max (0.05f, r_smoke_life.value);

	for (i = 0; i < smoke_count;)
	{
		smokePuff_t *p = &smoke_puffs[i];
		const float effLife = q_max (0.05f, liveLife * p->lifeJitter);
		const float age = (float)(cl.time - p->birth);

		if (age >= effLife)
		{
			smoke_puffs[i] = smoke_puffs[--smoke_count];
			continue;
		}

		R_SmokeAdvancePuff (p, dt, damp);
		i++;
	}

	const qboolean frozen = cl.paused || PhotoCam_Frozen () || Observer_Frozen ();
	const float    dt_b = frozen ? 0.0f : CLAMP (0.0f, dt, 0.1f);
	if (dt_b > 0.0f && barrel_smoke_count > 0)
	{
		const float damp_b = q_max (0.0f, 1.0f - 1.35f * dt_b);
		const float vm_scale = CVAR_TO_FLOAT (rt_viewm_scale) > 0.0f ? CVAR_TO_FLOAT (rt_viewm_scale) : 1.0f;

		for (i = 0; i < barrel_smoke_count;)
		{
			barrelSmokeWisp_t *p = &barrel_smoke_puffs[i];
			p->age += dt_b;
			if (p->age >= p->lifetime || R_SmokePointInLiquid (p->org))
			{
				barrel_smoke_puffs[i] = barrel_smoke_puffs[--barrel_smoke_count];
				continue;
			}

			VectorScale (p->vel, damp_b, p->vel);
			p->vel[2] += 4.5f * vm_scale * dt_b;

			const float phase = p->seed * 6.2831853f + p->age * 3.8f;
			p->vel[0] += sinf (phase) * 0.9f * vm_scale * dt_b;
			p->vel[1] += cosf (phase * 0.83f) * 0.9f * vm_scale * dt_b;

			VectorMA (p->org, dt_b, p->vel, p->org);
			if (R_SmokePointInLiquid (p->org))
			{
				barrel_smoke_puffs[i] = barrel_smoke_puffs[--barrel_smoke_count];
				continue;
			}
			p->size = q_max (0.15f, p->size + p->growth * dt_b);

			i++;
		}
	}

	rt_particles_smoke = smoke_count + barrel_smoke_count;
}

static int R_SmokeSortCompare (const void *a, const void *b)
{
	const smokePuff_t *pa = &smoke_puffs[*(const int *)a];
	const smokePuff_t *pb = &smoke_puffs[*(const int *)b];

	const float da = (pa->org[0] - r_origin[0]) * (pa->org[0] - r_origin[0]) +
	                 (pa->org[1] - r_origin[1]) * (pa->org[1] - r_origin[1]) +
	                 (pa->org[2] - r_origin[2]) * (pa->org[2] - r_origin[2]);
	const float db = (pb->org[0] - r_origin[0]) * (pb->org[0] - r_origin[0]) +
	                 (pb->org[1] - r_origin[1]) * (pb->org[1] - r_origin[1]) +
	                 (pb->org[2] - r_origin[2]) * (pb->org[2] - r_origin[2]);

	if (da > db)
		return -1;
	if (da < db)
		return 1;
	return 0;
}

static int R_BarrelSmokeSortCompare (const void *a, const void *b)
{
	const barrelSmokeWisp_t *pa = &barrel_smoke_puffs[*(const int *)a];
	const barrelSmokeWisp_t *pb = &barrel_smoke_puffs[*(const int *)b];

	const float da = (pa->org[0] - r_origin[0]) * (pa->org[0] - r_origin[0]) +
	                 (pa->org[1] - r_origin[1]) * (pa->org[1] - r_origin[1]) +
	                 (pa->org[2] - r_origin[2]) * (pa->org[2] - r_origin[2]);
	const float db = (pb->org[0] - r_origin[0]) * (pb->org[0] - r_origin[0]) +
	                 (pb->org[1] - r_origin[1]) * (pb->org[1] - r_origin[1]) +
	                 (pb->org[2] - r_origin[2]) * (pb->org[2] - r_origin[2]);

	if (da > db)
		return -1;
	if (da < db)
		return 1;
	return 0;
}

static const float smoke_corners[6][2] =
{
	{-1.0f, -1.0f}, { 1.0f, -1.0f}, { 1.0f, 1.0f},
	{-1.0f, -1.0f}, { 1.0f, 1.0f}, {-1.0f, 1.0f},
};

static uint32_t R_PackSmokeColor (void)
{
	float color[3];
	R_SmokeGetColor (color);
	return RT_PackColorToUint32 (
		(byte)CLAMP (0, color[0] * 255.0f, 255),
		(byte)CLAMP (0, color[1] * 255.0f, 255),
		(byte)CLAMP (0, color[2] * 255.0f, 255),
		255);
}

static void R_DrawTrailSmoke (void)
{
	const float liveAlpha = q_max (0.0f, r_smoke_alpha.value);
	const float liveDensity = q_max (0.0f, r_smoke_density.value);
	if (liveAlpha <= 1e-4f || liveDensity <= 1e-4f)
		return;

	const uint32_t packed = R_PackSmokeColor ();
	const float    baseSize = q_max (0.5f, r_smoke_size.value);
	const float    baseGrowth = q_max (0.0f, r_smoke_growth.value);
	const float    liveLife = q_max (0.05f, r_smoke_life.value);

	for (int i = 0; i < smoke_count; i++)
		smoke_sorted[i] = i;

	qsort (smoke_sorted, smoke_count, sizeof (smoke_sorted[0]), R_SmokeSortCompare);

	QrVertex *vertices = RT_AllocScratchMemoryNulled (smoke_count * 6 * sizeof (QrVertex));

	int v = 0;
	for (int i = 0; i < smoke_count; i++)
	{
		const smokePuff_t *p = &smoke_puffs[smoke_sorted[i]];
		const float effLife = q_max (0.05f, liveLife * p->lifeJitter);
		const float age = (float)q_max (0.0, cl.time - p->birth);
		const float age01 = CLAMP (0.0f, age / effLife, 1.0f);
		const float curSize = q_max (0.5f, baseSize * p->sizeScale * p->sizeJitter + baseGrowth * p->sizeScale * age);
		const float curAlpha = CLAMP (0.0f, liveAlpha * p->alphaScale, 1.0f);
		if (age01 >= 1.0f || curAlpha <= 1e-4f)
			continue;

		for (int c = 0; c < 6; c++, v++)
		{
			QrVertex *vert = &vertices[v];

			VectorCopy (p->org, vert->position);
			vert->packedColor = packed;

			vert->texCoord[0] = smoke_corners[c][0];
			vert->texCoord[1] = smoke_corners[c][1];

			vert->normal[0] = age01;
			vert->normal[1] = curSize;
			vert->normal[2] = p->seed;

			vert->texCoordLayer1[0] = curAlpha;
			vert->texCoordLayer1[1] = liveDensity;

			vert->cluster = (uint32_t)p->cluster;
		}
	}

	if (v > 0)
	{
		QrRasterizedGeometryUploadInfo info = {
			.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT,
			.vertexCount = (uint32_t)v,
			.pVertices = vertices,
			.indexCount = 0,
			.pIndices = NULL,
			.transform = RT_TRANSFORM_IDENTITY,
			.color = RT_COLOR_WHITE,
			.material = QR_NO_MATERIAL,
			.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
			                 QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
			                 QR_RASTERIZED_GEOMETRY_STATE_SMOKE,
			.blendFuncSrc = QR_BLEND_FACTOR_ONE,
			.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
			.smokeNoise = {{ r_smoke_shape.value, r_smoke_medium.value,
			                 r_smoke_detail.value, r_smoke_wind.value }},
			.smokeLook  = {{ r_smoke_displace.value, r_smoke_breakup.value,
			                 r_smoke_edge_power.value, r_smoke_edge_gain.value }},
		};

		rt_particle_upload_bytes += (uint64_t)v * sizeof (QrVertex);
		double prof_upload = RT_Prof_Begin ();
		QrResult r = qrUploadRasterizedGeometry (vulkan_globals.instance, &info, NULL, NULL);
		RT_Prof_End (RT_PROF_PARTICLES_UPLOAD, prof_upload);
		QR_CHECK (r);
	}
}

void R_DrawSmoke (cb_context_t *cbx)
{
	int i, v;

	if (!CVAR_TO_BOOL (r_smoke))
		return;

	if (smoke_count <= 0 && barrel_smoke_count <= 0)
		return;

	R_BeginDebugUtilsLabel (cbx, "Smoke");

	if (smoke_count > 0)
		R_DrawTrailSmoke ();

	if (barrel_smoke_count > 0)
	{
		for (i = 0; i < barrel_smoke_count; i++)
			barrel_smoke_sorted[i] = i;

		qsort (barrel_smoke_sorted, barrel_smoke_count, sizeof (barrel_smoke_sorted[0]), R_BarrelSmokeSortCompare);

		QrVertex *vertices = RT_AllocScratchMemoryNulled (barrel_smoke_count * 6 * sizeof (QrVertex));

		v = 0;
		for (i = 0; i < barrel_smoke_count; i++)
		{
			const barrelSmokeWisp_t *p = &barrel_smoke_puffs[barrel_smoke_sorted[i]];
			const float              age01 = CLAMP (0.0f, p->age / p->lifetime, 1.0f);
			const float              fade_in = CLAMP (0.0f, p->age / 0.12f, 1.0f);
			const uint32_t           packed = RT_PackColorToUint32 (p->color[0], p->color[1], p->color[2], 255);

			for (int c = 0; c < 6; c++, v++)
			{
				QrVertex *vert = &vertices[v];

				VectorCopy (p->org, vert->position);
				vert->packedColor = packed;

				vert->texCoord[0] = smoke_corners[c][0];
				vert->texCoord[1] = smoke_corners[c][1];

				vert->normal[0] = age01;
				vert->normal[1] = p->size;
				vert->normal[2] = p->seed;

				vert->texCoordLayer1[0] = p->alpha * fade_in;
				vert->texCoordLayer1[1] = p->density;

				vert->cluster = (uint32_t)p->cluster;
			}
		}

		const float vm_scale = CVAR_TO_FLOAT (rt_viewm_scale) > 0.0f ? CVAR_TO_FLOAT (rt_viewm_scale) : 1.0f;
		const float freq_scale = 0.32f / CLAMP (0.1f, vm_scale, 2.0f);

		QrRasterizedGeometryUploadInfo info = {
			.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT,
			.vertexCount = barrel_smoke_count * 6,
			.pVertices = vertices,
			.indexCount = 0,
			.pIndices = NULL,
			.transform = RT_TRANSFORM_IDENTITY,
			.color = RT_COLOR_WHITE,
			.material = QR_NO_MATERIAL,
			.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
			                 QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
			                 QR_RASTERIZED_GEOMETRY_STATE_SMOKE,
			.blendFuncSrc = QR_BLEND_FACTOR_ONE,
			.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
			.smokeNoise = {{ 0.35f * freq_scale, 0.75f * freq_scale,
			                 1.50f * freq_scale, 6.0f }},
			.smokeLook  = {{ 0.38f, 0.32f, 1.65f, 1.0f }},
		};

		rt_particle_upload_bytes += (uint64_t)(barrel_smoke_count * 6) * sizeof (QrVertex);
		double prof_upload = RT_Prof_Begin ();
		QrResult r = qrUploadRasterizedGeometry (vulkan_globals.instance, &info, NULL, NULL);
		RT_Prof_End (RT_PROF_PARTICLES_UPLOAD, prof_upload);
		QR_CHECK (r);
	}

	R_EndDebugUtilsLabel (cbx);
}

static void R_SmokePuff_f (void)
{
	int    count = Cmd_Argc () > 1 ? atoi (Cmd_Argv (1)) : 8;
	vec3_t org, vel;
	const float spacing = q_max (4.0f, r_smoke_spacing.value * 4.0f);
	const float jitter = q_max (0.0f, r_smoke_drift.value) * 0.15f;

	if (!CVAR_TO_BOOL (r_smoke))
	{
		Con_Printf ("smoke: r_smoke is 0 (enable r_smoke 1 or 2 first)\n");
		return;
	}

	count = CLAMP (1, count, 64);

	for (int i = 0; i < count; i++)
	{
		VectorMA (r_origin, 96.0f + i * spacing, vpn, org);
		if (R_SmokePointInSolid (org))
			break;

		vel[0] = SmokeRandomRange (-jitter, jitter);
		vel[1] = SmokeRandomRange (-jitter, jitter);
		vel[2] = r_smoke_rise.value + SmokeRandomRange (-jitter, jitter);
		R_SmokeSpawn (org, vel, 1.5f, 1.0f);
	}

	Con_Printf ("smoke: %d puff(s) live\n", smoke_count);
}
