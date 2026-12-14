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
#include "r_map_media.h"
#include "r_pinned_nails.h"
#include "r_pinned_nails_math.h"
#include "r_water_splash_math.h"

#include <math.h>
#include <stdlib.h>

extern cvar_t new_particles;
extern cvar_t new_blood;
extern cvar_t r_particles;
extern cvar_t rt_blooddrops;
extern int    SV_HullPointContents (hull_t *hull, int num, vec3_t p);

static const float kPiF = 3.14159265358979323846f;
static uint32_t    s_impactSparkAccum = 10u;

#define MAX_TRACKED_SPIKES           64
#define MAX_IMPACT_DECALS            1024
#define IMPACT_DECAL_BULLET_COUNT    3
#define IMPACT_DECAL_LIGHTNING_COUNT 2
#define IMPACT_DECAL_BLAST_COUNT     2
#define IMPACT_DECAL_TEX_COUNT       (IMPACT_DECAL_BULLET_COUNT + IMPACT_DECAL_LIGHTNING_COUNT + IMPACT_DECAL_BLAST_COUNT)
#define IMPACT_DECAL_LIGHTNING_BASE  IMPACT_DECAL_BULLET_COUNT
#define IMPACT_DECAL_BLAST_BASE      (IMPACT_DECAL_BULLET_COUNT + IMPACT_DECAL_LIGHTNING_COUNT)
#define IMPACT_DECAL_SMALL_SIZE      8
#define IMPACT_DECAL_BLAST_SIZE      16

typedef struct
{
	int      entnum;
	double   lastSeen;
	vec3_t   pos;
	vec3_t   dir;
	int      superSpike;
	qboolean valid;
} gpu_tracked_spike_t;

typedef struct
{
	vec3_t   safeOrg;
	vec3_t   surfacePos;
	vec3_t   surfNormal;
	vec3_t   incomingDir;
	uint32_t cluster;
	int      surfaceHit;
	int      hasIncomingDir;
	int      brushEntNum;
} gpu_impact_ctx_t;

typedef struct
{
	const qmodel_t *brushModel;
	double          spawnTime;
	int             brushEntNum;
	float           heatTime;
	float           holdTime;
	float           fadeTime;
	float           sizeUnits;
	float           depthUnits;
	uint32_t        variant;
	qboolean        active;
	vec3_t          localPos;
	vec3_t          localNormal;
	vec3_t          localTangent;
} gpu_impact_decal_t;

/* Main-thread only: populated in CL_RelinkEntities and consumed by spike impact events. */
static gpu_tracked_spike_t s_trackedSpikes[MAX_TRACKED_SPIKES];
static uint32_t            s_trackedSpikeCursor = 0u;

/* Main-thread only: tracks continuous lightning beam sweeps between adjacent ticks. */
static const qmodel_t     *s_lastLightningBrushMod = NULL;
static int                 s_lastLightningBrushEnt = 0;
static vec3_t              s_lastLightningLocalPos;
static vec3_t              s_lastLightningLocalNormal;
static double              s_lastLightningTime = -10.0;
static uint32_t            s_lastLightningIdx = 0u;
static qboolean            s_hasLastLightning = false;

/* Written on main thread (init/clear/TEnt impacts); read-only during R_DrawParticlesTask upload. */
static byte                s_impactDecalSmallPixels[IMPACT_DECAL_BULLET_COUNT + IMPACT_DECAL_LIGHTNING_COUNT]
                                                   [IMPACT_DECAL_SMALL_SIZE * IMPACT_DECAL_SMALL_SIZE * 4];
static byte                s_bloodNailDecalPixels[IMPACT_DECAL_SMALL_SIZE * IMPACT_DECAL_SMALL_SIZE * 4];
static byte                s_impactDecalBlastPixels[IMPACT_DECAL_BLAST_COUNT]
                                                   [IMPACT_DECAL_BLAST_SIZE * IMPACT_DECAL_BLAST_SIZE * 4];
static gltexture_t        *s_impactDecalTex[IMPACT_DECAL_TEX_COUNT];
static gltexture_t        *s_bloodNailDecalTex = NULL;
static gpu_impact_decal_t  s_impactDecals[MAX_IMPACT_DECALS];
static uint32_t            s_impactDecalCursor = 0u;
static uint32_t            s_impactDecalSeq = 1u;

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

static float DotVec3 (const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void FillBrushMathAngles (const entity_t *ent, float outAng[3])
{
	CopyVec3 (ent->angles, outAng);
	outAng[0] = -outAng[0];
}

static int IsSolidBrushEntity (const entity_t *ent)
{
	if (ent->model == NULL || ent->model->needload || ent->model->type != mod_brush)
		return 0;
	if (ent->model->hulls[0].clipnodes == NULL || ENTALPHA_DECODE (ent->alpha) <= 0.0f)
		return 0;
	return 1;
}

static int SegmentBoxesOverlap (const float segStart[3], const float segEnd[3], const float boxMin[3],
                                const float boxMax[3])
{
	for (int k = 0; k < 3; k++)
	{
		const float sMin = (segStart[k] < segEnd[k]) ? segStart[k] : segEnd[k];
		const float sMax = (segStart[k] > segEnd[k]) ? segStart[k] : segEnd[k];
		if (sMax + 1.0f < boxMin[k] || sMin - 1.0f > boxMax[k])
			return 0;
	}
	return 1;
}

static int BrushEntityOverlapsSegment (const entity_t *ent, const float start[3], const float end[3])
{
	const float *mMin = ent->model->mins;
	const float *mMax = ent->model->maxs;
	vec3_t       bMin, bMax;

	if (ent->angles[0] != 0.0f || ent->angles[2] != 0.0f)
	{
		mMin = ent->model->rmins;
		mMax = ent->model->rmaxs;
	}
	else if (ent->angles[1] != 0.0f)
	{
		mMin = ent->model->ymins;
		mMax = ent->model->ymaxs;
	}

	for (int k = 0; k < 3; k++)
	{
		bMin[k] = ent->origin[k] + mMin[k];
		bMax[k] = ent->origin[k] + mMax[k];
	}

	return SegmentBoxesOverlap (start, end, bMin, bMax);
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
	       DotVec3 (outTrace->plane.normal, outTrace->plane.normal) > 0.01f;
}

static qboolean ProbeSingleBrushEntity (int entnum, const float start[3], const float end[3], float bestFrac,
                                        trace_t *outBest)
{
	static const float kDummyDir[3] = {1.0f, 0.0f, 0.0f};
	const entity_t    *ent = &cl.entities[entnum];
	vec3_t             ang, relStart, relEnd, unusedDir;
	trace_t            entTrace = {0};

	if (!IsSolidBrushEntity (ent) || !BrushEntityOverlapsSegment (ent, start, end))
		return false;

	FillBrushMathAngles (ent, ang);
	PinnedNail_WorldToBrushLocal (ent->origin, ang, start, kDummyDir, relStart, unusedDir);
	PinnedNail_WorldToBrushLocal (ent->origin, ang, end, kDummyDir, relEnd, unusedDir);

	entTrace.fraction = 1.0f;
	entTrace.allsolid = true;
	SV_RecursiveHullCheck (ent->model->hulls, relStart, relEnd, &entTrace, CONTENTMASK_ANYSOLID);
	if (entTrace.startsolid || entTrace.allsolid || entTrace.fraction >= bestFrac)
		return false;
	if (DotVec3 (entTrace.plane.normal, entTrace.plane.normal) <= 0.01f)
		return false;

	*outBest = entTrace;
	PinnedNail_BrushLocalToWorld (ent->origin, ang, entTrace.endpos, entTrace.plane.normal,
	                              outBest->endpos, outBest->plane.normal);
	return true;
}

static qboolean ProbeSolidSurfaces (const float start[3], const float end[3], trace_t *outTrace, int *outBrushEntNum)
{
	int   bestEnt = 0;
	float bestFrac = 1.0f;

	if (ProbeWorldHull (start, end, outTrace))
		bestFrac = outTrace->fraction;

	if (cl.entities != NULL)
	{
		for (int e = 1; e < cl.num_entities; e++)
		{
			trace_t cand;
			if (ProbeSingleBrushEntity (e, start, end, bestFrac, &cand))
			{
				bestFrac = cand.fraction;
				*outTrace = cand;
				bestEnt = e;
			}
		}
	}

	if (outBrushEntNum != NULL)
		*outBrushEntNum = bestEnt;
	return bestFrac < 1.0f;
}

static qboolean ProbeNearestAxisPlane (const float org[3], trace_t *bestTrace, int *outBrushEntNum)
{
	static const float kAxes[6][3] = {
		{1.0f, 0.0f, 0.0f},  {-1.0f, 0.0f, 0.0f},
		{0.0f, 1.0f, 0.0f},  {0.0f, -1.0f, 0.0f},
		{0.0f, 0.0f, 1.0f},  {0.0f, 0.0f, -1.0f},
	};
	qboolean found = false;
	float    bestDist = 1e9f;
	int      bestEnt = 0;

	for (int i = 0; i < 6; i++)
	{
		vec3_t  start, end;
		trace_t probe;
		int     entNum = 0;

		ScaleAddVec3 (org, -8.0f, kAxes[i], start);
		ScaleAddVec3 (org, 8.0f, kAxes[i], end);
		if (!ProbeSolidSurfaces (start, end, &probe, &entNum))
			continue;

		const float dist = DistanceVec3 (org, probe.endpos);
		if (dist < bestDist)
		{
			bestDist = dist;
			*bestTrace = probe;
			bestEnt = entNum;
			found = true;
		}
	}

	if (outBrushEntNum != NULL)
		*outBrushEntNum = bestEnt;
	return found;
}

static int ResolveImpactSurface (const float org[3], float clearance, float safeOrg[3], float outNormal[3],
                                 float outHitPos[3], int *outBrushEntNum)
{
	static const float kUp[3] = {0.0f, 0.0f, 1.0f};
	vec3_t             toOrg, viewDir, start, end;
	trace_t            trace;
	qboolean           hasHit = false;
	int                hitEnt = 0;

	CopyVec3 (org, safeOrg);
	CopyVec3 (kUp, outNormal);
	if (outHitPos != NULL)
		CopyVec3 (org, outHitPos);
	if (outBrushEntNum != NULL)
		*outBrushEntNum = 0;

	if (cl.worldmodel == NULL || cl.worldmodel->hulls[0].clipnodes == NULL)
		return 0;

	SubVec3 (org, r_origin, toOrg);
	if (SafeNormalize3 (toOrg, viewDir, kUp) > 1.0f)
	{
		ScaleAddVec3 (org, -14.0f, viewDir, start);
		ScaleAddVec3 (org, 10.0f, viewDir, end);
		hasHit = ProbeSolidSurfaces (start, end, &trace, &hitEnt);
	}

	if (!hasHit)
		hasHit = ProbeNearestAxisPlane (org, &trace, &hitEnt);

	if (!hasHit)
		return 0;

	SafeNormalize3 (trace.plane.normal, outNormal, kUp);
	if (outHitPos != NULL)
		CopyVec3 (trace.endpos, outHitPos);
	if (outBrushEntNum != NULL)
		*outBrushEntNum = hitEnt;
	const float distFromPlane = DotProduct (org, outNormal) - DotProduct (trace.endpos, outNormal);
	if (distFromPlane < clearance)
		ScaleAddVec3 (org, clearance - distFromPlane, outNormal, safeOrg);

	return 1;
}

// The normal of the nearest solid face within 8 units of org (sprite effects aim at it
// when nothing else says where a static sprite points). Read-only: safe on a render task.
int R_GpuParticles_ProbeWallNormal (const float org[3], float outNormal[3])
{
	trace_t trace;
	int     brushEnt = 0;

	if (cl.worldmodel == NULL || cl.worldmodel->hulls[0].clipnodes == NULL)
		return 0;

	if (!ProbeNearestAxisPlane (org, &trace, &brushEnt))
		return 0;

	return SafeNormalize3 (trace.plane.normal, outNormal, (const float[3]){0.0f, 0.0f, 1.0f}) > 0.0f;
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
	const int hit = ResolveImpactSurface (org, 3.5f, safeOrg, outDir, NULL, NULL);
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
	return CLAMP (0, CVAR_TO_INT32 (new_blood), 3);
}

static void DecalTexelColor (char ch, byte *px)
{
	switch (ch)
	{
	case 'h':
		px[0] = 10; px[1] = 8; px[2] = 8; px[3] = 242;
		break;
	case 'c':
		px[0] = 14; px[1] = 11; px[2] = 10; px[3] = 200;
		break;
	case 'm':
		px[0] = 26; px[1] = 22; px[2] = 19; px[3] = 128;
		break;
	case 's':
		px[0] = 42; px[1] = 37; px[2] = 33; px[3] = 56;
		break;
	default:
		px[0] = 0; px[1] = 0; px[2] = 0; px[3] = 0;
		break;
	}
}

static void BloodDecalTexelColor (char ch, byte *px)
{
	switch (ch)
	{
	case 'h':
		px[0] = 44; px[1] = 2; px[2] = 2; px[3] = 242;
		break;
	case 'c':
		px[0] = 56; px[1] = 3; px[2] = 2; px[3] = 224;
		break;
	case 'm':
		px[0] = 92; px[1] = 6; px[2] = 4; px[3] = 150;
		break;
	case 's':
		px[0] = 112; px[1] = 10; px[2] = 7; px[3] = 72;
		break;
	default:
		px[0] = 0; px[1] = 0; px[2] = 0; px[3] = 0;
		break;
	}
}

typedef void (*decal_texel_fn_t) (char ch, byte *px);

static gltexture_t *BuildPixelDecalTextureWithPalette (const char *name, int size, const char *const *rows,
                                                      byte *dst, decal_texel_fn_t colorFn)
{
	for (int y = 0; y < size; y++)
	{
		for (int x = 0; x < size; x++)
			colorFn (rows[y][x], dst + ((y * size + x) * 4));
	}

	return TexMgr_LoadImage (
		NULL, NULL, name, size, size, SRC_RGBA, dst, "",
		(src_offset_t)dst, TEXPREF_PERSIST | TEXPREF_ALPHA | TEXPREF_NEAREST | TEXPREF_NOPICMIP);
}

static gltexture_t *BuildPixelDecalTexture (const char *name, int size, const char *const *rows, byte *dst)
{
	return BuildPixelDecalTextureWithPalette (name, size, rows, dst, DecalTexelColor);
}

static void InitSmallImpactDecals (void)
{
	static const char *const kBulletVariants[IMPACT_DECAL_BULLET_COUNT][IMPACT_DECAL_SMALL_SIZE] = {
		{
			"........",
			"........",
			"...sm...",
			"..sccms.",
			"..scms..",
			"...ms...",
			"........",
			"........",
		},
		{
			"........",
			"........",
			"..sms...",
			"..mccm..",
			"..sccm..",
			"...ss...",
			"........",
			"........",
		},
		{
			"........",
			"........",
			"...ms...",
			"..mcc...",
			"...cms..",
			"...s....",
			"........",
			"........",
		},
	};
	static const char *const kBulletNames[IMPACT_DECAL_BULLET_COUNT] = {
		"impact_decal_0",
		"impact_decal_1",
		"impact_decal_2",
	};
	static const char *const kLightningVariants[IMPACT_DECAL_LIGHTNING_COUNT][IMPACT_DECAL_SMALL_SIZE] = {
		{
			"........",
			"...sm...",
			"..smcm..",
			".smhhcm.",
			"..mhhcm.",
			"..scms..",
			"...ms...",
			"........",
		},
		{
			"........",
			"..sm....",
			"..mccs..",
			".smhhm..",
			".smhhcs.",
			"..sccm..",
			"...ms...",
			"........",
		},
	};
	static const char *const kLightningNames[IMPACT_DECAL_LIGHTNING_COUNT] = {
		"impact_decal_lightning_0",
		"impact_decal_lightning_1",
	};

	for (int i = 0; i < IMPACT_DECAL_BULLET_COUNT; i++)
		s_impactDecalTex[i] = BuildPixelDecalTexture (kBulletNames[i], IMPACT_DECAL_SMALL_SIZE, kBulletVariants[i],
		                                             s_impactDecalSmallPixels[i]);
	s_bloodNailDecalTex = BuildPixelDecalTextureWithPalette ("impact_decal_blood_nail", IMPACT_DECAL_SMALL_SIZE,
	                                                         kBulletVariants[2], s_bloodNailDecalPixels,
	                                                         BloodDecalTexelColor);
	for (int i = 0; i < IMPACT_DECAL_LIGHTNING_COUNT; i++)
	{
		const int dstIdx = IMPACT_DECAL_LIGHTNING_BASE + i;
		s_impactDecalTex[dstIdx] = BuildPixelDecalTexture (kLightningNames[i], IMPACT_DECAL_SMALL_SIZE,
		                                                  kLightningVariants[i], s_impactDecalSmallPixels[dstIdx]);
	}
}

static void InitBlastImpactDecals (void)
{
	static const char *const kBlastVariants[IMPACT_DECAL_BLAST_COUNT][IMPACT_DECAL_BLAST_SIZE] = {
		{
			"................",
			".......s........",
			"....s..m...s....",
			".....s.mm.m.....",
			"...s.mmccmm..s..",
			"..s.mmchhccm....",
			"....mcchhhcm.s..",
			"..mmchhhhhcm....",
			"...mchhhhhcmm...",
			"....mcchhccm.s..",
			"..s..mccccmm....",
			"....smm.mm.ms...",
			"....s..m..s.....",
			".......s........",
			"................",
			"................",
		},
		{
			"................",
			"................",
			"......s..s......",
			"...s..m..m..s...",
			"....mmmccmm.....",
			"..s.mcchhcm.s...",
			"...mcchhhccm....",
			"...mchhhhhcmm...",
			"..mmchhhhhcm....",
			"....mcchhhcm.s..",
			"...smmcchcmm....",
			"....s.mmmm.s....",
			".....s.m..m.....",
			"......s....s....",
			"................",
			"................",
		},
	};
	static const char *const kBlastNames[IMPACT_DECAL_BLAST_COUNT] = {
		"impact_decal_blast_0",
		"impact_decal_blast_1",
	};

	for (int i = 0; i < IMPACT_DECAL_BLAST_COUNT; i++)
	{
		s_impactDecalTex[IMPACT_DECAL_BLAST_BASE + i] = BuildPixelDecalTexture (
			kBlastNames[i], IMPACT_DECAL_BLAST_SIZE, kBlastVariants[i], s_impactDecalBlastPixels[i]);
	}
}

void R_GpuParticles_InitImpactDecals (void)
{
	InitSmallImpactDecals ();
	InitBlastImpactDecals ();
}

QrMaterial R_GpuParticles_GetBloodNailDecalMaterial (void)
{
	return (s_bloodNailDecalTex != NULL) ? s_bloodNailDecalTex->rtmaterial : QR_NO_MATERIAL;
}

void R_GpuParticles_Clear (void)
{
	s_impactSparkAccum = 10u;
	for (uint32_t i = 0u; i < MAX_TRACKED_SPIKES; i++)
		s_trackedSpikes[i] = (gpu_tracked_spike_t){0};
	s_trackedSpikeCursor = 0u;
	for (uint32_t i = 0u; i < MAX_IMPACT_DECALS; i++)
		s_impactDecals[i] = (gpu_impact_decal_t){0};
	s_impactDecalCursor = 0u;
	s_lastLightningBrushMod = NULL;
	s_lastLightningBrushEnt = 0;
	CopyVec3 (vec3_origin, s_lastLightningLocalPos);
	CopyVec3 (vec3_origin, s_lastLightningLocalNormal);
	s_lastLightningTime = -10.0;
	s_lastLightningIdx = 0u;
	s_hasLastLightning = false;
	R_PinnedNails_Clear ();
	if (vulkan_globals.instance != NULL)
	{
		qrResetGpuParticles (vulkan_globals.instance);
		qrClearSurfaceStains (vulkan_globals.instance);
		qrSetMediumVolumes (vulkan_globals.instance, 0u, NULL);
	}
}

static int ContentsIsLiquid (int contents)
{
	return contents == CONTENTS_WATER || contents == CONTENTS_SLIME || contents == CONTENTS_LAVA;
}

static int PointInLiquid (const float pos[3])
{
	if (cl.worldmodel == NULL || cl.worldmodel->nodes == NULL)
		return 0;

	const mleaf_t *leaf = Mod_PointInLeaf ((float *)pos, cl.worldmodel);
	return leaf != NULL && ContentsIsLiquid (leaf->contents);
}

static int IsWorldLeafTeleOnly (const qmodel_t *w, const mleaf_t *leaf)
{
	if (leaf->contents != CONTENTS_WATER || leaf->firstmarksurface == NULL || leaf->nummarksurfaces <= 0)
		return 0;

	int has_tele = 0;
	int has_water = 0;
	for (int s = 0; s < leaf->nummarksurfaces; s++)
	{
		const int surf_idx = leaf->firstmarksurface[s];
		if (surf_idx < 0 || surf_idx >= w->numsurfaces)
			continue;
		const int flags = w->surfaces[surf_idx].flags;
		if (flags & SURF_DRAWTELE)
			has_tele = 1;
		else if (flags & SURF_DRAWWATER)
			has_water = 1;
	}
	return (has_tele && !has_water) ? 1 : 0;
}

static int ResolveBspChildIndex (const qmodel_t *w, int numNodes, int numLeafs, const mnode_t *child)
{
	if (child == NULL)
		return ~0;
	if (child->contents < 0)
	{
		const ptrdiff_t leafIdx = (const mleaf_t *)child - w->leafs;
		return (leafIdx >= 0 && leafIdx < numLeafs) ? ~((int)leafIdx) : ~0;
	}
	const ptrdiff_t nodeIdx = child - w->nodes;
	return (nodeIdx >= 0 && nodeIdx < numNodes) ? (int)nodeIdx : ~0;
}

static void CopyBox6 (float dst[6], const float src[6])
{
	for (int k = 0; k < 6; k++)
		dst[k] = src[k];
}

static void PopulateMapMediaBspData (const qmodel_t *w, int numLeafs, r_map_media_plane_t *planes,
                                     r_map_media_node_t *nodes, r_map_media_leaf_t *leafs)
{
	for (int i = 0; i < w->numplanes; i++)
	{
		VectorCopy (w->planes[i].normal, planes[i].normal);
		planes[i].dist = w->planes[i].dist;
		planes[i].type = w->planes[i].type;
	}

	for (int i = 0; i < w->numnodes; i++)
	{
		const mnode_t *src = &w->nodes[i];
		nodes[i].contents = src->contents;
		if (src->contents >= 0 && src->plane != NULL)
		{
			const ptrdiff_t planeIdx = src->plane - w->planes;
			nodes[i].plane_index = (planeIdx >= 0 && planeIdx < w->numplanes) ? (int)planeIdx : -1;
		}
		else
		{
			nodes[i].plane_index = -1;
		}
		nodes[i].children[0] = ResolveBspChildIndex (w, w->numnodes, numLeafs, src->children[0]);
		nodes[i].children[1] = ResolveBspChildIndex (w, w->numnodes, numLeafs, src->children[1]);
		CopyBox6 (nodes[i].minmaxs, src->minmaxs);
	}

	for (int i = 0; i < numLeafs; i++)
	{
		const mleaf_t *src = &w->leafs[i];
		leafs[i].contents = src->contents;
		CopyBox6 (leafs[i].minmaxs, src->minmaxs);
		leafs[i].is_tele_only = IsWorldLeafTeleOnly (w, src);
	}
}

static void UploadMapMediaBoxes (const r_map_media_box_t *boxes, size_t boxCount)
{
	QrMediumVolume volumes[QR_MAX_MEDIUM_VOLUMES];
	const uint32_t uploadCount = (uint32_t)boxCount;
	for (uint32_t i = 0u; i < uploadCount; i++)
	{
		const r_map_media_box_t *b = &boxes[i];
		QrMediumVolume           v = {0};

		for (int axis = 0; axis < 3; axis++)
		{
			v.worldFromLocal.matrix[axis][axis] = q_max (0.5f * (b->max[axis] - b->min[axis]), 0.5f);
			v.worldFromLocal.matrix[axis][3] = 0.5f * (b->min[axis] + b->max[axis]);
		}
		v.kind = b->kind;
		v.priority = (b->kind == QR_PARTICLE_MEDIUM_LAVA) ? 20 : ((b->kind == QR_PARTICLE_MEDIUM_SLIME) ? 10 : 0);
		v.flags = QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT;
		volumes[i] = v;
	}

	qrSetMediumVolumes (vulkan_globals.instance, uploadCount, uploadCount > 0u ? volumes : NULL);
}

void R_GpuParticles_UploadMapMedia (void)
{
	if (vulkan_globals.instance == NULL)
		return;

	const qmodel_t *w = cl.worldmodel;
	const int       numLeafs = (w != NULL) ? ((w->numleafs_lump > 0) ? w->numleafs_lump : w->numleafs) : 0;
	if (w == NULL || w->planes == NULL || w->nodes == NULL || w->leafs == NULL ||
	    w->numplanes <= 0 || w->numnodes <= 0 || numLeafs <= 1)
	{
		qrSetMediumVolumes (vulkan_globals.instance, 0u, NULL);
		return;
	}

	r_map_media_plane_t *planes = (r_map_media_plane_t *)calloc ((size_t)w->numplanes, sizeof (*planes));
	r_map_media_node_t  *nodes = (r_map_media_node_t *)calloc ((size_t)w->numnodes, sizeof (*nodes));
	r_map_media_leaf_t  *leafs = (r_map_media_leaf_t *)calloc ((size_t)numLeafs, sizeof (*leafs));
	if (planes == NULL || nodes == NULL || leafs == NULL)
	{
		free (planes);
		free (nodes);
		free (leafs);
		return;
	}

	PopulateMapMediaBspData (w, numLeafs, planes, nodes, leafs);

	const r_map_media_bsp_t bsp = {
		.planes = planes,
		.num_planes = (size_t)w->numplanes,
		.nodes = nodes,
		.num_nodes = (size_t)w->numnodes,
		.leafs = leafs,
		.num_leafs = (size_t)numLeafs,
	};

	r_map_media_box_t boxes[QR_MAX_MEDIUM_VOLUMES];
	const size_t      boxCount = R_MapMedia_BuildBoxes (&bsp, boxes, QR_MAX_MEDIUM_VOLUMES);

	free (planes);
	free (nodes);
	free (leafs);

	UploadMapMediaBoxes (boxes, boxCount);
}

typedef struct
{
	float              sizeScale;
	float              countScale;
	float              speedScale;
	float              sizeEndScale;
	float              velocityStretch;
	float              restitution;
	float              friction;
	QrGpuParticleFlags extraFlags;
	float              colorStart[4];
	float              colorEnd[4];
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
	burst->speedMin *= style->speedScale;
	burst->speedMax *= style->speedScale;
	burst->sizeStartMin *= style->sizeScale;
	burst->sizeStartMax *= style->sizeScale;
	burst->sizeEndScale = style->sizeEndScale;
	burst->velocityStretch = style->velocityStretch;
	burst->restitution = style->restitution;
	burst->friction = style->friction;
	burst->flags |= style->extraFlags;
	SetFloat4 (&burst->colorStart, style->colorStart[0], style->colorStart[1], style->colorStart[2], style->colorStart[3]);
	SetFloat4 (&burst->colorEnd, style->colorEnd[0], style->colorEnd[1], style->colorEnd[2], style->colorEnd[3]);
}

static void ApplyBloodStain (QrParticleBurstInfo *burst, float radiusUnits, float opacity, float wetness)
{
	burst->flags |= QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT;
	burst->stain.kind = QR_SURFACE_STAIN_BLOOD;
	burst->stain.radius = radiusUnits;
	burst->stain.opacity = opacity;
	burst->stain.wetness = wetness;
	burst->stain.heat = 0.0f;
	SetFloat3 (&burst->stain.color, 0.068f, 0.0f, 0.0f);
}

static void ApplyBloodMediumResponse (QrParticleBurstInfo *burst, int spawnedInLiquid)
{
	burst->flags |= QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
	                QR_GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE_BIT |
	                QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT;
	burst->mediumResponse.buoyancy = 1.95f;
	burst->mediumResponse.dragScale = 2.0f;
	burst->mediumResponse.quenchRate = 2.2f;
	burst->mediumResponse.hazardDecayRate = 4.5f;
	burst->mediumResponse.entrySpeedRetention = 0.14f;
	burst->mediumResponse.turbulenceScale = 0.55f;
	if (spawnedInLiquid)
	{
		burst->flags &= ~QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT;
		burst->speedMin *= 0.55f;
		burst->speedMax *= 0.55f;
	}
}

static const blood_style_t kBloodPrimaryStyles[3] = {
	{1.05f, 1.00f, 1.25f, 0.90f, 0.000f, 0.14f, 0.85f, QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT,
	 {0.068f, 0.0f, 0.0f, 1.0f}, {0.022f, 0.0f, 0.0f, 1.0f}},
	{1.25f, 1.50f, 1.00f, 0.90f, 0.012f, 0.04f, 0.94f, QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT,
	 {0.072f, 0.0f, 0.0f, 1.0f}, {0.028f, 0.0f, 0.0f, 1.0f}},
	{1.05f, 1.00f, 1.25f, 0.90f, 0.000f, 0.00f, 0.90f,
	 QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT | QR_GPU_PARTICLE_FLAG_KILL_ON_COLLISION_BIT,
	 {0.068f, 0.0f, 0.0f, 1.0f}, {0.022f, 0.0f, 0.0f, 1.0f}},
};

typedef struct
{
	vec3_t             org;
	vec3_t             sprayDir;
	float              cone;
	uint32_t           cluster;
	int                inLiquid;
	int                bloodMode;
	int                count;
	QrGpuParticleFlags flags;
} blood_spawn_cfg_t;

static void EmitBloodBurstPair (const blood_spawn_cfg_t *cfg)
{
	static const blood_style_t kFineStyles[3] = {
		{1.05f, 1.00f, 1.25f, 0.90f, 0.000f, 0.12f, 0.88f, QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT,
		 {0.056f, 0.0f, 0.0f, 1.0f}, {0.018f, 0.0f, 0.0f, 1.0f}},
		{0.95f, 1.50f, 1.00f, 0.85f, 0.014f, 0.03f, 0.95f, QR_GPU_PARTICLE_FLAG_KILL_ON_COLLISION_BIT,
		 {0.060f, 0.0f, 0.0f, 1.0f}, {0.024f, 0.0f, 0.0f, 1.0f}},
		{0.95f, 1.00f, 1.25f, 0.85f, 0.000f, 0.00f, 0.90f,
		 QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT | QR_GPU_PARTICLE_FLAG_KILL_ON_COLLISION_BIT,
		 {0.056f, 0.0f, 0.0f, 1.0f}, {0.018f, 0.0f, 0.0f, 1.0f}},
	};
	static const float kStainCfg[2][6] = {
		{6.0f, 0.60f, 0.85f, 3.6f, 0.44f, 0.78f},
		{6.8f, 0.68f, 0.92f, 4.0f, 0.50f, 0.85f},
	};
	static const float kPriLifeMin[2] = {13.5f, 1.6f};
	static const float kPriLifeMax[2] = {24.0f, 2.8f};
	static const float kFineLifeMin[2] = {9.0f, 1.2f};
	static const float kFineLifeMax[2] = {16.5f, 2.2f};

	const int                     instantKill = (cfg->bloodMode == 1) ? 1 : 0;
	const int                     isLiquidMode = (cfg->bloodMode == 2) ? 1 : 0;
	const int                     styleIdx = isLiquidMode ? 1 : (instantKill ? 2 : 0);
	const QrGpuParticleRenderMode mode =
		isLiquidMode ? QR_GPU_PARTICLE_RENDER_LIQUID : QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
	const float                  *stain = kStainCfg[isLiquidMode];

	QrParticleBurstInfo primary = MakeBaseBurst (cfg->org, cfg->sprayDir, cfg->cluster, mode, cfg->flags);
	primary.coneHalfAngleRadians = cfg->cone;
	primary.count = (uint32_t)CLAMP (14, cfg->count * 2, 96);
	primary.originJitterRadius = 2.2f;
	primary.speedMin = 43.75f;
	primary.speedMax = 143.75f;
	primary.sizeStartMin = 0.72f;
	primary.sizeStartMax = 1.18f;
	primary.lifetimeMin = kPriLifeMin[instantKill];
	primary.lifetimeMax = kPriLifeMax[instantKill];
	primary.gravityScale = 1.45f;
	primary.drag = 1.05f;
	ApplyBloodStyle (&primary, &kBloodPrimaryStyles[styleIdx]);
	ApplyBloodMediumResponse (&primary, cfg->inLiquid);
	primary.stain.kind = QR_SURFACE_STAIN_BLOOD;
	if (!cfg->inLiquid)
		ApplyBloodStain (&primary, stain[0], stain[1], stain[2]);
	EmitBurstSafe (&primary);

	QrParticleBurstInfo fine = primary;
	fine.flags = cfg->flags;
	fine.coneHalfAngleRadians = cfg->cone + 0.16f;
	fine.count = (uint32_t)CLAMP (8, cfg->count, 48);
	fine.originJitterRadius = 1.6f;
	fine.speedMin = 68.75f;
	fine.speedMax = 181.25f;
	fine.sizeStartMin = 0.52f;
	fine.sizeStartMax = 0.84f;
	fine.lifetimeMin = kFineLifeMin[instantKill];
	fine.lifetimeMax = kFineLifeMax[instantKill];
	fine.gravityScale = 1.40f;
	fine.drag = 1.35f;
	ApplyBloodStyle (&fine, &kFineStyles[styleIdx]);
	ApplyBloodMediumResponse (&fine, cfg->inLiquid);
	fine.stain.kind = QR_SURFACE_STAIN_BLOOD;
	if (!cfg->inLiquid)
		ApplyBloodStain (&fine, stain[3], stain[4], stain[5]);
	EmitBurstSafe (&fine);
}

void R_GpuParticles_SpawnBlood (const float org[3], const float dir[3], int color, int count, int allow_screen_blood)
{
	vec3_t            safeOrg, surfNormal;
	blood_spawn_cfg_t cfg = {0};

	const int bloodMode = R_GpuParticles_BloodMode ();
	if (bloodMode <= 0)
	{
		if (color == 225 && R_GpuParticles_Enabled ())
			R_GpuParticles_LightningImpact (org, NULL);
		return;
	}

	ResolveImpactSurface (org, 2.5f, safeOrg, surfNormal, NULL, NULL);
	CopyVec3 (safeOrg, cfg.org);
	cfg.cluster = ResolveBurstCluster (safeOrg);
	cfg.inLiquid = PointInLiquid (safeOrg);
	cfg.bloodMode = bloodMode;
	cfg.count = count;
	cfg.cone = 0.48f;

	if (dir != NULL && SafeNormalize3 (dir, cfg.sprayDir, surfNormal) > 0.05f)
	{
		cfg.sprayDir[2] += 0.12f;
		SafeNormalize3 (cfg.sprayDir, cfg.sprayDir, surfNormal);
	}
	else
	{
		CopyVec3 (surfNormal, cfg.sprayDir);
		cfg.cone = 0.78f;
	}

	const qboolean classicRest = (bloodMode == 3);
	cfg.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | (classicRest ? QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT : 0u);
	if (allow_screen_blood && CVAR_TO_BOOL (rt_blooddrops) && !RT_ScreenLiquids_IsAcidSuppressingBlood ())
		cfg.flags |= QR_GPU_PARTICLE_FLAG_SCREEN_BLOOD_BIT;

	EmitBloodBurstPair (&cfg);

	if (color == 225 && R_GpuParticles_Enabled ())
		R_GpuParticles_LightningImpact (org, NULL);
}

void R_GpuParticles_SpawnBloodStream (const float org[3], const float wallNormal[3], int count)
{
	static const float kFallbackDown[3] = {0.0f, 0.0f, -1.0f};
	static const float kFallbackN[3] = {1.0f, 0.0f, 0.0f};

	if (org == NULL || count <= 0)
		return;

	const int bloodMode = R_GpuParticles_BloodMode ();
	if (bloodMode <= 0)
	{
		vec3_t orgCopy = {org[0], org[1], org[2]};
		vec3_t downDir = {0.0f, 0.0f, -40.0f};
		R_RunParticleEffect (orgCopy, downDir, 73, CLAMP (1, count, 32));
		return;
	}

	vec3_t normN, mainDir, trickleDir;
	if (wallNormal != NULL)
		SafeNormalize3 (wallNormal, normN, kFallbackN);
	else
		CopyVec3 (kFallbackN, normN);

	mainDir[0] = normN[0] * 0.22f;
	mainDir[1] = normN[1] * 0.22f;
	mainDir[2] = normN[2] * 0.22f - 0.96f;
	SafeNormalize3 (mainDir, mainDir, kFallbackDown);

	trickleDir[0] = -normN[0] * 0.22f;
	trickleDir[1] = -normN[1] * 0.22f;
	trickleDir[2] = -normN[2] * 0.22f - 0.96f;
	SafeNormalize3 (trickleDir, trickleDir, kFallbackDown);

	const uint32_t                cluster = ResolveBurstCluster (org);
	const int                     inLiquid = PointInLiquid (org);
	const qboolean                instantKill = (bloodMode == 1);
	const qboolean                classicRest = (bloodMode == 3);
	const int                     styleIdx = (bloodMode == 2) ? 1 : (instantKill ? 2 : 0);
	const QrGpuParticleRenderMode mode =
		(bloodMode == 2) ? QR_GPU_PARTICLE_RENDER_LIQUID : QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;
	const QrGpuParticleFlags      flags =
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | (classicRest ? QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT : 0u);

	QrParticleBurstInfo stream = MakeBaseBurst (org, mainDir, cluster, mode, flags);
	stream.coneHalfAngleRadians = 0.30f;
	stream.count = (uint32_t)CLAMP (1, count, 32);
	stream.originJitterRadius = 1.1f;
	stream.speedMin = 12.0f;
	stream.speedMax = 38.0f;
	stream.sizeStartMin = 0.62f;
	stream.sizeStartMax = 1.02f;
	stream.lifetimeMin = instantKill ? 1.4f : 11.0f;
	stream.lifetimeMax = instantKill ? 2.4f : 19.0f;
	stream.gravityScale = 1.35f;
	stream.drag = 0.65f;
	ApplyBloodStyle (&stream, &kBloodPrimaryStyles[styleIdx]);
	ApplyBloodMediumResponse (&stream, inLiquid);
	stream.stain.kind = QR_SURFACE_STAIN_BLOOD;
	if (!inLiquid)
		ApplyBloodStain (&stream, (bloodMode == 2) ? 5.2f : 4.6f, (bloodMode == 2) ? 0.64f : 0.56f,
		                 (bloodMode == 2) ? 0.92f : 0.88f);
	EmitBurstSafe (&stream);

	QrParticleBurstInfo trickle = stream;
	SetFloat3 (&trickle.direction, trickleDir[0], trickleDir[1], trickleDir[2]);
	trickle.coneHalfAngleRadians = 0.18f;
	trickle.count = (uint32_t)q_max (1, CLAMP (1, count, 32) / 3);
	trickle.originJitterRadius = 0.8f;
	trickle.speedMin = 8.0f;
	trickle.speedMax = 24.0f;
	EmitBurstSafe (&trickle);
}

typedef struct
{
	const float       *start;
	const float       *end;
	vec3_t             sprayDir;
	int                steps;
	int                bloodMode;
	QrGpuParticleFlags flags;
	int                heavy;
} gib_trail_cfg_t;

static void EmitGibTrailSteps (const gib_trail_cfg_t *cfg)
{
	static const blood_style_t kGibStyles[3] = {
		{1.05f, 1.00f, 1.25f, 0.90f, 0.000f, 0.12f, 0.86f, QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT,
		 {0.062f, 0.0f, 0.0f, 1.0f}, {0.020f, 0.0f, 0.0f, 1.0f}},
		{1.25f, 1.50f, 1.00f, 0.90f, 0.012f, 0.04f, 0.94f, QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT,
		 {0.066f, 0.0f, 0.0f, 1.0f}, {0.026f, 0.0f, 0.0f, 1.0f}},
		{1.05f, 1.00f, 1.25f, 0.90f, 0.000f, 0.00f, 0.90f,
		 QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT | QR_GPU_PARTICLE_FLAG_KILL_ON_COLLISION_BIT,
		 {0.062f, 0.0f, 0.0f, 1.0f}, {0.020f, 0.0f, 0.0f, 1.0f}},
	};
	static const uint32_t kGibCount[2] = {3u, 6u};
	static const float    kGibJitter[2] = {1.6f, 2.2f};
	static const float    kGibLifeMin[2] = {12.0f, 1.4f};
	static const float    kGibLifeMax[2] = {22.5f, 2.4f};
	static const float    kGibRadius[2][2] = {{3.6f, 5.2f}, {4.0f, 5.8f}};
	static const float    kGibOpacity[2][2] = {{0.44f, 0.56f}, {0.50f, 0.64f}};
	static const float    kGibWet[2] = {0.85f, 0.92f};

	const int                     instantKill = (cfg->bloodMode == 1) ? 1 : 0;
	const int                     isLiquidMode = (cfg->bloodMode == 2) ? 1 : 0;
	const int                     heavyIdx = (cfg->heavy != 0) ? 1 : 0;
	const int                     styleIdx = isLiquidMode ? 1 : (instantKill ? 2 : 0);
	const QrGpuParticleRenderMode mode =
		isLiquidMode ? QR_GPU_PARTICLE_RENDER_LIQUID : QR_GPU_PARTICLE_RENDER_RETRO_SQUARE;

	for (int i = 0; i < cfg->steps; i++)
	{
		vec3_t              subPos;
		QrParticleBurstInfo burst;
		const float         t = (cfg->steps > 1) ? ((float)i / (float)(cfg->steps - 1)) : 0.5f;

		LerpVec3 (cfg->start, cfg->end, t, subPos);
		const int inLiquid = PointInLiquid (subPos);
		burst = MakeBaseBurst (subPos, cfg->sprayDir, ResolveBurstCluster (subPos), mode, cfg->flags);
		burst.coneHalfAngleRadians = 0.72f;
		burst.count = kGibCount[heavyIdx];
		burst.originJitterRadius = kGibJitter[heavyIdx];
		burst.speedMin = 18.0f;
		burst.speedMax = 68.0f;
		burst.sizeStartMin = 0.68f;
		burst.sizeStartMax = 1.12f;
		burst.lifetimeMin = kGibLifeMin[instantKill];
		burst.lifetimeMax = kGibLifeMax[instantKill];
		burst.gravityScale = 1.45f;
		burst.drag = 0.95f;
		ApplyBloodStyle (&burst, &kGibStyles[styleIdx]);
		ApplyBloodMediumResponse (&burst, inLiquid);
		burst.stain.kind = QR_SURFACE_STAIN_BLOOD;
		if (!inLiquid)
			ApplyBloodStain (&burst, kGibRadius[isLiquidMode][heavyIdx], kGibOpacity[isLiquidMode][heavyIdx],
			                 kGibWet[isLiquidMode]);
		EmitBurstSafe (&burst);
	}
}

void R_GpuParticles_SpawnGibTrail (const float start[3], const float end[3], int heavy)
{
	static const float kUp[3] = {0.0f, 0.0f, 1.0f};
	vec3_t             delta, unitDelta;
	gib_trail_cfg_t    cfg = {0};

	const int bloodMode = R_GpuParticles_BloodMode ();
	if (bloodMode <= 0)
		return;

	SubVec3 (end, start, delta);
	const float len = SafeNormalize3 (delta, unitDelta, kUp);
	if (len <= 0.05f)
		return;

	cfg.sprayDir[0] = unitDelta[0] * 0.40f;
	cfg.sprayDir[1] = unitDelta[1] * 0.40f;
	cfg.sprayDir[2] = unitDelta[2] * 0.40f + 0.60f;
	SafeNormalize3 (cfg.sprayDir, cfg.sprayDir, kUp);

	cfg.start = start;
	cfg.end = end;
	cfg.steps = CLAMP (1, (int)(len / (heavy ? 8.0f : 14.0f)), 4);
	cfg.bloodMode = bloodMode;
	cfg.heavy = heavy;
	const qboolean classicRest = (bloodMode == 3);
	cfg.flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | (classicRest ? QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT : 0u);
	const qboolean from_player_body = RT_IsPlayerSelfBloodOrigin (start);
	if (CVAR_TO_BOOL (rt_blooddrops) && !RT_ScreenLiquids_IsAcidSuppressingBlood () &&
	    (cl.stats[STAT_HEALTH] > 0 || !from_player_body))
		cfg.flags |= QR_GPU_PARTICLE_FLAG_SCREEN_BLOOD_BIT;

	EmitGibTrailSteps (&cfg);
}

static void ComputeSpikeFlightDir (const float curOrg[3], const float prevServerOrg[3],
                                   const float angles[3], float outDir[3])
{
	static const float kFallbackDir[3] = {1.0f, 0.0f, 0.0f};
	vec3_t             delta;

	SubVec3 (curOrg, prevServerOrg, delta);
	if (DistanceVec3 (curOrg, prevServerOrg) > 1.0f && SafeNormalize3 (delta, outDir, kFallbackDir) > 0.1f)
		return;

	vec3_t angCopy, fwd, right, up;
	CopyVec3 (angles, angCopy);
	AngleVectors (angCopy, fwd, right, up);
	fwd[2] = -fwd[2]; /* Quake alias/vectoangles pitch sign is inverted vs AngleVectors */
	SafeNormalize3 (fwd, outDir, kFallbackDir);
}

void R_GpuParticles_TrackSpikeEntity (int entnum, const float curOrg[3], const float prevServerOrg[3],
                                      const float angles[3], int superSpike)
{
	vec3_t               dir;
	gpu_tracked_spike_t *dst = NULL;

	if (!R_GpuParticles_Enabled () || entnum <= 0)
		return;

	ComputeSpikeFlightDir (curOrg, prevServerOrg, angles, dir);

	for (uint32_t i = 0u; i < MAX_TRACKED_SPIKES; i++)
	{
		if (s_trackedSpikes[i].valid && s_trackedSpikes[i].entnum == entnum)
		{
			dst = &s_trackedSpikes[i];
			break;
		}
	}

	if (dst == NULL)
	{
		dst = &s_trackedSpikes[s_trackedSpikeCursor % MAX_TRACKED_SPIKES];
		s_trackedSpikeCursor++;
	}

	dst->entnum = entnum;
	dst->lastSeen = cl.time;
	CopyVec3 (curOrg, dst->pos);
	CopyVec3 (dir, dst->dir);
	dst->superSpike = superSpike ? 1 : 0;
	dst->valid = true;
}

static float ScoreTrackedSpikeSlot (const gpu_tracked_spike_t *slot, const float org[3],
                                    int preferredSuper, float maxPerpDist)
{
	if (!slot->valid)
		return 1e9f;

	const double dt = cl.time - slot->lastSeen;
	if (dt < -0.05 || dt > 0.30)
		return 1e9f;

	vec3_t delta, closest;
	SubVec3 (org, slot->pos, delta);
	const float proj = DotProduct (delta, slot->dir);
	if (proj < -24.0f || proj > 280.0f)
		return 1e9f;

	ScaleAddVec3 (slot->pos, proj, slot->dir, closest);
	const float perpDist = DistanceVec3 (org, closest);
	const float perpLimit = (maxPerpDist > 0.0f) ? maxPerpDist : 28.0f;
	if (perpDist >= perpLimit)
		return 1e9f;

	const float typePenalty =
		(preferredSuper < 0 || slot->superSpike == (preferredSuper ? 1 : 0)) ? 0.0f : 12.0f;
	return perpDist + 0.05f * fabsf (proj) + typePenalty;
}

int R_GpuParticles_ConsumeTrackedSpike (const float org[3], int preferredSuper, float maxPerpDist,
                                        float outDir[3], int *outSuperSpike)
{
	int   bestIdx = -1;
	float bestScore = 1e8f;

	for (int i = 0; i < MAX_TRACKED_SPIKES; i++)
	{
		const float score = ScoreTrackedSpikeSlot (&s_trackedSpikes[i], org, preferredSuper, maxPerpDist);
		if (score < bestScore)
		{
			bestScore = score;
			bestIdx = i;
		}
	}

	if (bestIdx < 0)
		return 0;

	if (outDir != NULL)
		CopyVec3 (s_trackedSpikes[bestIdx].dir, outDir);
	if (outSuperSpike != NULL)
		*outSuperSpike = s_trackedSpikes[bestIdx].superSpike;
	s_trackedSpikes[bestIdx].valid = false;
	return 1;
}

static void BuildImpactContext (const float org[3], const float *incomingDirHint, gpu_impact_ctx_t *ctx)
{
	static const float kUp[3] = {0.0f, 0.0f, 1.0f};

	ctx->hasIncomingDir = 0;
	if (incomingDirHint != NULL && SafeNormalize3 (incomingDirHint, ctx->incomingDir, kUp) > 0.1f)
	{
		ctx->hasIncomingDir = 1;
	}
	else
	{
		vec3_t toOrg;
		SubVec3 (org, r_origin, toOrg);
		if (SafeNormalize3 (toOrg, ctx->incomingDir, kUp) > 0.1f)
			ctx->hasIncomingDir = 1;
	}

	ctx->brushEntNum = 0;
	ctx->surfaceHit = ResolveImpactSurface (org, 2.5f, ctx->safeOrg, ctx->surfNormal, ctx->surfacePos, &ctx->brushEntNum);
	if (!ctx->surfaceHit && ctx->hasIncomingDir)
	{
		ctx->surfNormal[0] = -ctx->incomingDir[0];
		ctx->surfNormal[1] = -ctx->incomingDir[1];
		ctx->surfNormal[2] = -ctx->incomingDir[2];
		ScaleAddVec3 (org, 1.5f, ctx->surfNormal, ctx->safeOrg);
	}
	ctx->cluster = ResolveBurstCluster (ctx->safeOrg);
}

static uint32_t NextDecalHash (void)
{
	s_impactDecalSeq = s_impactDecalSeq * 1664525u + 1013904223u;
	return s_impactDecalSeq ^ (s_impactDecalSeq >> 16u);
}

static qboolean IsSkyBehindSurface (const float pos[3], const float normal[3], int brushEntNum)
{
	vec3_t behind;

	if (brushEntNum > 0 && brushEntNum < cl.num_entities && cl.entities != NULL)
	{
		const entity_t *ent = &cl.entities[brushEntNum];
		vec3_t          ang, localPos, localNormal;

		if (!IsSolidBrushEntity (ent))
			return true;

		FillBrushMathAngles (ent, ang);
		PinnedNail_WorldToBrushLocal (ent->origin, ang, pos, normal, localPos, localNormal);
		ScaleAddVec3 (localPos, -2.0f, localNormal, behind);
		return SV_HullPointContents (&ent->model->hulls[0], ent->model->hulls[0].firstclipnode, behind) == CONTENTS_SKY;
	}

	if (cl.worldmodel == NULL || cl.worldmodel->hulls[0].clipnodes == NULL)
		return true;

	ScaleAddVec3 (pos, -2.0f, normal, behind);
	return SV_HullPointContents (&cl.worldmodel->hulls[0], cl.worldmodel->hulls[0].firstclipnode, behind) == CONTENTS_SKY;
}

typedef struct
{
	float    heatTime;
	float    holdTime;
	float    fadeTime;
	float    sizeUnits;
	float    depthUnits;
	uint32_t variant;
	uint32_t rot90;
} decal_stamp_spec_t;

static void ComputeDecalTangent (const float normal[3], uint32_t rot90, float outRu[3])
{
	static const float kFallbackU[3] = {1.0f, 0.0f, 0.0f};
	vec3_t             ref = {0.0f, 0.0f, 1.0f};
	vec3_t             u, v;

	if (fabsf (normal[2]) >= 0.9f)
	{
		ref[0] = 1.0f;
		ref[2] = 0.0f;
	}

	CrossProduct (ref, normal, u);
	SafeNormalize3 (u, u, kFallbackU);
	CrossProduct (normal, u, v);

	const uint32_t q = rot90 & 3u;
	const float    signU = (q == 0u || q == 3u) ? 1.0f : -1.0f;
	const float   *axis = (q & 1u) ? v : u;
	for (int r = 0; r < 3; r++)
		outRu[r] = axis[r] * signU;
}

static void BindDecalBrushAnchor (gpu_impact_decal_t *d, const float pos[3], const float normal[3],
                                  const float ru[3], int brushEntNum)
{
	if (brushEntNum > 0 && brushEntNum < cl.num_entities && cl.entities != NULL &&
	    cl.entities[brushEntNum].model != NULL && cl.entities[brushEntNum].model->type == mod_brush)
	{
		const entity_t *ent = &cl.entities[brushEntNum];
		vec3_t          ang, unusedPos;

		FillBrushMathAngles (ent, ang);
		PinnedNail_WorldToBrushLocal (ent->origin, ang, pos, normal, d->localPos, d->localNormal);
		PinnedNail_WorldToBrushLocal (ent->origin, ang, pos, ru, unusedPos, d->localTangent);
		d->brushEntNum = brushEntNum;
		d->brushModel = ent->model;
		return;
	}

	d->brushEntNum = 0;
	d->brushModel = NULL;
	CopyVec3 (pos, d->localPos);
	CopyVec3 (normal, d->localNormal);
	CopyVec3 (ru, d->localTangent);
}

static uint32_t AllocateImpactDecal (const float pos[3], const float normal[3], int brushEntNum,
                                     double spawnTime, const decal_stamp_spec_t *spec)
{
	const uint32_t      slot = s_impactDecalCursor;
	gpu_impact_decal_t *d = &s_impactDecals[slot];
	vec3_t              ru;

	ComputeDecalTangent (normal, spec->rot90, ru);
	BindDecalBrushAnchor (d, pos, normal, ru, brushEntNum);
	d->spawnTime = spawnTime;
	d->heatTime = spec->heatTime;
	d->holdTime = spec->holdTime;
	d->fadeTime = spec->fadeTime;
	d->sizeUnits = spec->sizeUnits;
	d->depthUnits = spec->depthUnits;
	d->variant = spec->variant;
	d->active = true;

	s_impactDecalCursor = (s_impactDecalCursor + 1u) % MAX_IMPACT_DECALS;
	return slot;
}

static void SpawnImpactDecal (const gpu_impact_ctx_t *ctx, int isNail, int superSpike)
{
	if (!ctx->surfaceHit || IsSkyBehindSurface (ctx->surfacePos, ctx->surfNormal, ctx->brushEntNum))
		return;

	const uint32_t           h = NextDecalHash ();
	const float              frac = (float)((h >> 8u) & 255u) / 255.0f;
	const float              sizeUnits = isNail ? ((superSpike ? 6.2f : 5.0f) + (superSpike ? 1.4f : 1.2f) * frac)
	                                            : (5.5f + 2.0f * frac);
	const decal_stamp_spec_t spec = {0.0f, 12.0f, 6.0f, sizeUnits, 2.2f, isNail ? 2u : (h & 1u), (h >> 2u) & 3u};

	AllocateImpactDecal (ctx->surfacePos, ctx->surfNormal, ctx->brushEntNum, cl.time, &spec);
}

typedef struct
{
	vec3_t pos;
	vec3_t normal;
	float  dist;
	int    brushEntNum;
} explosion_decal_hit_t;

static void AddExplosionHitCandidate (const float org[3], const float hitPos[3], const float hitNormal[3],
                                      int brushEntNum, explosion_decal_hit_t *hits, int *numHits)
{
	if (IsSkyBehindSurface (hitPos, hitNormal, brushEntNum))
		return;

	const float dist = DistanceVec3 (org, hitPos);
	if (dist > 32.0f)
		return;

	const float planeDist = DotProduct (hitPos, hitNormal);
	for (int i = 0; i < *numHits; i++)
	{
		if (hits[i].brushEntNum == brushEntNum && DotProduct (hits[i].normal, hitNormal) > 0.85f &&
		    fabsf (planeDist - DotProduct (hits[i].pos, hitNormal)) < 12.0f)
		{
			if (dist < hits[i].dist)
			{
				CopyVec3 (hitPos, hits[i].pos);
				CopyVec3 (hitNormal, hits[i].normal);
				hits[i].dist = dist;
			}
			return;
		}
	}

	if (*numHits < 7)
	{
		explosion_decal_hit_t *dst = &hits[*numHits];
		CopyVec3 (hitPos, dst->pos);
		CopyVec3 (hitNormal, dst->normal);
		dst->dist = dist;
		dst->brushEntNum = brushEntNum;
		(*numHits)++;
	}
}

static void SortExplosionHits (explosion_decal_hit_t *hits, int numHits)
{
	for (int i = 0; i < numHits - 1; i++)
	{
		for (int j = i + 1; j < numHits; j++)
		{
			if (hits[j].dist < hits[i].dist)
			{
				const explosion_decal_hit_t tmp = hits[i];
				hits[i] = hits[j];
				hits[j] = tmp;
			}
		}
	}
}

static void SpawnExplosionDecals (const float org[3])
{
	static const float kAxes[6][3] = {
		{1.0f, 0.0f, 0.0f},  {-1.0f, 0.0f, 0.0f},
		{0.0f, 1.0f, 0.0f},  {0.0f, -1.0f, 0.0f},
		{0.0f, 0.0f, 1.0f},  {0.0f, 0.0f, -1.0f},
	};
	static const float    kUp[3] = {0.0f, 0.0f, 1.0f};
	explosion_decal_hit_t hits[7];
	int                   numHits = 0;
	int                   initBrush = 0;
	vec3_t                safeOrg, initNormal, initPos;

	if (cl.worldmodel == NULL || cl.worldmodel->hulls[0].clipnodes == NULL || cl.time <= 0.0)
		return;

	if (ResolveImpactSurface (org, 2.0f, safeOrg, initNormal, initPos, &initBrush))
		AddExplosionHitCandidate (org, initPos, initNormal, initBrush, hits, &numHits);

	for (int i = 0; i < 6; i++)
	{
		vec3_t  end, nrm;
		trace_t probe;
		int     probeBrush = 0;

		ScaleAddVec3 (safeOrg, 32.0f, kAxes[i], end);
		if (!ProbeSolidSurfaces (safeOrg, end, &probe, &probeBrush))
			continue;

		SafeNormalize3 (probe.plane.normal, nrm, kUp);
		AddExplosionHitCandidate (org, probe.endpos, nrm, probeBrush, hits, &numHits);
	}

	SortExplosionHits (hits, numHits);

	const int emitCount = (numHits < 3) ? numHits : 3;
	for (int i = 0; i < emitCount; i++)
	{
		const uint32_t           h = NextDecalHash ();
		const float              frac = (float)((h >> 8u) & 255u) / 255.0f;
		const float              prox = 1.0f - 0.35f * (hits[i].dist / 32.0f);
		const float              sizeUnits = (40.0f + 12.0f * frac) * prox;
		const decal_stamp_spec_t spec = {
			0.0f, 18.0f, 8.0f, sizeUnits, 8.0f, (uint32_t)(IMPACT_DECAL_BLAST_BASE + (int)(h & 1u)), (h >> 2u) & 3u};

		AllocateImpactDecal (hits[i].pos, hits[i].normal, hits[i].brushEntNum, cl.time, &spec);
	}
}

static uint32_t StampLightningPoint (const float pos[3], const float normal[3], int brushEntNum, double stampTime)
{
	const uint32_t           h = NextDecalHash ();
	const float              frac = (float)((h >> 8u) & 255u) / 255.0f;
	const decal_stamp_spec_t spec = {
		1.8f, 3.8f, 3.0f, 9.0f + 2.0f * frac, 3.0f, (uint32_t)(IMPACT_DECAL_LIGHTNING_BASE + (int)(h & 1u)), (h >> 2u) & 3u};

	return AllocateImpactDecal (pos, normal, brushEntNum, stampTime, &spec);
}

static qboolean ResolveLightningHit (const float org[3], const float surfNormalHint[3],
                                     float outPos[3], float outNormal[3], int *outBrushEntNum)
{
	static const float kUp[3] = {0.0f, 0.0f, 1.0f};
	vec3_t             hintN, start, end, safeTmp;
	trace_t            probe;
	int                hitBrush = 0;

	if (surfNormalHint == NULL || cl.worldmodel == NULL || cl.worldmodel->hulls[0].clipnodes == NULL)
		return false;

	if (SafeNormalize3 (surfNormalHint, hintN, kUp) <= 0.1f)
		return false;

	ScaleAddVec3 (org, 4.0f, hintN, start);
	ScaleAddVec3 (org, -4.0f, hintN, end);
	if (ProbeSolidSurfaces (start, end, &probe, &hitBrush))
	{
		CopyVec3 (probe.endpos, outPos);
		SafeNormalize3 (probe.plane.normal, outNormal, hintN);
		*outBrushEntNum = hitBrush;
		return !IsSkyBehindSurface (outPos, outNormal, hitBrush);
	}

	if (ResolveImpactSurface (org, 2.5f, safeTmp, outNormal, outPos, &hitBrush) && DistanceVec3 (org, outPos) <= 5.0f)
	{
		*outBrushEntNum = hitBrush;
		return !IsSkyBehindSurface (outPos, outNormal, hitBrush);
	}

	return false;
}

static qboolean EvalLastLightningWorldPose (float outPos[3], float outNormal[3])
{
	if (!s_hasLastLightning)
		return false;

	if (s_lastLightningBrushEnt <= 0)
	{
		CopyVec3 (s_lastLightningLocalPos, outPos);
		CopyVec3 (s_lastLightningLocalNormal, outNormal);
		return true;
	}

	if (s_lastLightningBrushEnt >= cl.num_entities || cl.entities == NULL)
		return false;

	const entity_t *ent = &cl.entities[s_lastLightningBrushEnt];
	if (ent->model == NULL || ent->model != s_lastLightningBrushMod || ENTALPHA_DECODE (ent->alpha) <= 0.0f)
		return false;

	vec3_t ang;
	FillBrushMathAngles (ent, ang);
	PinnedNail_BrushLocalToWorld (ent->origin, ang, s_lastLightningLocalPos, s_lastLightningLocalNormal,
	                              outPos, outNormal);
	return true;
}

static void StoreLastLightningAnchor (const float hitPos[3], const float hitNormal[3], int brushEntNum)
{
	if (brushEntNum > 0 && brushEntNum < cl.num_entities && cl.entities != NULL &&
	    cl.entities[brushEntNum].model != NULL && cl.entities[brushEntNum].model->type == mod_brush)
	{
		const entity_t *ent = &cl.entities[brushEntNum];
		vec3_t          ang;

		FillBrushMathAngles (ent, ang);
		PinnedNail_WorldToBrushLocal (ent->origin, ang, hitPos, hitNormal,
		                              s_lastLightningLocalPos, s_lastLightningLocalNormal);
		s_lastLightningBrushEnt = brushEntNum;
		s_lastLightningBrushMod = ent->model;
	}
	else
	{
		s_lastLightningBrushEnt = 0;
		s_lastLightningBrushMod = NULL;
		CopyVec3 (hitPos, s_lastLightningLocalPos);
		CopyVec3 (hitNormal, s_lastLightningLocalNormal);
	}

	s_lastLightningTime = cl.time;
	s_hasLastLightning = true;
}

static void RefreshLastLightningDecal (void)
{
	gpu_impact_decal_t *prev = &s_impactDecals[s_lastLightningIdx % MAX_IMPACT_DECALS];
	if (prev->active && prev->variant >= IMPACT_DECAL_LIGHTNING_BASE &&
	    prev->variant < IMPACT_DECAL_LIGHTNING_BASE + IMPACT_DECAL_LIGHTNING_COUNT)
	{
		prev->spawnTime = cl.time;
	}
	s_lastLightningTime = cl.time;
}

static qboolean ProjectLightningSweepSample (const float samplePos[3], const float hitNormal[3],
                                             float outPos[3], float outNormal[3], int *outBrushEntNum)
{
	vec3_t  start, end;
	trace_t stepProbe;
	int     stepBrush = 0;

	ScaleAddVec3 (samplePos, 6.0f, hitNormal, start);
	ScaleAddVec3 (samplePos, -6.0f, hitNormal, end);
	if (!ProbeSolidSurfaces (start, end, &stepProbe, &stepBrush))
		return false;

	CopyVec3 (stepProbe.endpos, outPos);
	SafeNormalize3 (stepProbe.plane.normal, outNormal, hitNormal);
	*outBrushEntNum = stepBrush;
	return !IsSkyBehindSurface (outPos, outNormal, stepBrush);
}

static void StampLightningSweep (const float lastPos[3], const float hitPos[3], const float hitNormal[3],
                                 int brushEntNum, float dist, double dt)
{
	const int    steps = CLAMP (1, (int)(dist / 4.2f + 0.5f), 20);
	const double trailDt = (dt < 0.10) ? dt : 0.10;

	for (int s = 1; s <= steps; s++)
	{
		const float t = (float)s / (float)steps;
		vec3_t      stepPos, stepNormal;
		int         stepBrush = brushEntNum;

		if (s == steps)
		{
			CopyVec3 (hitPos, stepPos);
			CopyVec3 (hitNormal, stepNormal);
		}
		else
		{
			vec3_t samplePos;
			LerpVec3 (lastPos, hitPos, t, samplePos);
			if (!ProjectLightningSweepSample (samplePos, hitNormal, stepPos, stepNormal, &stepBrush))
				continue;
		}

		const double backOffset = (1.0 - (double)t) * trailDt;
		const double stampTime = (cl.time > backOffset) ? (cl.time - backOffset) : cl.time;
		s_lastLightningIdx = StampLightningPoint (stepPos, stepNormal, stepBrush, stampTime);
	}
}

static void SpawnLightningDecal (const float org[3], const float surfNormalHint[3])
{
	vec3_t hitPos, hitNormal, lastPos, lastNormal;
	int    hitBrush = 0;

	if (cl.time <= 0.0 || surfNormalHint == NULL)
		return;

	if (!ResolveLightningHit (org, surfNormalHint, hitPos, hitNormal, &hitBrush))
	{
		s_hasLastLightning = false;
		return;
	}

	const double   dt = cl.time - s_lastLightningTime;
	const qboolean hasPrev = EvalLastLightningWorldPose (lastPos, lastNormal);
	const float    dist = hasPrev ? DistanceVec3 (lastPos, hitPos) : 1e9f;
	const qboolean samePlane = hasPrev && dt >= 0.0 && dt <= 0.22 && DotProduct (lastNormal, hitNormal) > 0.78f;

	if (samePlane && dist < 3.0f)
	{
		RefreshLastLightningDecal ();
		return;
	}

	if (samePlane && dist <= 96.0f)
		StampLightningSweep (lastPos, hitPos, hitNormal, hitBrush, dist, dt);
	else
		s_lastLightningIdx = StampLightningPoint (hitPos, hitNormal, hitBrush, cl.time);

	StoreLastLightningAnchor (hitPos, hitNormal, hitBrush);
}

static qboolean EvalDecalWorldFrameRO (const gpu_impact_decal_t *d, float outPos[3], float outNormal[3], float outRu[3])
{
	static const float kFallbackU[3] = {1.0f, 0.0f, 0.0f};

	if (d->brushEntNum <= 0)
	{
		CopyVec3 (d->localPos, outPos);
		CopyVec3 (d->localNormal, outNormal);
		CopyVec3 (d->localTangent, outRu);
		return true;
	}

	if (d->brushEntNum >= cl.num_entities || cl.entities == NULL)
		return false;

	const entity_t *ent = &cl.entities[d->brushEntNum];
	if (ent->model == NULL || ent->model != d->brushModel || ent->msgtime != cl.mtime[0] ||
	    ENTALPHA_DECODE (ent->alpha) <= 0.0f)
		return false;

	vec3_t ang, unusedPos, rawRu, projRu;
	FillBrushMathAngles (ent, ang);
	PinnedNail_BrushLocalToWorld (ent->origin, ang, d->localPos, d->localNormal, outPos, outNormal);
	PinnedNail_BrushLocalToWorld (ent->origin, ang, d->localPos, d->localTangent, unusedPos, rawRu);

	const float proj = DotVec3 (rawRu, outNormal);
	for (int r = 0; r < 3; r++)
		projRu[r] = rawRu[r] - proj * outNormal[r];
	SafeNormalize3 (projRu, outRu, kFallbackU);
	return true;
}

static void BuildDecalTransformFromFrame (const gpu_impact_decal_t *d, const float worldPos[3],
                                          const float worldNormal[3], const float worldRu[3], QrTransform *out)
{
	vec3_t      rv;
	const float xyScale = d->sizeUnits * QR_QUAKE_UNIT_IN_METERS;
	const float zScale = ((d->depthUnits > 0.0f) ? d->depthUnits : 2.2f) * QR_QUAKE_UNIT_IN_METERS;

	CrossProduct (worldNormal, worldRu, rv);
	for (int r = 0; r < 3; r++)
	{
		out->matrix[r][0] = worldRu[r] * xyScale;
		out->matrix[r][1] = rv[r] * xyScale;
		out->matrix[r][2] = worldNormal[r] * zScale;
		out->matrix[r][3] = worldPos[r];
	}
}

static void ComputeDecalOpacityHeat (const gpu_impact_decal_t *d, float age, float *outOpacity, float *outHeat)
{
	float opacity = 1.0f;
	if (age > d->holdTime)
	{
		const float rem = 1.0f - (age - d->holdTime) / d->fadeTime;
		opacity = rem * rem;
	}

	float heat = 0.0f;
	if (d->heatTime > 0.0f && age < d->heatTime)
	{
		const float cool = 1.0f - age / d->heatTime;
		heat = cool * sqrtf (cool);
	}

	*outOpacity = opacity;
	*outHeat = heat;
}

void R_GpuParticles_UploadDecals (void)
{
	if (!R_GpuParticles_Enabled () || cl.time <= 0.0)
		return;

	for (uint32_t i = 0u; i < MAX_IMPACT_DECALS; i++)
	{
		const gpu_impact_decal_t *d = &s_impactDecals[i];
		if (!d->active)
			continue;

		const float age = (float)(cl.time - d->spawnTime);
		if (age < 0.0f || age >= d->holdTime + d->fadeTime)
			continue;

		float opacity = 0.0f;
		float heat = 0.0f;
		ComputeDecalOpacityHeat (d, age, &opacity, &heat);
		if (opacity <= 0.004f)
			continue;

		const gltexture_t *tex = s_impactDecalTex[d->variant % IMPACT_DECAL_TEX_COUNT];
		if (tex == NULL || tex->rtmaterial == QR_NO_MATERIAL)
			continue;

		vec3_t worldPos, worldNormal, worldRu;
		if (!EvalDecalWorldFrameRO (d, worldPos, worldNormal, worldRu))
			continue;

		QrDecalUploadInfo upload = {0};
		BuildDecalTransformFromFrame (d, worldPos, worldNormal, worldRu, &upload.transform);
		upload.material = tex->rtmaterial;
		upload.opacity = opacity;
		upload.emissiveHeat = heat;
		qrUploadDecal (vulkan_globals.instance, &upload);
	}
}

static void ResolveSparkRicochetDir (const gpu_impact_ctx_t *ctx, float outDir[3])
{
	CopyVec3 (ctx->surfNormal, outDir);
	if (!ctx->hasIncomingDir)
		return;

	if (!ctx->surfaceHit)
	{
		outDir[0] = -ctx->incomingDir[0];
		outDir[1] = -ctx->incomingDir[1];
		outDir[2] = -ctx->incomingDir[2];
		return;
	}

	const float vDotN = DotProduct (ctx->incomingDir, ctx->surfNormal);
	if (vDotN < -0.05f)
	{
		vec3_t refl, blended;
		ScaleAddVec3 (ctx->incomingDir, -2.0f * vDotN, ctx->surfNormal, refl);
		LerpVec3 (ctx->surfNormal, refl, 0.50f, blended);
		SafeNormalize3 (blended, outDir, ctx->surfNormal);
	}
}

static void EmitImpactDebrisBurst (const gpu_impact_ctx_t *ctx, uint32_t chipCount)
{
	QrParticleBurstInfo chips = MakeBaseBurst (
		ctx->safeOrg, ctx->surfNormal, ctx->cluster, QR_GPU_PARTICLE_RENDER_RETRO_SQUARE,
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
			QR_GPU_PARTICLE_FLAG_SAMPLE_SURFACE_COLOR_BIT | QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT |
			QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT | QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT);
	chips.coneHalfAngleRadians = 0.68f;
	chips.count = chipCount;
	chips.originJitterRadius = 1.5f;
	chips.speedMin = 85.0f;
	chips.speedMax = 235.0f;
	chips.sizeStartMin = 0.5625f;
	chips.sizeStartMax = 0.9375f;
	chips.sizeEndScale = 1.0f;
	chips.lifetimeMin = 3.5f;
	chips.lifetimeMax = 6.5f;
	chips.gravityScale = 1.18f;
	chips.drag = 0.42f;
	chips.restitution = 0.42f;
	chips.friction = 0.62f;
	SetFloat4 (&chips.colorStart, 0.64f, 0.59f, 0.50f, 1.0f);
	SetFloat4 (&chips.colorEnd, 0.42f, 0.39f, 0.34f, 1.0f);
	EmitBurstSafe (&chips);

	s_impactSparkAccum += chipCount;
	const uint32_t sparkCount = s_impactSparkAccum / 20u;
	s_impactSparkAccum %= 20u;
	if (sparkCount == 0u)
		return;

	vec3_t sparkDir;
	ResolveSparkRicochetDir (ctx, sparkDir);

	QrParticleBurstInfo sparks = MakeBaseBurst (
		ctx->safeOrg, sparkDir, ctx->cluster, QR_GPU_PARTICLE_RENDER_SPARK,
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT |
			QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT | QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT |
			QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT | QR_GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID_BIT);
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

static QrMaterial ResolveSpikeMaterial (int superSpike)
{
	qmodel_t *m = Mod_ForName (superSpike ? "progs/s_spike.mdl" : "progs/spike.mdl", false);
	if (m == NULL || m->type != mod_alias || m->extradata == NULL)
		return QR_NO_MATERIAL;

	const aliashdr_t *hdr = (const aliashdr_t *)m->extradata;
	if (hdr->numskins <= 0)
		return QR_NO_MATERIAL;

	const gltexture_t *tx = hdr->gltextures[0][0];
	return (tx != NULL) ? tx->rtmaterial : QR_NO_MATERIAL;
}

typedef struct
{
	float coneHalfAngleRadians;
	float originJitterRadius;
	float speedMin;
	float speedMax;
	float lifetimeMin;
	float lifetimeMax;
	int   superSpike;
} nail_burst_spec_t;

static void EmitNailParticleBurst (const float safeOrg[3], const float launchDir[3], uint32_t cluster,
                                   const nail_burst_spec_t *spec)
{
	QrParticleBurstInfo nail = MakeBaseBurst (
		safeOrg, launchDir, cluster, QR_GPU_PARTICLE_RENDER_NAIL_3D,
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
			QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT);
	nail.coneHalfAngleRadians = spec->coneHalfAngleRadians;
	nail.count = 1u;
	nail.originJitterRadius = spec->originJitterRadius;
	nail.speedMin = spec->speedMin;
	nail.speedMax = spec->speedMax;
	nail.sizeStartMin = 10.17f;
	nail.sizeStartMax = 10.17f;
	nail.sizeEndScale = 1.0f;
	nail.lifetimeMin = spec->lifetimeMin;
	nail.lifetimeMax = spec->lifetimeMax;
	nail.gravityScale = 1.35f;
	nail.drag = 0.22f;
	nail.restitution = 0.48f;
	nail.friction = 0.45f;
	nail.spinSpeed = 24.0f;
	nail.material = ResolveSpikeMaterial (spec->superSpike);
	if (nail.material != QR_NO_MATERIAL)
	{
		SetFloat4 (&nail.colorStart, 1.0f, 1.0f, 1.0f, 1.0f);
		SetFloat4 (&nail.colorEnd, 1.0f, 1.0f, 1.0f, 1.0f);
	}
	else if (spec->superSpike)
	{
		SetFloat4 (&nail.colorStart, 0.115f, 0.115f, 0.115f, 1.0f);
		SetFloat4 (&nail.colorEnd, 0.095f, 0.095f, 0.095f, 1.0f);
	}
	else
	{
		SetFloat4 (&nail.colorStart, 0.12f, 0.08f, 0.05f, 1.0f);
		SetFloat4 (&nail.colorEnd, 0.10f, 0.065f, 0.04f, 1.0f);
	}
	EmitBurstSafe (&nail);
}

static void EmitSpikeRicochet (const gpu_impact_ctx_t *ctx, int superSpike)
{
	vec3_t bounceDir;
	float  speedMin = 135.0f;
	float  speedMax = 240.0f;

	CopyVec3 (ctx->surfNormal, bounceDir);
	if (ctx->hasIncomingDir)
	{
		const float vDotN = DotProduct (ctx->incomingDir, ctx->surfNormal);
		if (ctx->surfaceHit && vDotN < -0.05f)
		{
			vec3_t refl, blended;
			ScaleAddVec3 (ctx->incomingDir, -2.0f * vDotN, ctx->surfNormal, refl);
			LerpVec3 (refl, ctx->surfNormal, 0.18f, blended);
			SafeNormalize3 (blended, bounceDir, ctx->surfNormal);
			const float graze = 1.0f - fabsf (vDotN);
			speedMin = 115.0f + 95.0f * graze;
			speedMax = 195.0f + 165.0f * graze;
		}
		else
		{
			vec3_t fallback;
			CopyVec3 (ctx->surfNormal, fallback);
			fallback[2] += 0.25f;
			SafeNormalize3 (fallback, bounceDir, ctx->surfNormal);
		}
	}

	const nail_burst_spec_t spec = {0.24f, 0.5f, speedMin, speedMax, 10.0f, 16.0f, superSpike};
	EmitNailParticleBurst (ctx->safeOrg, bounceDir, ctx->cluster, &spec);
}

void R_GpuParticles_EjectPinnedNail (const float worldPos[3], const float centerPos[3], int superSpike)
{
	static const float kUp[3] = {0.0f, 0.0f, 1.0f};
	vec3_t             delta, launchDir, safePos, dummyNormal;

	if (!R_GpuParticles_Enabled () || worldPos == NULL)
		return;

	if (centerPos != NULL)
		SubVec3 (worldPos, centerPos, delta);
	else
		CopyVec3 (kUp, delta);

	delta[2] += 18.0f;
	SafeNormalize3 (delta, launchDir, kUp);
	ResolveImpactSurface (worldPos, 2.0f, safePos, dummyNormal, NULL, NULL);

	const nail_burst_spec_t spec = {0.65f, 1.2f, 120.0f, 290.0f, 8.0f, 14.0f, superSpike};
	EmitNailParticleBurst (safePos, launchDir, ResolveBurstCluster (safePos), &spec);
}

void R_ParticleGunshot (const float org[3], int count)
{
	gpu_impact_ctx_t ctx;

	if (!CVAR_TO_BOOL (new_particles))
	{
		vec3_t posCopy;
		CopyVec3 (org, posCopy);
		R_RunParticleEffect (posCopy, vec3_origin, 0, count);
		return;
	}

	if (!R_GpuParticles_Enabled ())
		return;

	const uint32_t pelletScale = (uint32_t)CLAMP (1, (count + 10) / 20, 8);
	BuildImpactContext (org, NULL, &ctx);
	EmitImpactDebrisBurst (&ctx, 8u * pelletScale);
	SpawnImpactDecal (&ctx, 0, 0);
}

void R_GpuParticles_SpikeImpact (const float org[3], int superSpike)
{
	vec3_t           inDir;
	const float     *dirHint = NULL;
	gpu_impact_ctx_t ctx;

	if (!R_GpuParticles_Enabled ())
		return;

	if (R_GpuParticles_ConsumeTrackedSpike (org, superSpike, 0.0f, inDir, NULL))
		dirHint = inDir;

	BuildImpactContext (org, dirHint, &ctx);
	EmitImpactDebrisBurst (&ctx, superSpike ? 20u : 10u);
	SpawnImpactDecal (&ctx, 1, superSpike);

	const pinned_wall_impact_t wallImpact = {
		org, dirHint, ctx.surfacePos, ctx.surfNormal, ctx.surfaceHit, superSpike,
	};
	if (!R_PinnedNails_TryStickWall (&wallImpact))
		EmitSpikeRicochet (&ctx, superSpike);
}

void R_GpuParticles_LightningImpact (const float org[3], const float surfNormalHint[3])
{
	static const float kUp[3] = {0.0f, 0.0f, 1.0f};
	vec3_t             safeOrg, surfNormal;

	if (!R_GpuParticles_Enabled ())
		return;

	if (!ResolveImpactSurface (org, 2.5f, safeOrg, surfNormal, NULL, NULL) && surfNormalHint != NULL &&
	    SafeNormalize3 (surfNormalHint, surfNormal, kUp) > 0.1f)
	{
		ScaleAddVec3 (org, 2.5f, surfNormal, safeOrg);
	}

	const uint32_t cluster = ResolveBurstCluster (safeOrg);

	QrParticleBurstInfo sparks = MakeBaseBurst (
		safeOrg, surfNormal, cluster, QR_GPU_PARTICLE_RENDER_SPARK,
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT |
			QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
			QR_GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID_BIT);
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
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
			QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
			QR_GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID_BIT | QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT);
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
	SetFloat4 (&slag.colorEnd, 0.55f, 0.045f, 0.002f, 1.0f);
	EmitBurstSafe (&slag);

	if (surfNormalHint != NULL)
		SpawnLightningDecal (org, surfNormalHint);
}

static void EmitExplosionLayers (const float safeOrg[3], const float dir[3], float cone,
                                 const QrFloat4D *sparkStart, const QrFloat4D *sparkEnd,
                                 const QrFloat4D *flashStart, const QrFloat4D *flashEnd)
{
	const uint32_t cluster = ResolveBurstCluster (safeOrg);

	QrParticleBurstInfo sparks = MakeBaseBurst (
		safeOrg, dir, cluster, QR_GPU_PARTICLE_RENDER_SPARK,
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT |
			QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT | QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT |
			QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT | QR_GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID_BIT);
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
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT |
			QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
			QR_GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID_BIT);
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
		QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
			QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
			QR_GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID_BIT | QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT);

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
	const QrFloat4D cinderEnd = {{0.15f, 0.010f, 0.0005f, 1.0f}};

	if (!R_GpuParticles_Enabled ())
		return;

	cone = ResolveExplosionCone (org, safeOrg, dir);
	EmitExplosionLayers (safeOrg, dir, cone, &sparkStart, &sparkEnd, &flashStart, &flashEnd);
	EmitExplosionCinders (safeOrg, dir, cone, &cinderStart, &cinderEnd);
	SpawnExplosionDecals (org);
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
	const QrFloat4D cinderEnd = {{0.35f, 0.06f, 0.40f, 1.0f}};

	if (!R_GpuParticles_Enabled ())
		return;

	cone = ResolveExplosionCone (org, safeOrg, dir);
	EmitExplosionLayers (safeOrg, dir, cone, &sparkStart, &sparkEnd, &flashStart, &flashEnd);
	EmitExplosionCinders (safeOrg, dir, cone, &cinderStart, &cinderEnd);
	SpawnExplosionDecals (org);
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
	cCinderEnd.data[3] = 1.0f;

	cone = ResolveExplosionCone (org, safeOrg, dir);
	EmitExplosionLayers (safeOrg, dir, cone, &c0, &c1, &cFlash0, &cFlash1);
	EmitExplosionCinders (safeOrg, dir, cone, &c0, &cCinderEnd);
	SpawnExplosionDecals (org);
}

typedef struct
{
	float              crownStart[4];
	float              crownEnd[4];
	float              sprayStart[4];
	float              sprayEnd[4];
	float              emission;
	QrGpuParticleFlags extraFlags;
	int                classicColor;
} liquid_splash_style_t;

static const liquid_splash_style_t *ResolveLiquidSplashStyle (int contents)
{
	static const liquid_splash_style_t kWater = {
		{0.42f, 0.64f, 0.82f, 0.92f}, {0.72f, 0.86f, 0.96f, 0.0f},
		{0.76f, 0.88f, 0.96f, 0.78f}, {0.90f, 0.95f, 1.00f, 0.0f},
		0.0f, 0u, 40,
	};
	static const liquid_splash_style_t kSlime = {
		{0.20f, 0.48f, 0.07f, 0.92f}, {0.36f, 0.65f, 0.12f, 0.0f},
		{0.38f, 0.68f, 0.15f, 0.78f}, {0.52f, 0.78f, 0.24f, 0.0f},
		0.0f, 0u, 57,
	};
	static const liquid_splash_style_t kLava = {
		{1.00f, 0.36f, 0.04f, 0.96f}, {0.55f, 0.08f, 0.01f, 0.0f},
		{1.00f, 0.62f, 0.14f, 0.85f}, {0.70f, 0.14f, 0.02f, 0.0f},
		6.0f, QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT, 73,
	};

	if (contents == CONTENTS_LAVA)
		return &kLava;
	if (contents == CONTENTS_SLIME)
		return &kSlime;
	return &kWater;
}

void R_GpuParticles_WaterSplash (const float org[3], const float vel[3], int contents)
{
	static const float           kUp[3] = {0.0f, 0.0f, 1.0f};
	const float                  speed = R_WaterSplash_ComputeSpeed (vel);
	const float                  intensity = R_WaterSplash_ComputeIntensity (speed);
	const liquid_splash_style_t *style;

	if (org == NULL || intensity <= 0.0f)
		return;

	style = ResolveLiquidSplashStyle (contents);

	if (!CVAR_TO_BOOL (new_particles))
	{
		vec3_t posCopy, dirUp = {0.0f, 0.0f, 1.0f};
		const int count = CLAMP (16, (int)(18.0f + 46.0f * intensity), 64);
		CopyVec3 (org, posCopy);
		posCopy[2] += 2.0f;
		R_RunParticleEffect (posCopy, dirUp, style->classicColor, count);
		return;
	}

	if (!R_GpuParticles_Enabled ())
		return;

	vec3_t spawnOrg, sprayDir;
	CopyVec3 (org, spawnOrg);
	spawnOrg[2] += 2.0f;

	if (vel != NULL)
	{
		sprayDir[0] = -vel[0] * 0.0005f;
		sprayDir[1] = -vel[1] * 0.0005f;
		sprayDir[2] = 1.0f;
		SafeNormalize3 (sprayDir, sprayDir, kUp);
	}
	else
	{
		CopyVec3 (kUp, sprayDir);
	}

	const uint32_t           cluster = ResolveBurstCluster (spawnOrg);
	const QrGpuParticleFlags flags = QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | style->extraFlags;

	QrParticleBurstInfo crown = MakeBaseBurst (spawnOrg, sprayDir, cluster, QR_GPU_PARTICLE_RENDER_LIQUID, flags);
	crown.coneHalfAngleRadians = 0.55f;
	crown.count = (uint32_t)CLAMP (20, (int)(24.0f + 72.0f * intensity), 96);
	crown.originJitterRadius = 3.5f + 4.5f * intensity;
	crown.speedMin = 65.0f + 95.0f * intensity;
	crown.speedMax = 145.0f + 195.0f * intensity;
	crown.sizeStartMin = 0.85f + 0.35f * intensity;
	crown.sizeStartMax = 1.45f + 0.65f * intensity;
	crown.sizeEndScale = 0.35f;
	crown.velocityStretch = 0.014f;
	crown.lifetimeMin = 0.45f + 0.25f * intensity;
	crown.lifetimeMax = 0.85f + 0.55f * intensity;
	crown.gravityScale = 1.35f;
	crown.drag = 0.75f;
	crown.restitution = 0.15f;
	crown.friction = 0.60f;
	crown.emission = style->emission;
	SetFloat4 (&crown.colorStart, style->crownStart[0], style->crownStart[1], style->crownStart[2], style->crownStart[3]);
	SetFloat4 (&crown.colorEnd, style->crownEnd[0], style->crownEnd[1], style->crownEnd[2], style->crownEnd[3]);
	EmitBurstSafe (&crown);

	QrParticleBurstInfo spray = MakeBaseBurst (spawnOrg, kUp, cluster, QR_GPU_PARTICLE_RENDER_LIQUID, flags);
	spray.coneHalfAngleRadians = 1.15f;
	spray.count = (uint32_t)CLAMP (14, (int)(16.0f + 48.0f * intensity), 64);
	spray.originJitterRadius = 4.0f + 5.0f * intensity;
	spray.speedMin = 80.0f + 110.0f * intensity;
	spray.speedMax = 170.0f + 220.0f * intensity;
	spray.sizeStartMin = 0.55f + 0.20f * intensity;
	spray.sizeStartMax = 1.05f + 0.45f * intensity;
	spray.sizeEndScale = 0.25f;
	spray.velocityStretch = 0.016f;
	spray.lifetimeMin = 0.35f + 0.20f * intensity;
	spray.lifetimeMax = 0.70f + 0.40f * intensity;
	spray.gravityScale = 1.20f;
	spray.drag = 1.15f;
	spray.restitution = 0.10f;
	spray.friction = 0.50f;
	spray.emission = style->emission;
	SetFloat4 (&spray.colorStart, style->sprayStart[0], style->sprayStart[1], style->sprayStart[2], style->sprayStart[3]);
	SetFloat4 (&spray.colorEnd, style->sprayEnd[0], style->sprayEnd[1], style->sprayEnd[2], style->sprayEnd[3]);
	EmitBurstSafe (&spray);
}
