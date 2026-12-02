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
#include "r_gpu_part.h"

#include <math.h>
#include <string.h>

extern cvar_t new_particles;
extern cvar_t new_blood;
extern cvar_t r_particles;

static const float kPiF = 3.14159265358979323846f;
static uint32_t    s_impactSparkAccum = 5u;

static void CopyVec3 (const float src[3], float dst[3])
{
	dst[0] = src[0];
	dst[1] = src[1];
	dst[2] = src[2];
}

static void SetFloat3 (QrFloat3D *dst, float x, float y, float z)
{
	dst->data[0] = x;
	dst->data[1] = y;
	dst->data[2] = z;
}

static void SetFloat4 (QrFloat4D *dst, float r, float g, float b, float a)
{
	dst->data[0] = r;
	dst->data[1] = g;
	dst->data[2] = b;
	dst->data[3] = a;
}

static float SrgbByteToLinear (byte ch)
{
	const float s = (float)ch / 255.0f;
	return (s <= 0.04045f) ? (s / 12.92f) : powf ((s + 0.055f) / 1.055f, 2.4f);
}

static void PaletteEntryLinear (int index, float alpha, QrFloat4D *dst)
{
	const byte *c = (const byte *)&d_8to24table[index & 255];
	SetFloat4 (dst, SrgbByteToLinear (c[0]), SrgbByteToLinear (c[1]), SrgbByteToLinear (c[2]), alpha);
}

static float SafeNormalize3 (const float in[3], float out[3], const float fallback[3])
{
	const float len = sqrtf (in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);

	if (len <= 1e-4f)
	{
		CopyVec3 (fallback, out);
		return 0.0f;
	}

	out[0] = in[0] / len;
	out[1] = in[1] / len;
	out[2] = in[2] / len;
	return len;
}

static void SubVec3 (const float a[3], const float b[3], float dst[3])
{
	dst[0] = a[0] - b[0];
	dst[1] = a[1] - b[1];
	dst[2] = a[2] - b[2];
}

static void ScaleAddVec3 (const float base[3], float scale, const float dir[3], float dst[3])
{
	dst[0] = base[0] + scale * dir[0];
	dst[1] = base[1] + scale * dir[1];
	dst[2] = base[2] + scale * dir[2];
}

static float DistanceVec3 (const float a[3], const float b[3])
{
	float d[3];
	SubVec3 (a, b, d);
	return sqrtf (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

static void LerpVec3 (const float a[3], const float b[3], float t, float dst[3])
{
	dst[0] = a[0] + (b[0] - a[0]) * t;
	dst[1] = a[1] + (b[1] - a[1]) * t;
	dst[2] = a[2] + (b[2] - a[2]) * t;
}

static qboolean ProbeWorldHull (const float start[3], const float end[3], trace_t *outTrace)
{
	vec3_t        p0, p1;
	const trace_t zeroTrace = {0};

	CopyVec3 (start, p0);
	CopyVec3 (end, p1);
	*outTrace = zeroTrace;
	outTrace->fraction = 1.0f;
	outTrace->allsolid = true;

	SV_RecursiveHullCheck (cl.worldmodel->hulls, p0, p1, outTrace, CONTENTMASK_ANYSOLID);
	return !outTrace->startsolid && !outTrace->allsolid && outTrace->fraction < 1.0f &&
	       VectorLength (outTrace->plane.normal) > 0.1f;
}

static qboolean ProbeNearestAxisPlane (const float org[3], trace_t *bestTrace)
{
	static const float kAxes[6][3] = {
		{1.0f, 0.0f, 0.0f},  {-1.0f, 0.0f, 0.0f},
		{0.0f, 1.0f, 0.0f},  {0.0f, -1.0f, 0.0f},
		{0.0f, 0.0f, 1.0f},  {0.0f, 0.0f, -1.0f},
	};
	qboolean found = false;
	float    bestDist = 1e9f;

	for (int i = 0; i < 6; i++)
	{
		vec3_t  start, end;
		trace_t probe;

		ScaleAddVec3 (org, -8.0f, kAxes[i], start);
		ScaleAddVec3 (org, 8.0f, kAxes[i], end);
		if (!ProbeWorldHull (start, end, &probe))
			continue;

		const float dist = DistanceVec3 (org, probe.endpos);
		if (dist < bestDist)
		{
			bestDist = dist;
			*bestTrace = probe;
			found = true;
		}
	}

	return found;
}

static int ResolveImpactSurface (const float org[3], float clearance, float safeOrg[3], float outNormal[3])
{
	static const float kUp[3] = {0.0f, 0.0f, 1.0f};
	vec3_t             toOrg, viewDir, start, end;
	trace_t            trace;
	qboolean           hasHit = false;

	CopyVec3 (org, safeOrg);
	CopyVec3 (kUp, outNormal);

	if (cl.worldmodel == NULL || cl.worldmodel->hulls[0].clipnodes == NULL)
		return 0;

	SubVec3 (org, r_origin, toOrg);
	if (SafeNormalize3 (toOrg, viewDir, kUp) > 1.0f)
	{
		ScaleAddVec3 (org, -14.0f, viewDir, start);
		ScaleAddVec3 (org, 10.0f, viewDir, end);
		hasHit = ProbeWorldHull (start, end, &trace);
	}

	if (!hasHit)
		hasHit = ProbeNearestAxisPlane (org, &trace);

	if (!hasHit)
		return 0;

	SafeNormalize3 (trace.plane.normal, outNormal, kUp);
	const float distFromPlane = DotProduct (org, outNormal) - DotProduct (trace.endpos, outNormal);
	if (distFromPlane < clearance)
		ScaleAddVec3 (org, clearance - distFromPlane, outNormal, safeOrg);

	return 1;
}

static QrParticleBurstInfo MakeBaseBurst (const float org[3], const float dir[3], uint32_t cluster,
                                          QrGpuParticleRenderMode mode, QrGpuParticleFlags flags)
{
	QrParticleBurstInfo b = {0};

	SetFloat3 (&b.origin, org[0], org[1], org[2]);
	SetFloat3 (&b.direction, dir[0], dir[1], dir[2]);
	b.sizeEndScale = 1.0f;
	b.material = QR_NO_MATERIAL;
	b.cluster = cluster;
	b.renderMode = mode;
	b.flags = flags;
	return b;
}

static void EmitBurstSafe (const QrParticleBurstInfo *burst)
{
	if (burst == NULL || burst->count == 0u || vulkan_globals.instance == NULL)
		return;

	qrSpawnParticleBurst (vulkan_globals.instance, burst);
}

static uint32_t ResolveBurstCluster (const float safeOrg[3])
{
	return (cl.worldmodel != NULL) ? (uint32_t)RT_ParticleClusterAt (safeOrg) : 0u;
}

static float ResolveExplosionCone (const float org[3], float safeOrg[3], float outDir[3])
{
	const int hit = ResolveImpactSurface (org, 3.5f, safeOrg, outDir);
	return hit ? 1.48f : kPiF;
}

int R_GpuParticles_Enabled (void)
{
	return CVAR_TO_BOOL (new_particles) && CVAR_TO_INT32 (r_particles) != 0 && vulkan_globals.instance != NULL;
}

int R_GpuParticles_BloodMode (void)
{
	if (CVAR_TO_INT32 (r_particles) == 0 || vulkan_globals.instance == NULL)
		return 0;
	return CLAMP (0, CVAR_TO_INT32 (new_blood), 2);
}

void R_GpuParticles_Clear (void)
{
	s_impactSparkAccum = 5u;
	if (vulkan_globals.instance != NULL)
		qrResetGpuParticles (vulkan_globals.instance);
}

typedef struct
{
	float sizeScale;
	float countScale;
	float sizeEndScale;
	float velocityStretch;
	float restitution;
	float friction;
	float colorStart[4];
	float colorEnd[4];
} blood_style_t;

static uint32_t ScaleParticleCount (uint32_t count, float scale)
{
	if (count == 0u)
		return 0u;
	const uint32_t scaled = (uint32_t)((float)count * scale + 0.5f);
	return (scaled > 0u) ? scaled : 1u;
}

static void ApplyBloodStyle (QrParticleBurstInfo *burst, const blood_style_t *style)
{
	burst->count = ScaleParticleCount (burst->count, style->countScale);
	burst->sizeStartMin *= style->sizeScale;
	burst->sizeStartMax *= style->sizeScale;
	burst->sizeEndScale = style->sizeEndScale;
	burst->velocityStretch = style->velocityStretch;
	burst->restitution = style->restitution;
	burst->friction = style->friction;
	SetFloat4 (&burst->colorStart, style->colorStart[0], style->colorStart[1], style->colorStart[2], style->colorStart[3]);
	SetFloat4 (&burst->colorEnd, style->colorEnd[0], style->colorEnd[1], style->colorEnd[2], style->colorEnd[3]);
}

void R_GpuParticles_SpawnBlood (const float org[3], const float dir[3], int color, int count)
{
	static const blood_style_t kPrimaryStyles[2] = {
		{1.6625f, 0.67f, 0.55f, 0.000f, 0.14f, 0.85f, {0.075f, 0.0016f, 0.00045f, 1.0f}, {0.028f, 0.00050f, 0.00014f, 0.55f}},
		{1.00f, 1.00f, 0.90f, 0.012f, 0.04f, 0.94f, {0.042f, 0.0009f, 0.00025f, 1.0f}, {0.016f, 0.00030f, 0.00008f, 1.00f}},
	};
	static const blood_style_t kFineStyles[2] = {
		{1.6625f, 0.67f, 0.55f, 0.000f, 0.12f, 0.88f, {0.060f, 0.0012f, 0.00035f, 1.0f}, {0.022f, 0.00040f, 0.00011f, 0.55f}},
		{1.00f, 1.00f, 0.85f, 0.014f, 0.03f, 0.95f, {0.034f, 0.0007f, 0.00020f, 1.0f}, {0.013f, 0.00025f, 0.00007f, 1.00f}},
	};

	vec3_t              safeOrg, surfNormal, sprayDir;
	float               cone = 0.48f;
	uint32_t            cluster;
	QrParticleBurstInfo primary;
	QrParticleBurstInfo fine;

	const int bloodMode = R_GpuParticles_BloodMode ();
	if (bloodMode <= 0)
	{
		if (color == 225 && R_GpuParticles_Enabled ())
			R_GpuParticles_LightningImpact (org, NULL);
		return;
	}

	ResolveImpactSurface (org, 2.5f, safeOrg, surfNormal);
	cluster = ResolveBurstCluster (safeOrg);

	if (dir != NULL && SafeNormalize3 (dir, sprayDir, surfNormal) > 0.05f)
	{
		sprayDir[2] += 0.12f;
		SafeNormalize3 (sprayDir, sprayDir, surfNormal);
	}
	else
	{
		CopyVec3 (surfNormal, sprayDir);
		cone = 0.78f;
	}

	const int                     styleIdx = (bloodMode == 2) ? 1 : 0;
	const QrGpuParticleRenderMode mode = styleIdx ? QR_GPU_PARTICLE_RENDER_LIQUID : QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
	const QrGpuParticleFlags      flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT;

	primary = MakeBaseBurst (safeOrg, sprayDir, cluster, mode, flags);
	primary.coneHalfAngleRadians = cone;
	primary.count = (uint32_t)CLAMP (14, count * 2, 96);
	primary.originJitterRadius = 2.2f;
	primary.speedMin = 35.0f;
	primary.speedMax = 115.0f;
	primary.sizeStartMin = 0.60f;
	primary.sizeStartMax = 1.20f;
	primary.lifetimeMin = 13.5f;
	primary.lifetimeMax = 24.0f;
	primary.gravityScale = 1.45f;
	primary.drag = 1.05f;
	ApplyBloodStyle (&primary, &kPrimaryStyles[styleIdx]);
	EmitBurstSafe (&primary);

	fine = primary;
	fine.coneHalfAngleRadians = cone + 0.16f;
	fine.count = (uint32_t)CLAMP (8, count, 48);
	fine.originJitterRadius = 1.6f;
	fine.speedMin = 55.0f;
	fine.speedMax = 145.0f;
	fine.sizeStartMin = 0.37f;
	fine.sizeStartMax = 0.69f;
	fine.lifetimeMin = 9.0f;
	fine.lifetimeMax = 16.5f;
	fine.gravityScale = 1.40f;
	fine.drag = 1.35f;
	ApplyBloodStyle (&fine, &kFineStyles[styleIdx]);
	EmitBurstSafe (&fine);

	if (color == 225 && R_GpuParticles_Enabled ())
		R_GpuParticles_LightningImpact (org, NULL);
}

void R_GpuParticles_SpawnGibTrail (const float start[3], const float end[3], int heavy)
{
	static const blood_style_t kGibStyles[2] = {
		{1.6625f, 0.67f, 0.55f, 0.000f, 0.12f, 0.86f, {0.068f, 0.0014f, 0.00040f, 1.0f}, {0.025f, 0.00045f, 0.00012f, 0.55f}},
		{1.00f, 1.00f, 0.90f, 0.012f, 0.04f, 0.94f, {0.038f, 0.0008f, 0.00022f, 1.0f}, {0.015f, 0.00030f, 0.00008f, 1.00f}},
	};
	static const float         kUp[3] = {0.0f, 0.0f, 1.0f};
	vec3_t                     delta, unitDelta, sprayDir;
	float                      len;

	const int bloodMode = R_GpuParticles_BloodMode ();
	if (bloodMode <= 0)
		return;

	SubVec3 (end, start, delta);
	len = SafeNormalize3 (delta, unitDelta, kUp);
	if (len <= 0.05f)
		return;

	sprayDir[0] = unitDelta[0] * 0.40f;
	sprayDir[1] = unitDelta[1] * 0.40f;
	sprayDir[2] = unitDelta[2] * 0.40f + 0.60f;
	SafeNormalize3 (sprayDir, sprayDir, kUp);

	const int                     steps = CLAMP (1, (int)(len / (heavy ? 8.0f : 14.0f)), 4);
	const int                     styleIdx = (bloodMode == 2) ? 1 : 0;
	const QrGpuParticleRenderMode mode = styleIdx ? QR_GPU_PARTICLE_RENDER_LIQUID : QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
	const QrGpuParticleFlags      flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT;

	for (int i = 0; i < steps; i++)
	{
		vec3_t              subPos;
		QrParticleBurstInfo burst;
		const float         t = (steps > 1) ? ((float)i / (float)(steps - 1)) : 0.5f;

		LerpVec3 (start, end, t, subPos);
		burst = MakeBaseBurst (subPos, sprayDir, ResolveBurstCluster (subPos), mode, flags);
		burst.coneHalfAngleRadians = 0.72f;
		burst.count = heavy ? 6u : 3u;
		burst.originJitterRadius = heavy ? 2.2f : 1.6f;
		burst.speedMin = 18.0f;
		burst.speedMax = 68.0f;
		burst.sizeStartMin = 0.53f;
		burst.sizeStartMax = 1.07f;
		burst.lifetimeMin = 12.0f;
		burst.lifetimeMax = 22.5f;
		burst.gravityScale = 1.45f;
		burst.drag = 0.95f;
		ApplyBloodStyle (&burst, &kGibStyles[styleIdx]);
		EmitBurstSafe (&burst);
	}
}

static void ResolveSparkRicochetDir (const float org[3], const float surfNormal[3], int surfaceHit, float outDir[3])
{
	vec3_t toOrg, viewDir;

	CopyVec3 (surfNormal, outDir);
	SubVec3 (org, r_origin, toOrg);
	if (SafeNormalize3 (toOrg, viewDir, surfNormal) <= 1.0f)
		return;

	if (!surfaceHit)
	{
		outDir[0] = -viewDir[0];
		outDir[1] = -viewDir[1];
		outDir[2] = -viewDir[2];
		return;
	}

	const float vDotN = DotProduct (viewDir, surfNormal);
	if (vDotN < -0.05f)
	{
		vec3_t refl, blended;
		ScaleAddVec3 (viewDir, -2.0f * vDotN, surfNormal, refl);
		LerpVec3 (surfNormal, refl, 0.50f, blended);
		SafeNormalize3 (blended, outDir, surfNormal);
	}
}

static void EmitImpactDebrisBurst (const float org[3], uint32_t chipCount)
{
	vec3_t safeOrg, surfNormal;

	if (!R_GpuParticles_Enabled ())
		return;

	const int      surfaceHit = ResolveImpactSurface (org, 2.5f, safeOrg, surfNormal);
	const uint32_t cluster = ResolveBurstCluster (safeOrg);

	QrParticleBurstInfo chips = MakeBaseBurst (
		safeOrg, surfNormal, cluster, QR_GPU_PARTICLE_RENDER_RETRO_SQUARE,
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT);
	chips.coneHalfAngleRadians = 0.68f;
	chips.count = chipCount;
	chips.originJitterRadius = 1.5f;
	chips.speedMin = 85.0f;
	chips.speedMax = 235.0f;
	chips.sizeStartMin = 0.76f;
	chips.sizeStartMax = 1.40f;
	chips.sizeEndScale = 0.50f;
	chips.lifetimeMin = 3.5f;
	chips.lifetimeMax = 6.5f;
	chips.gravityScale = 1.18f;
	chips.drag = 0.42f;
	chips.restitution = 0.42f;
	chips.friction = 0.62f;
	SetFloat4 (&chips.colorStart, 0.64f, 0.59f, 0.50f, 1.0f);
	SetFloat4 (&chips.colorEnd, 0.42f, 0.39f, 0.34f, 0.55f);
	EmitBurstSafe (&chips);

	s_impactSparkAccum += chipCount;
	const uint32_t sparkCount = s_impactSparkAccum / 10u;
	s_impactSparkAccum %= 10u;
	if (sparkCount == 0u)
		return;

	vec3_t sparkDir;
	ResolveSparkRicochetDir (safeOrg, surfNormal, surfaceHit, sparkDir);

	QrParticleBurstInfo sparks = MakeBaseBurst (
		safeOrg, sparkDir, cluster, QR_GPU_PARTICLE_RENDER_SPARK,
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT |
			QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT | QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT);
	sparks.coneHalfAngleRadians = 0.28f;
	sparks.count = sparkCount;
	sparks.originJitterRadius = 0.8f;
	sparks.speedMin = 270.0f;
	sparks.speedMax = 720.0f;
	sparks.sizeStartMin = 0.525f;
	sparks.sizeStartMax = 1.20f;
	sparks.sizeEndScale = 0.15f;
	sparks.velocityStretch = 0.011f;
	sparks.lifetimeMin = 0.64f;
	sparks.lifetimeMax = 1.58f;
	sparks.gravityScale = 1.15f;
	sparks.drag = 0.65f;
	sparks.restitution = 0.58f;
	sparks.friction = 0.25f;
	sparks.emission = 34.0f;
	SetFloat4 (&sparks.colorStart, 1.0f, 0.78f, 0.30f, 1.0f);
	SetFloat4 (&sparks.colorEnd, 1.0f, 0.14f, 0.02f, 0.0f);
	EmitBurstSafe (&sparks);
}

void R_ParticleGunshot (const float org[3], int count)
{
	if (!CVAR_TO_BOOL (new_particles))
	{
		vec3_t posCopy;
		CopyVec3 (org, posCopy);
		R_RunParticleEffect (posCopy, vec3_origin, 0, count);
		return;
	}

	const uint32_t pelletScale = (uint32_t)CLAMP (1, (count + 10) / 20, 8);
	EmitImpactDebrisBurst (org, 4u * pelletScale);
}

void R_GpuParticles_SpikeImpact (const float org[3], int superSpike)
{
	const uint32_t chipCount = superSpike ? 10u : 5u;
	EmitImpactDebrisBurst (org, chipCount);
}

void R_GpuParticles_LightningImpact (const float org[3], const float surfNormalHint[3])
{
	static const float kUp[3] = {0.0f, 0.0f, 1.0f};
	vec3_t             safeOrg, surfNormal;

	if (!R_GpuParticles_Enabled ())
		return;

	if (!ResolveImpactSurface (org, 2.5f, safeOrg, surfNormal) && surfNormalHint != NULL &&
	    SafeNormalize3 (surfNormalHint, surfNormal, kUp) > 0.1f)
	{
		ScaleAddVec3 (org, 2.5f, surfNormal, safeOrg);
	}

	const uint32_t cluster = ResolveBurstCluster (safeOrg);

	QrParticleBurstInfo sparks = MakeBaseBurst (
		safeOrg, surfNormal, cluster, QR_GPU_PARTICLE_RENDER_SPARK,
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT | QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT);
	sparks.coneHalfAngleRadians = 0.85f;
	sparks.count = 28u;
	sparks.originJitterRadius = 2.5f;
	sparks.speedMin = 150.0f;
	sparks.speedMax = 360.0f;
	sparks.sizeStartMin = 0.45f;
	sparks.sizeStartMax = 0.90f;
	sparks.sizeEndScale = 0.14f;
	sparks.velocityStretch = 0.014f;
	sparks.lifetimeMin = 0.16f;
	sparks.lifetimeMax = 0.40f;
	sparks.gravityScale = 1.10f;
	sparks.drag = 0.55f;
	sparks.restitution = 0.68f;
	sparks.friction = 0.18f;
	sparks.emission = 30.0f;
	SetFloat4 (&sparks.colorStart, 0.72f, 0.90f, 1.0f, 1.0f);
	SetFloat4 (&sparks.colorEnd, 0.18f, 0.45f, 1.0f, 0.0f);
	EmitBurstSafe (&sparks);

	QrParticleBurstInfo slag = MakeBaseBurst (
		safeOrg, surfNormal, cluster, QR_GPU_PARTICLE_RENDER_RETRO_SQUARE,
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT);
	slag.coneHalfAngleRadians = 0.95f;
	slag.count = 4u;
	slag.originJitterRadius = 2.0f;
	slag.speedMin = 70.0f;
	slag.speedMax = 200.0f;
	slag.sizeStartMin = 0.84f;
	slag.sizeStartMax = 1.52f;
	slag.sizeEndScale = 0.45f;
	slag.lifetimeMin = 1.4f;
	slag.lifetimeMax = 2.8f;
	slag.gravityScale = 1.20f;
	slag.drag = 0.45f;
	slag.restitution = 0.35f;
	slag.friction = 0.65f;
	slag.emission = 76.0f;
	SetFloat4 (&slag.colorStart, 1.0f, 0.22f, 0.006f, 1.0f);
	SetFloat4 (&slag.colorEnd, 0.55f, 0.045f, 0.002f, 0.55f);
	EmitBurstSafe (&slag);
}

static void EmitExplosionLayers (const float safeOrg[3], const float dir[3], float cone,
                                 const QrFloat4D *sparkStart, const QrFloat4D *sparkEnd,
                                 const QrFloat4D *flashStart, const QrFloat4D *flashEnd)
{
	const uint32_t cluster = ResolveBurstCluster (safeOrg);

	QrParticleBurstInfo sparks = MakeBaseBurst (
		safeOrg, dir, cluster, QR_GPU_PARTICLE_RENDER_SPARK,
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT |
			QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT | QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT);
	sparks.coneHalfAngleRadians = cone;
	sparks.count = 140u;
	sparks.originJitterRadius = 6.0f;
	sparks.speedMin = 360.0f;
	sparks.speedMax = 960.0f;
	sparks.sizeStartMin = 0.70f;
	sparks.sizeStartMax = 1.60f;
	sparks.sizeEndScale = 0.15f;
	sparks.velocityStretch = 0.022f;
	sparks.lifetimeMin = 0.28f;
	sparks.lifetimeMax = 0.70f;
	sparks.gravityScale = 1.15f;
	sparks.drag = 0.65f;
	sparks.restitution = 0.58f;
	sparks.friction = 0.25f;
	sparks.emission = 34.0f;
	sparks.colorStart = *sparkStart;
	sparks.colorEnd = *sparkEnd;
	EmitBurstSafe (&sparks);

	QrParticleBurstInfo flash = MakeBaseBurst (
		safeOrg, dir, cluster, QR_GPU_PARTICLE_RENDER_BILLBOARD,
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT | QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT);
	flash.coneHalfAngleRadians = cone;
	flash.count = 28u;
	flash.originJitterRadius = 10.0f;
	flash.speedMin = 25.0f;
	flash.speedMax = 115.0f;
	flash.sizeStartMin = 14.0f;
	flash.sizeStartMax = 28.0f;
	flash.sizeEndScale = 1.65f;
	flash.lifetimeMin = 0.08f;
	flash.lifetimeMax = 0.17f;
	flash.gravityScale = -0.25f;
	flash.drag = 2.4f;
	flash.restitution = 0.20f;
	flash.spinSpeed = 2.5f;
	flash.emission = 20.0f;
	flash.colorStart = *flashStart;
	flash.colorEnd = *flashEnd;
	EmitBurstSafe (&flash);
}

static void EmitExplosionCinders (const float safeOrg[3], const float dir[3], float cone,
                                  const QrFloat4D *cinderStart, const QrFloat4D *cinderEnd)
{
	QrParticleBurstInfo cinders = MakeBaseBurst (
		safeOrg, dir, ResolveBurstCluster (safeOrg), QR_GPU_PARTICLE_RENDER_RETRO_SQUARE,
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT);

	cinders.coneHalfAngleRadians = cone;
	cinders.count = 96u;
	cinders.originJitterRadius = 5.0f;
	cinders.speedMin = 90.0f;
	cinders.speedMax = 280.0f;
	cinders.sizeStartMin = 0.90f;
	cinders.sizeStartMax = 1.70f;
	cinders.sizeEndScale = 0.45f;
	cinders.lifetimeMin = 0.73f;
	cinders.lifetimeMax = 1.50f;
	cinders.gravityScale = 1.25f;
	cinders.drag = 0.45f;
	cinders.restitution = 0.40f;
	cinders.friction = 0.65f;
	cinders.emission = 76.0f;
	cinders.colorStart = *cinderStart;
	cinders.colorEnd = *cinderEnd;
	EmitBurstSafe (&cinders);
}

void R_GpuParticles_Explosion (const float org[3])
{
	vec3_t          safeOrg, dir;
	float           cone;
	const QrFloat4D sparkStart = {{1.0f, 0.78f, 0.30f, 1.0f}};
	const QrFloat4D sparkEnd = {{1.0f, 0.14f, 0.02f, 0.0f}};
	const QrFloat4D flashStart = {{1.0f, 0.62f, 0.18f, 0.85f}};
	const QrFloat4D flashEnd = {{0.90f, 0.12f, 0.01f, 0.0f}};
	const QrFloat4D cinderStart = {{1.0f, 0.22f, 0.006f, 1.0f}};
	const QrFloat4D cinderEnd = {{0.15f, 0.010f, 0.0005f, 0.52f}};

	if (!R_GpuParticles_Enabled ())
		return;

	cone = ResolveExplosionCone (org, safeOrg, dir);
	EmitExplosionLayers (safeOrg, dir, cone, &sparkStart, &sparkEnd, &flashStart, &flashEnd);
	EmitExplosionCinders (safeOrg, dir, cone, &cinderStart, &cinderEnd);
}

void R_GpuParticles_TarExplosion (const float org[3])
{
	vec3_t          safeOrg, dir;
	float           cone;
	const QrFloat4D sparkStart = {{0.95f, 0.42f, 0.90f, 1.0f}};
	const QrFloat4D sparkEnd = {{0.42f, 0.06f, 0.48f, 0.0f}};
	const QrFloat4D flashStart = {{0.90f, 0.25f, 0.80f, 0.85f}};
	const QrFloat4D flashEnd = {{0.35f, 0.04f, 0.42f, 0.0f}};
	const QrFloat4D cinderStart = {{0.92f, 0.65f, 0.22f, 1.0f}};
	const QrFloat4D cinderEnd = {{0.35f, 0.06f, 0.40f, 0.55f}};

	if (!R_GpuParticles_Enabled ())
		return;

	cone = ResolveExplosionCone (org, safeOrg, dir);
	EmitExplosionLayers (safeOrg, dir, cone, &sparkStart, &sparkEnd, &flashStart, &flashEnd);
	EmitExplosionCinders (safeOrg, dir, cone, &cinderStart, &cinderEnd);
}

void R_GpuParticles_ColorExplosion (const float org[3], int colorStart, int colorLength)
{
	vec3_t    safeOrg, dir;
	float     cone;
	QrFloat4D c0, c1, cFlash0, cFlash1, cCinderEnd;

	if (!R_GpuParticles_Enabled ())
		return;

	const int span = colorLength > 1 ? colorLength - 1 : 0;
	PaletteEntryLinear (colorStart, 1.0f, &c0);
	PaletteEntryLinear (colorStart + span, 0.0f, &c1);

	cFlash0 = c0;
	cFlash0.data[3] = 0.80f;
	cFlash1 = c1;
	cCinderEnd = c1;
	cCinderEnd.data[3] = 0.55f;

	cone = ResolveExplosionCone (org, safeOrg, dir);
	EmitExplosionLayers (safeOrg, dir, cone, &c0, &c1, &cFlash0, &cFlash1);
	EmitExplosionCinders (safeOrg, dir, cone, &c0, &cCinderEnd);
}
