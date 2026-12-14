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
#include "r_pinned_nails.h"
#include "r_pinned_nails_math.h"
#include "r_gpu_part.h"
#include "qr_physics.h"

#include <float.h>
#include <math.h>

extern cvar_t r_drawentities;
extern cvar_t chase_active;
extern cvar_t r_lerpmodels;
extern cvar_t r_lerpmove;
extern cvar_t rt_model_rough;
extern cvar_t rt_model_metal;
extern int    SV_HullPointContents (hull_t *hull, int num, vec3_t p);

#define MAX_WALL_PINNED_NAILS    256
#define MAX_MONSTER_PINNED_NAILS 256
#define MAX_WALL_PIN_NAILS       QR_MAX_ACTIVE_RAGDOLLS
#define MAX_NAILS_PER_MONSTER    24
#define PINNED_NAIL_UNIQUEID_TAG (5ull << 60)

typedef struct
{
	qmodel_t             *model;
	const aliashdr_t     *hdr;
	pinned_spike_bounds_t bounds;
	int                   valid;
} pinned_spike_cache_t;

typedef struct
{
	const qmodel_t *brushModel;
	double          spawnTime;
	int             brushEntNum;
	float           rollRadians;
	float           embedFrac;
	uint32_t        spawnSerial;
	int             superSpike;
	qboolean        active;
	vec3_t          localPos;
	vec3_t          localDir;
	vec3_t          lastWorldPos;
} pinned_wall_nail_t;

typedef struct
{
	const qmodel_t *model;
	double          spawnTime;
	int             entnum;
	uint32_t        i0;
	uint32_t        i1;
	uint32_t        i2;
	uint32_t        severGen;
	int             severedSurf;
	float           rollRadians;
	float           embedFrac;
	float           decalSizeUnits;
	uint32_t        decalRot90;
	uint32_t        spawnSerial;
	int             superSpike;
	qboolean        active;
	float           bary[3];
	float           localDir[3];
	vec3_t          lastWorldPos;
} pinned_monster_nail_t;

typedef struct
{
	qboolean active;
	int      entnum;
	uint32_t spawnSerial;
	float    rollRadians;
	float    embedFrac;
	float    decalSizeUnits;
	float    decalDepthUnits;
	uint32_t decalRot90;
	vec3_t   nailHitPos;
	vec3_t   decalCenterPos;
	vec3_t   pinDir;
	vec3_t   decalNormal;
	vec3_t   decalTangent;
} pinned_wall_pin_t;

/* Main-thread mutated only; R_PinnedNails_Upload reads strictly as const in R_DrawViewModelTask. */
static pinned_spike_cache_t  s_spikeCache[2];
static pinned_wall_nail_t    s_wallNails[MAX_WALL_PINNED_NAILS];
static pinned_monster_nail_t s_monsterNails[MAX_MONSTER_PINNED_NAILS];
static pinned_wall_pin_t     s_wallPinNails[MAX_WALL_PIN_NAILS];
static uint32_t              s_wallCursor = 0u;
static uint32_t              s_monsterCursor = 0u;
static uint32_t              s_wallPinCursor = 0u;
static uint32_t              s_pinnedNailSeq = 1u;
static uint32_t              s_pinnedNailSerial = 1u;
static double                s_lastPointBlankTime = -10.0;
static float                *s_monsterWorldVerts = NULL;
static uint32_t              s_monsterWorldVertsCap = 0u;

static const float kPinnedTwoPi = 6.28318530717958647692f;

static uint32_t NextPinnedRand (void)
{
	s_pinnedNailSeq = s_pinnedNailSeq * 1664525u + 1013904223u;
	return s_pinnedNailSeq ^ (s_pinnedNailSeq >> 16u);
}

static uint32_t NextPinnedSerial (void)
{
	if (++s_pinnedNailSerial == 0u)
		s_pinnedNailSerial = 1u;
	return s_pinnedNailSerial;
}

static void VecCopy3 (const float src[3], float dst[3])
{
	dst[0] = src[0];
	dst[1] = src[1];
	dst[2] = src[2];
}

static float VecDot3 (const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static float VecNormalize3 (const float in[3], float out[3], const float fallback[3])
{
	const float lenSq = VecDot3 (in, in);
	if (lenSq <= 1e-12f)
	{
		VecCopy3 (fallback, out);
		return 0.0f;
	}
	const float len = sqrtf (lenSq);
	out[0] = in[0] / len;
	out[1] = in[1] / len;
	out[2] = in[2] / len;
	return len;
}

static float VecDistSq3 (const float a[3], const float b[3])
{
	const float dx = a[0] - b[0];
	const float dy = a[1] - b[1];
	const float dz = a[2] - b[2];
	return dx * dx + dy * dy + dz * dz;
}

static int VecCompare3 (const float a[3], const float b[3])
{
	return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}

static void VecMA3 (const float base[3], float scale, const float dir[3], float out[3])
{
	out[0] = base[0] + scale * dir[0];
	out[1] = base[1] + scale * dir[1];
	out[2] = base[2] + scale * dir[2];
}

static int LoadSpikeAliasModel (int slot, qmodel_t **outModel, const aliashdr_t **outHdr)
{
	qmodel_t *m = Mod_ForName (slot ? "progs/s_spike.mdl" : "progs/spike.mdl", false);
	if (m == NULL && slot != 0)
		m = Mod_ForName ("progs/spike.mdl", false);
	if (m == NULL || m->type != mod_alias || m->needload)
		return 0;
	if (m->extradata == NULL || m->rtvertices == NULL || m->rtindices == NULL)
		return 0;

	const aliashdr_t *hdr = (const aliashdr_t *)Mod_Extradata (m);
	if (hdr == NULL || hdr->numverts_vbo <= 0 || hdr->numindexes < 3)
		return 0;

	*outModel = m;
	*outHdr = hdr;
	return 1;
}

static int ComputeSpikeRawXBounds (const qmodel_t *m, int vertCount, float *outMinX, float *outMaxX)
{
	float minX = FLT_MAX;
	float maxX = -FLT_MAX;
	for (int i = 0; i < vertCount; i++)
	{
		const float vx = m->rtvertices[i].position[0];
		if (vx < minX)
			minX = vx;
		if (vx > maxX)
			maxX = vx;
	}
	*outMinX = minX;
	*outMaxX = maxX;
	return (maxX > minX) ? 1 : 0;
}

static int IsSpikeCacheSlotValid (const pinned_spike_cache_t *cache)
{
	return cache != NULL && cache->valid && cache->model != NULL && cache->model->type == mod_alias &&
	       !cache->model->needload && cache->hdr != NULL && cache->hdr == (const aliashdr_t *)cache->model->extradata &&
	       cache->model->rtvertices != NULL && cache->model->rtindices != NULL;
}

static int EnsureSpikeModelCached (int superSpike)
{
	const int             slot = superSpike ? 1 : 0;
	pinned_spike_cache_t *entry = &s_spikeCache[slot];

	if (IsSpikeCacheSlotValid (entry))
		return 1;

	*entry = (pinned_spike_cache_t){0};
	qmodel_t         *m = NULL;
	const aliashdr_t *hdr = NULL;
	float             minX = 0.0f;
	float             maxX = 0.0f;
	if (!LoadSpikeAliasModel (slot, &m, &hdr) || !ComputeSpikeRawXBounds (m, hdr->numverts_vbo, &minX, &maxX))
		return 0;

	entry->model = m;
	entry->hdr = hdr;
	entry->bounds.minRawX = minX;
	entry->bounds.maxRawX = maxX;
	for (int k = 0; k < 3; k++)
	{
		entry->bounds.scale[k] = hdr->scale[k];
		entry->bounds.scaleOrigin[k] = hdr->scale_origin[k];
	}
	entry->valid = 1;
	return 1;
}

void R_PinnedNails_Clear (void)
{
	for (int i = 0; i < 2; i++)
		s_spikeCache[i] = (pinned_spike_cache_t){0};
	for (uint32_t i = 0u; i < MAX_WALL_PINNED_NAILS; i++)
		s_wallNails[i] = (pinned_wall_nail_t){0};
	for (uint32_t i = 0u; i < MAX_MONSTER_PINNED_NAILS; i++)
		s_monsterNails[i] = (pinned_monster_nail_t){0};
	for (uint32_t i = 0u; i < MAX_WALL_PIN_NAILS; i++)
		s_wallPinNails[i] = (pinned_wall_pin_t){0};
	s_wallCursor = 0u;
	s_monsterCursor = 0u;
	s_wallPinCursor = 0u;
	s_lastPointBlankTime = -10.0;
	if (s_monsterWorldVerts != NULL)
	{
		Mem_Free (s_monsterWorldVerts);
		s_monsterWorldVerts = NULL;
		s_monsterWorldVertsCap = 0u;
	}
}

void R_PinnedNails_OnModelsReloaded (void)
{
	int need_std = 0;
	int need_super = 0;

	for (int i = 0; i < 2; i++)
		s_spikeCache[i] = (pinned_spike_cache_t){0};
	for (uint32_t i = 0u; i < MAX_MONSTER_PINNED_NAILS; i++)
		s_monsterNails[i] = (pinned_monster_nail_t){0};
	s_monsterCursor = 0u;

	for (uint32_t i = 0u; i < MAX_WALL_PINNED_NAILS; i++)
	{
		if (!s_wallNails[i].active)
			continue;
		if (s_wallNails[i].superSpike)
			need_super = 1;
		else
			need_std = 1;
	}
	for (uint32_t i = 0u; i < MAX_WALL_PIN_NAILS; i++)
	{
		if (s_wallPinNails[i].active)
			need_super = 1;
	}
	if (need_std)
		EnsureSpikeModelCached (0);
	if (need_super)
		EnsureSpikeModelCached (1);
}

static int SelectAliasFramePose (const entity_t *ent, const aliashdr_t *hdr, int *outNumPoses, double *outInterval)
{
	int frame = ent->frame;
	if (frame < 0 || frame >= hdr->numframes)
		frame = 0;

	int       posenum = hdr->frames[frame].firstpose;
	const int numposes = hdr->frames[frame].numposes;
	double    interval = 0.1;
	if (numposes > 1 && hdr->frames[frame].interval > 1e-4f)
		interval = (double)hdr->frames[frame].interval;

	if (numposes > 1)
	{
		const double stepRate = (ent->lerptime > 1e-4) ? ent->lerptime : interval;
		posenum += (int)(cl.time / stepRate) % numposes;
	}
	if (posenum < 0 || posenum >= hdr->numposes)
		posenum = 0;

	*outNumPoses = numposes;
	*outInterval = interval;
	return posenum;
}

static float ComputePoseBlendRO (const entity_t *ent, int numposes, double interval)
{
	double dur = interval;
	if ((ent->lerpflags & LERP_FINISH) != 0 && numposes == 1)
		dur = ent->lerpfinish - ent->lerpstart;
	else if (ent->lerptime > 1e-4)
		dur = ent->lerptime;

	const float blend = (dur > 1e-6) ? (float)((cl.time - ent->lerpstart) / dur) : 1.0f;
	return CLAMP (0.0f, blend, 1.0f);
}

static void ResolveAliasPoseRO (const entity_t *ent, const aliashdr_t *hdr, int *outPose1, int *outPose2,
                                float *outBlend)
{
	int       numposes = 1;
	double    interval = 0.1;
	const int posenum = SelectAliasFramePose (ent, hdr, &numposes, &interval);

	const qboolean noLerp = !r_lerpmodels.value || ((ent->model->flags & MOD_NOLERP) && r_lerpmodels.value != 2);
	if (noLerp || (ent->lerpflags & (LERP_RESETANIM | LERP_RESETANIM2)) != 0 || hdr->numposes <= 1)
	{
		*outPose1 = posenum;
		*outPose2 = posenum;
		*outBlend = 0.0f;
		return;
	}

	if (ent->currentpose != posenum)
	{
		const int prev = (ent->currentpose >= 0 && ent->currentpose < hdr->numposes) ? ent->currentpose : posenum;
		*outPose1 = prev;
		*outPose2 = posenum;
		*outBlend = 0.0f;
		return;
	}

	const int prev = (ent->previouspose >= 0 && ent->previouspose < hdr->numposes) ? ent->previouspose : posenum;
	*outPose1 = prev;
	*outPose2 = posenum;
	*outBlend = ComputePoseBlendRO (ent, numposes, interval);
}

static void ResolveAliasOriginAnglesRO (const entity_t *ent, vec3_t outOrigin, vec3_t outAngles)
{
	if ((ent->lerpflags & LERP_RESETMOVE) != 0 || !r_lerpmove.value || ent == &cl.viewent ||
	    !(ent->lerpflags & LERP_MOVESTEP))
	{
		VecCopy3 (ent->origin, outOrigin);
		VecCopy3 (ent->angles, outAngles);
		return;
	}

	if (!VecCompare3 (ent->origin, ent->currentorigin) || !VecCompare3 (ent->angles, ent->currentangles))
	{
		VecCopy3 (ent->currentorigin, outOrigin);
		VecCopy3 (ent->currentangles, outAngles);
		return;
	}

	const double dur = (ent->lerpflags & LERP_FINISH) ? (ent->lerpfinish - ent->movelerpstart) : 0.1;
	const float  rawBlend = (dur > 1e-6) ? (float)((cl.time - ent->movelerpstart) / dur) : 1.0f;
	const float  blend = CLAMP (0.0f, rawBlend, 1.0f);

	for (int i = 0; i < 3; i++)
	{
		outOrigin[i] = ent->previousorigin[i] + (ent->currentorigin[i] - ent->previousorigin[i]) * blend;
		float delta = ent->currentangles[i] - ent->previousangles[i];
		if (delta > 180.0f)
			delta -= 360.0f;
		else if (delta < -180.0f)
			delta += 360.0f;
		outAngles[i] = ent->previousangles[i] + delta * blend;
	}
}

static void BuildAliasEntityMatrixRO (const entity_t *ent, const aliashdr_t *hdr, QrTransform *outTransform)
{
	vec3_t entOrg, entAng;
	float  modelMat[16], transMat[16], scaleMat[16];

	ResolveAliasOriginAnglesRO (ent, entOrg, entAng);
	IdentityMatrix (modelMat);
	R_RotateForEntity (modelMat, entOrg, entAng);

	TranslationMatrix (transMat, hdr->scale_origin[0], hdr->scale_origin[1], hdr->scale_origin[2]);
	MatrixMultiply (modelMat, transMat);

	ScaleMatrix (scaleMat, hdr->scale[0], hdr->scale[1], hdr->scale[2]);
	MatrixMultiply (modelMat, scaleMat);

	*outTransform = RT_GetModelTransform (modelMat);
}

static void TransformLocalPoint (const QrTransform *mat, const float localPt[3], float outWorld[3])
{
	for (int r = 0; r < 3; r++)
	{
		outWorld[r] = mat->matrix[r][0] * localPt[0] +
		              mat->matrix[r][1] * localPt[1] +
		              mat->matrix[r][2] * localPt[2] +
		              mat->matrix[r][3];
	}
}

static int EvalStandardNailWorldFrameRO (const pinned_monster_nail_t *nail, const entity_t *ent,
                                         const aliashdr_t *hdr, float outPos[3], float outDir[3],
                                         float outNormal[3], float outTangent[3])
{
	const uint32_t triIdx[3] = {nail->i0, nail->i1, nail->i2};
	float          triWorld[3][3];
	int            pose1 = 0, pose2 = 0;
	float          blend = 0.0f;

	ResolveAliasPoseRO (ent, hdr, &pose1, &pose2, &blend);

	QrTransform entityTransform;
	BuildAliasEntityMatrixRO (ent, hdr, &entityTransform);

	const QrVertex *p1Verts = &ent->model->rtvertices[(size_t)pose1 * (size_t)hdr->numverts_vbo];
	const QrVertex *p2Verts = &ent->model->rtvertices[(size_t)pose2 * (size_t)hdr->numverts_vbo];

	for (int v = 0; v < 3; v++)
	{
		const uint32_t vi = triIdx[v];
		if (vi >= (uint32_t)hdr->numverts_vbo)
			return 0;

		float localPt[3];
		for (int k = 0; k < 3; k++)
			localPt[k] = p1Verts[vi].position[k] + (p2Verts[vi].position[k] - p1Verts[vi].position[k]) * blend;
		TransformLocalPoint (&entityTransform, localPt, triWorld[v]);
	}

	PinnedNail_EvalTriangleFrame (triWorld[0], triWorld[1], triWorld[2], nail->bary, nail->localDir,
	                              nail->decalRot90, outPos, outDir, outNormal, outTangent);
	return 1;
}

static int EvalRagdollNailFrame (const pinned_monster_nail_t *nail, const QrVertex *verts, uint32_t numVerts,
                                 const QrTransform *ragTransform, float outPos[3], float outDir[3],
                                 float outNormal[3], float outTangent[3])
{
	pinned_ragdoll_ref_t ref = {
		.i0 = nail->i0,
		.i1 = nail->i1,
		.i2 = nail->i2,
		.bary = {nail->bary[0], nail->bary[1], nail->bary[2]},
		.localDir = {nail->localDir[0], nail->localDir[1], nail->localDir[2]},
	};
	return PinnedNail_EvalRagdollFrame (&ref, numVerts, verts, ragTransform, nail->decalRot90, outPos, outDir,
	                                    outNormal, outTangent);
}

static int EvalMonsterRagdollNailFrameRO (const pinned_monster_nail_t *nail, const entity_t *ent,
                                          const aliashdr_t *hdr, const QrVertex *ragVerts,
                                          const QrTransform *ragTransform, float outPos[3],
                                          float outDir[3], float outNormal[3], float outTangent[3])
{
	(void)hdr;
	if (QR_Ragdoll_GetSeverGen (nail->entnum, ent->model) != nail->severGen)
		return 0;
	if (nail->severedSurf >= 0)
	{
		const QrVertex *sVerts = NULL;
		uint32_t        sNumVerts = 0u;
		if (!QR_Ragdoll_GetSeveredSurface (nail->entnum, ent->model, (uint32_t)nail->severedSurf, &sVerts, &sNumVerts,
		                                   NULL, NULL) ||
		    sVerts == NULL || sNumVerts == 0u)
			return 0;
		return EvalRagdollNailFrame (nail, sVerts, sNumVerts, ragTransform, outPos, outDir, outNormal, outTangent);
	}
	return EvalRagdollNailFrame (nail, ragVerts, (uint32_t)hdr->numverts_vbo, ragTransform, outPos, outDir, outNormal,
	                             outTangent);
}

static int EvalMonsterNailFrameRO (const pinned_monster_nail_t *nail, float outPos[3], float outDir[3],
                                   float outNormal[3], float outTangent[3])
{
	if (nail->entnum <= 0 || nail->entnum >= cl.num_entities || cl.entities == NULL)
		return 0;

	const entity_t *ent = &cl.entities[nail->entnum];
	if (ent->model != nail->model || ent->model == NULL || ent->model->type != mod_alias ||
	    ent->model->extradata == NULL || ent->model->rtvertices == NULL || ent->msgtime != cl.mtime[0])
		return 0;

	const aliashdr_t *hdr = (const aliashdr_t *)ent->model->extradata;
	if (hdr->numverts_vbo <= 0 || hdr->numposes <= 0)
		return 0;

	const QrVertex *ragVerts = NULL;
	QrTransform     ragTransform;
	if (QR_Ragdoll_GetRenderState (nail->entnum, ent->model, &ragVerts, &ragTransform, NULL))
	{
		return EvalMonsterRagdollNailFrameRO (nail, ent, hdr, ragVerts, &ragTransform, outPos, outDir, outNormal,
		                                      outTangent);
	}

	if (nail->severedSurf >= 0)
		return 0;
	return EvalStandardNailWorldFrameRO (nail, ent, hdr, outPos, outDir, outNormal, outTangent);
}

static int EvalMonsterNailWorldPoseRO (const pinned_monster_nail_t *nail, float outPos[3], float outDir[3])
{
	return EvalMonsterNailFrameRO (nail, outPos, outDir, NULL, NULL);
}

static void BrushEntityToWorldPose (const entity_t *ent, const pinned_wall_nail_t *nail,
                                    float outPos[3], float outDir[3])
{
	vec3_t brushAng;

	VecCopy3 (ent->angles, brushAng);
	brushAng[0] = -brushAng[0];
	PinnedNail_BrushLocalToWorld (ent->origin, brushAng, nail->localPos, nail->localDir, outPos, outDir);
}

static int IsGibReplacementModel (const qmodel_t *m)
{
	if (m == NULL)
		return 0;
	if ((m->flags & (EF_GIB | EF_ZOMGIB)) != 0)
		return 1;
	return (!strncmp (m->name, "progs/h_", 8) || !strncmp (m->name, "progs/gib", 9)) ? 1 : 0;
}

static void UpdateWallNailSlot (pinned_wall_nail_t *nail)
{
	if (!nail->active)
		return;

	const float age = (float)(cl.time - nail->spawnTime);
	if (age < 0.0f || age >= 25.5f)
	{
		nail->active = false;
		return;
	}

	if (nail->brushEntNum <= 0)
		return;

	if (nail->brushEntNum >= cl.num_entities || cl.entities == NULL)
	{
		nail->active = false;
		return;
	}

	const entity_t *ent = &cl.entities[nail->brushEntNum];
	if (ent->msgtime != cl.mtime[0])
		return;

	if (ent->model == NULL)
	{
		R_GpuParticles_EjectPinnedNail (nail->lastWorldPos, nail->lastWorldPos, nail->superSpike);
		nail->active = false;
		return;
	}
	if (ent->model != nail->brushModel)
	{
		nail->active = false;
		return;
	}

	vec3_t unusedDir;
	BrushEntityToWorldPose (ent, nail, nail->lastWorldPos, unusedDir);
}

static int ShouldEjectRagdollNail (const pinned_monster_nail_t *nail, const qmodel_t *mod)
{
	if (QR_Ragdoll_IsCorpseHidden (nail->entnum, mod))
		return 1;

	const QrVertex *ragVerts = NULL;
	if (QR_Ragdoll_GetRenderState (nail->entnum, mod, &ragVerts, NULL, NULL))
	{
		if (QR_Ragdoll_GetSeverGen (nail->entnum, mod) != nail->severGen)
			return 1;
		if (nail->severedSurf < 0 && ragVerts == NULL)
			return 1;
		if (nail->severedSurf >= 0 &&
		    !QR_Ragdoll_GetSeveredSurface (nail->entnum, mod, (uint32_t)nail->severedSurf, NULL, NULL, NULL, NULL))
			return 1;
		return 0;
	}
	return (nail->severedSurf >= 0) ? 1 : 0;
}

static void UpdateMonsterNailSlot (pinned_monster_nail_t *nail)
{
	if (!nail->active)
		return;

	const float age = (float)(cl.time - nail->spawnTime);
	if (age < 0.0f || age >= 46.5f || nail->entnum <= 0 || nail->entnum >= cl.num_entities || cl.entities == NULL)
	{
		nail->active = false;
		return;
	}

	const entity_t *ent = &cl.entities[nail->entnum];
	if (ent->model == NULL || ent->msgtime != cl.mtime[0])
	{
		nail->active = false;
		return;
	}

	if (ent->model != nail->model)
	{
		if (IsGibReplacementModel (ent->model))
			R_GpuParticles_EjectPinnedNail (nail->lastWorldPos, ent->origin, nail->superSpike);
		nail->active = false;
		return;
	}
	if (ShouldEjectRagdollNail (nail, ent->model))
	{
		R_GpuParticles_EjectPinnedNail (nail->lastWorldPos, nail->lastWorldPos, nail->superSpike);
		nail->active = false;
		return;
	}

	vec3_t curPos, curDir;
	if (EvalMonsterNailWorldPoseRO (nail, curPos, curDir))
	{
		if (VecDistSq3 (curPos, nail->lastWorldPos) > 22.0f * 22.0f)
		{
			R_GpuParticles_EjectPinnedNail (nail->lastWorldPos, nail->lastWorldPos, nail->superSpike);
			nail->active = false;
			return;
		}
		VecCopy3 (curPos, nail->lastWorldPos);
	}
}

void R_PinnedNails_UpdateClient (void)
{
	if (cl.time <= 0.0 || cl.worldmodel == NULL)
		return;

	for (uint32_t i = 0u; i < MAX_WALL_PINNED_NAILS; i++)
		UpdateWallNailSlot (&s_wallNails[i]);

	for (uint32_t i = 0u; i < MAX_MONSTER_PINNED_NAILS; i++)
		UpdateMonsterNailSlot (&s_monsterNails[i]);
}

static int HasNearbyWallNail (const float hitPos[3])
{
	const float minSq = 1.8f * 1.8f;

	for (uint32_t i = 0u; i < MAX_WALL_PINNED_NAILS; i++)
	{
		if (s_wallNails[i].active && VecDistSq3 (s_wallNails[i].lastWorldPos, hitPos) < minSq)
			return 1;
	}
	return 0;
}

static int IsWorldSkyBehind (const float pos[3], const float normal[3])
{
	vec3_t behind;

	if (cl.worldmodel == NULL || cl.worldmodel->hulls[0].clipnodes == NULL)
		return 1;

	VecMA3 (pos, -2.0f, normal, behind);
	return SV_HullPointContents (&cl.worldmodel->hulls[0], cl.worldmodel->hulls[0].firstclipnode, behind) == CONTENTS_SKY;
}

static int ResolveWallHitTarget (const pinned_wall_impact_t *impact, const float inDir[3],
                                 float outPos[3], float outNormal[3], int *outBrushEntNum)
{
	static const float kUp[3] = {0.0f, 0.0f, 1.0f};
	vec3_t             traceStart, traceEnd, hitPos, rawNorm;
	int                entNum = 0;

	VecMA3 (impact->org, -18.0f, inDir, traceStart);
	VecMA3 (impact->org, 18.0f, inDir, traceEnd);
	if (CL_TraceLine (traceStart, traceEnd, hitPos, rawNorm, &entNum) < 1.0f &&
	    VecNormalize3 (rawNorm, outNormal, kUp) > 0.1f)
	{
		VecCopy3 (hitPos, outPos);
		*outBrushEntNum = entNum;
		return (entNum != 0 || !IsWorldSkyBehind (outPos, outNormal)) ? 1 : 0;
	}

	if (impact->fallbackHit && impact->fallbackPos != NULL && impact->fallbackNormal != NULL &&
	    VecNormalize3 (impact->fallbackNormal, outNormal, kUp) > 0.1f)
	{
		VecCopy3 (impact->fallbackPos, outPos);
		*outBrushEntNum = 0;
		return !IsWorldSkyBehind (outPos, outNormal);
	}

	return 0;
}

static int ResolveWallImpactInDir (const pinned_wall_impact_t *impact, float outDir[3])
{
	static const float kFallbackIn[3] = {1.0f, 0.0f, 0.0f};
	vec3_t             toOrg;

	if (impact->inDirHint != NULL && VecNormalize3 (impact->inDirHint, outDir, kFallbackIn) > 0.1f)
		return 1;

	VectorSubtract (impact->org, r_origin, toOrg);
	return VecNormalize3 (toOrg, outDir, kFallbackIn) > 0.1f;
}

static void AttachWallNailAnchor (pinned_wall_nail_t *slot, int brushEntNum, const float hitPos[3],
                                  const float penDir[3])
{
	if (brushEntNum <= 0 || brushEntNum >= cl.num_entities || cl.entities == NULL)
	{
		slot->brushEntNum = 0;
		VecCopy3 (hitPos, slot->localPos);
		VecCopy3 (penDir, slot->localDir);
		return;
	}

	const entity_t *bEnt = &cl.entities[brushEntNum];
	if (bEnt->model == NULL || bEnt->model->type != mod_brush)
	{
		slot->brushEntNum = 0;
		VecCopy3 (hitPos, slot->localPos);
		VecCopy3 (penDir, slot->localDir);
		return;
	}

	vec3_t brushAng;
	VecCopy3 (bEnt->angles, brushAng);
	brushAng[0] = -brushAng[0];
	slot->brushEntNum = brushEntNum;
	slot->brushModel = bEnt->model;
	PinnedNail_WorldToBrushLocal (bEnt->origin, brushAng, hitPos, penDir, slot->localPos, slot->localDir);
}

int R_PinnedNails_TryStickWall (const pinned_wall_impact_t *impact)
{
	vec3_t inDir, hitPos, hitNormal, penDir, blended;
	int    brushEntNum = 0;

	if (impact == NULL || impact->org == NULL || !R_GpuParticles_Enabled ())
		return 0;
	if (cl.worldmodel == NULL || cl.time <= 0.0 || !EnsureSpikeModelCached (impact->superSpike))
		return 0;
	if (!ResolveWallImpactInDir (impact, inDir))
		return 0;
	if (!ResolveWallHitTarget (impact, inDir, hitPos, hitNormal, &brushEntNum))
		return 0;
	if (-VecDot3 (inDir, hitNormal) < 0.34f || HasNearbyWallNail (hitPos))
		return 0;

	for (int k = 0; k < 3; k++)
		blended[k] = inDir[k] * 0.85f - hitNormal[k] * 0.15f;
	VecNormalize3 (blended, penDir, inDir);

	const uint32_t rnd = NextPinnedRand ();
	const float    roll = ((float)(rnd & 1023u) / 1024.0f) * kPinnedTwoPi;
	const float    embed = 0.40f + 0.12f * ((float)((rnd >> 10u) & 255u) / 255.0f);

	pinned_wall_nail_t *slot = &s_wallNails[s_wallCursor];
	*slot = (pinned_wall_nail_t){0};

	AttachWallNailAnchor (slot, brushEntNum, hitPos, penDir);

	VecCopy3 (hitPos, slot->lastWorldPos);
	slot->rollRadians = roll;
	slot->embedFrac = embed;
	slot->spawnTime = cl.time;
	slot->spawnSerial = NextPinnedSerial ();
	slot->superSpike = impact->superSpike ? 1 : 0;
	slot->active = true;

	s_wallCursor = (s_wallCursor + 1u) % MAX_WALL_PINNED_NAILS;
	return 1;
}

static int IsExcludedPinModelName (const char *name)
{
	static const char *const kExcludedPrefixes[] = {
		"progs/spike", "progs/s_spike", "progs/laser", "progs/bolt",  "progs/beam",
		"progs/flame", "progs/torch",   "progs/braz",  "progs/candle", "progs/lavaball",
		"progs/gib",   "progs/h_",      "progs/v_",    "progs/s_",
	};

	for (size_t i = 0; i < sizeof (kExcludedPrefixes) / sizeof (kExcludedPrefixes[0]); i++)
	{
		const size_t len = strlen (kExcludedPrefixes[i]);
		if (!strncmp (name, kExcludedPrefixes[i], len))
			return 1;
	}
	return 0;
}

static int IsPinTargetAliasEntity (const entity_t *ent)
{
	if (ent == NULL || ent->model == NULL || ent->model->type != mod_alias || ent->model->needload ||
	    ent->msgtime != cl.mtime[0] || ent->model->rtvertices == NULL || ent->model->rtindices == NULL)
		return 0;

	const int mergedFlags = (ent->effects >> 24) | ent->model->flags;
	if ((ent->effects & (EF_BRIGHTFIELD | EF_ROCKET | EF_GRENADE | EF_GIB | EF_ZOMGIB)) != 0 ||
	    (mergedFlags & (EF_ROTATE | EF_ROCKET | EF_GRENADE | EF_GIB | EF_ZOMGIB | EF_TRACER |
	                    EF_TRACER2 | EF_TRACER3 | MOD_EMITREPLACE)) != 0)
		return 0;

	return !IsExcludedPinModelName (ent->model->name);
}

static float SegmentPointDistSq (const float pt[3], const float segA[3], const float segB[3])
{
	vec3_t ab, ap, closest;
	VectorSubtract (segB, segA, ab);
	VectorSubtract (pt, segA, ap);
	const float abLenSq = VecDot3 (ab, ab);
	float       t = (abLenSq > 1e-6f) ? (VecDot3 (ap, ab) / abLenSq) : 0.0f;
	t = CLAMP (0.0f, t, 1.0f);
	VecMA3 (segA, t, ab, closest);
	return VecDistSq3 (pt, closest);
}

static int EnsureMonsterVertScratch (uint32_t vertCount)
{
	if (vertCount <= s_monsterWorldVertsCap)
		return 1;

	uint32_t newCap = (s_monsterWorldVertsCap > 0u) ? s_monsterWorldVertsCap : 512u;
	while (newCap < vertCount)
		newCap *= 2u;

	float *grown = (float *)Mem_Realloc (s_monsterWorldVerts, (size_t)newCap * 3u * sizeof (float));
	if (grown == NULL)
		return 0;

	s_monsterWorldVerts = grown;
	s_monsterWorldVertsCap = newCap;
	return 1;
}

static int BuildMonsterWorldVerts (const entity_t *ent, const aliashdr_t *hdr)
{
	if (hdr->numverts_vbo <= 0 || !EnsureMonsterVertScratch ((uint32_t)hdr->numverts_vbo))
		return 0;

	const QrVertex *ragVerts = NULL;
	QrTransform     ragTransform;
	const int       entnum = (cl.entities != NULL && ent >= cl.entities && ent < cl.entities + cl.max_edicts)
	                             ? (int)(ent - cl.entities)
	                             : -1;
	if (entnum > 0 && QR_Ragdoll_GetRenderState (entnum, ent->model, &ragVerts, &ragTransform, NULL))
	{
		if (ragVerts == NULL)
			return 0;
		for (int v = 0; v < hdr->numverts_vbo; v++)
			TransformLocalPoint (&ragTransform, ragVerts[v].position, &s_monsterWorldVerts[(size_t)v * 3u]);
		return 1;
	}

	int   pose1 = 0, pose2 = 0;
	float blend = 0.0f;
	ResolveAliasPoseRO (ent, hdr, &pose1, &pose2, &blend);

	QrTransform entityTransform;
	BuildAliasEntityMatrixRO (ent, hdr, &entityTransform);

	const QrVertex *p1Verts = &ent->model->rtvertices[(size_t)pose1 * (size_t)hdr->numverts_vbo];
	const QrVertex *p2Verts = &ent->model->rtvertices[(size_t)pose2 * (size_t)hdr->numverts_vbo];

	for (int v = 0; v < hdr->numverts_vbo; v++)
	{
		float localPt[3];
		for (int k = 0; k < 3; k++)
			localPt[k] = p1Verts[v].position[k] + (p2Verts[v].position[k] - p1Verts[v].position[k]) * blend;
		TransformLocalPoint (&entityTransform, localPt, &s_monsterWorldVerts[(size_t)v * 3u]);
	}
	return 1;
}

static int TraceAliasSurfaces (const entity_t *ent, const aliashdr_t *hdr, const pinned_ray_query_t *query,
                               pinned_tri_hit_t *outBestHit)
{
	if (!BuildMonsterWorldVerts (ent, hdr))
		return 0;

	int found = 0;
	if (hdr->poseverttype == PV_QUAKE1)
		return PinnedNail_TraceTriangles (s_monsterWorldVerts, (uint32_t)hdr->numverts_vbo,
		                                  ent->model->rtindices, (uint32_t)hdr->numindexes, query, outBestHit);

	for (const aliashdr_t *surf = hdr; surf != NULL; surf = surf->nextsurface)
	{
		if (surf->numverts <= 0 || surf->numindices < 3)
			continue;

		const uint32_t vBase = (uint32_t)surf->firstvertex_vbo;
		const uint32_t vCount = (uint32_t)surf->numverts;
		if (vBase + vCount > (uint32_t)hdr->numverts_vbo)
			continue;

		pinned_tri_hit_t surfHit;
		if (!PinnedNail_TraceTriangles (s_monsterWorldVerts + (size_t)vBase * 3u, vCount,
		                                ent->model->rtindices + surf->firstindex, (uint32_t)surf->numindices,
		                                query, &surfHit))
			continue;

		surfHit.i0 += vBase;
		surfHit.i1 += vBase;
		surfHit.i2 += vBase;
		if (!found || (surfHit.directHit > outBestHit->directHit) ||
		    (surfHit.directHit == outBestHit->directHit && surfHit.distance < outBestHit->distance))
		{
			*outBestHit = surfHit;
			found = 1;
		}
	}
	return found;
}

static int IsPointBlankNailgunWindow (int color, int count, int *outSuperSpike)
{
	const uint32_t activeWep = (uint32_t)cl.stats[STAT_ACTIVEWEAPON];
	if ((activeWep & (IT_NAILGUN | IT_SUPER_NAILGUN)) == 0u || color != 73)
		return 0;
	if (count < 6 || count > 40 || (cl.time - s_lastPointBlankTime) < 0.075)
		return 0;
	if (cl.entities == NULL || cl.viewentity <= 0 || cl.viewentity >= cl.num_entities)
		return 0;

	const qboolean muzzle = (cl.entities[cl.viewentity].effects & EF_MUZZLEFLASH) != 0;
	if (cl.viewent.frame == 0 && !muzzle)
		return 0;

	*outSuperSpike = (activeWep & IT_SUPER_NAILGUN) ? 1 : 0;
	return 1;
}

static int ResolveMonsterSpikeRay (const float org[3], int color, int count, float outDir[3], int *outSuperSpike)
{
	static const float kFallback[3] = {1.0f, 0.0f, 0.0f};

	if (R_GpuParticles_ConsumeTrackedSpike (org, -1, 0.0f, outDir, outSuperSpike))
		return 1;

	if (!IsPointBlankNailgunWindow (color, count, outSuperSpike))
		return 0;

	const float viewDistSq = VecDistSq3 (r_refdef.vieworg, org);
	const float selfDistSq = VecDistSq3 (cl.entities[cl.viewentity].origin, org);
	if (viewDistSq > (165.0f * 165.0f) || selfDistSq <= (20.0f * 20.0f))
		return 0;

	vec3_t toHit, viewFwd, rgt, upVec;
	VectorSubtract (org, r_refdef.vieworg, toHit);
	if (VecNormalize3 (toHit, outDir, kFallback) <= 0.1f)
		return 0;

	AngleVectors (r_refdef.viewangles, viewFwd, rgt, upVec);
	if (VecDot3 (outDir, viewFwd) <= 0.5f)
		return 0;

	s_lastPointBlankTime = cl.time;
	return 1;
}

static uint32_t AllocateMonsterNailSlot (int entnum)
{
	int      activeCount = 0;
	int      oldestSlot = -1;
	double   oldestSpawn = 1e30;

	for (uint32_t i = 0u; i < MAX_MONSTER_PINNED_NAILS; i++)
	{
		if (s_monsterNails[i].active && s_monsterNails[i].entnum == entnum)
		{
			activeCount++;
			if (s_monsterNails[i].spawnTime < oldestSpawn)
			{
				oldestSpawn = s_monsterNails[i].spawnTime;
				oldestSlot = (int)i;
			}
		}
	}

	if (activeCount >= MAX_NAILS_PER_MONSTER && oldestSlot >= 0)
		return (uint32_t)oldestSlot;

	const uint32_t slot = s_monsterCursor;
	s_monsterCursor = (s_monsterCursor + 1u) % MAX_MONSTER_PINNED_NAILS;
	return slot;
}

typedef struct
{
	int              entnum;
	const aliashdr_t *hdr;
	pinned_tri_hit_t hit;
} monster_best_hit_t;

static void FindBestMonsterTarget (const pinned_ray_query_t *query, monster_best_hit_t *outBest)
{
	vec3_t segA, segB;
	VecMA3 (query->impactOrg, -query->rayHalfSpan, query->rayDir, segA);
	VecMA3 (query->impactOrg, query->rayHalfSpan, query->rayDir, segB);

	for (int entnum = 1; entnum < cl.num_entities; entnum++)
	{
		if (entnum == cl.viewentity && !CVAR_TO_BOOL (chase_active))
			continue;

		const entity_t *ent = &cl.entities[entnum];
		if (!IsPinTargetAliasEntity (ent) || ent->model->extradata == NULL)
			continue;

		const aliashdr_t *hdr = (const aliashdr_t *)ent->model->extradata;
		float             rad = (hdr->boundingradius > 0.0f) ? (hdr->boundingradius + 40.0f) : 96.0f;
		vec3_t            entOrg, entAng;
		QrTransform       ragTransform;
		if (QR_Ragdoll_GetRenderState (entnum, ent->model, NULL, &ragTransform, NULL))
		{
			entOrg[0] = ragTransform.matrix[0][3];
			entOrg[1] = ragTransform.matrix[1][3];
			entOrg[2] = ragTransform.matrix[2][3];
			rad += 48.0f;
		}
		else
		{
			ResolveAliasOriginAnglesRO (ent, entOrg, entAng);
		}
		if (SegmentPointDistSq (entOrg, segA, segB) > (rad * rad))
			continue;

		pinned_tri_hit_t candHit;
		if (!TraceAliasSurfaces (ent, hdr, query, &candHit))
			continue;

		if (outBest->entnum <= 0 || candHit.directHit > outBest->hit.directHit ||
		    (candHit.directHit == outBest->hit.directHit && candHit.distance < outBest->hit.distance))
		{
			outBest->entnum = entnum;
			outBest->hdr = hdr;
			outBest->hit = candHit;
		}
	}
}

static int BuildSeveredSurfaceWorldVerts (int entnum, const qmodel_t *mod, uint32_t surfIdx, uint32_t *outNumVerts,
                                          const uint32_t **outIndices, uint32_t *outNumIndices)
{
	const QrVertex *dummyVerts = NULL;
	QrTransform     ragTransform;
	if (!QR_Ragdoll_GetRenderState (entnum, mod, &dummyVerts, &ragTransform, NULL))
		return 0;

	const QrVertex *sVerts = NULL;
	const uint32_t *sIndices = NULL;
	uint32_t        sNumVerts = 0u, sNumIndices = 0u;
	if (!QR_Ragdoll_GetSeveredSurface (entnum, mod, surfIdx, &sVerts, &sNumVerts, &sIndices, &sNumIndices) ||
	    sVerts == NULL || sIndices == NULL || sNumVerts < 3u || sNumIndices < 3u)
		return 0;
	if (!EnsureMonsterVertScratch (sNumVerts))
		return 0;

	for (uint32_t v = 0u; v < sNumVerts; v++)
		TransformLocalPoint (&ragTransform, sVerts[v].position, &s_monsterWorldVerts[(size_t)v * 3u]);

	if (outNumVerts != NULL)
		*outNumVerts = sNumVerts;
	if (outIndices != NULL)
		*outIndices = sIndices;
	if (outNumIndices != NULL)
		*outNumIndices = sNumIndices;
	return 1;
}

static int TraceSeveredRagdollSurfaces (int entnum, const qmodel_t *mod, const pinned_ray_query_t *query,
                                        pinned_tri_hit_t *outBestHit, int *outBestSurf)
{
	const uint32_t surfCount = QR_Ragdoll_GetSeveredSurfaceCount (entnum, mod);
	int            found = 0;

	for (uint32_t s = 0u; s < surfCount; s++)
	{
		uint32_t        sNumVerts = 0u, sNumIndices = 0u;
		const uint32_t *sIndices = NULL;
		if (!BuildSeveredSurfaceWorldVerts (entnum, mod, s, &sNumVerts, &sIndices, &sNumIndices))
			continue;

		pinned_tri_hit_t candHit;
		if (!PinnedNail_TraceTriangles (s_monsterWorldVerts, sNumVerts, sIndices, sNumIndices, query, &candHit))
			continue;

		if (!found || (candHit.directHit > outBestHit->directHit) ||
		    (candHit.directHit == outBestHit->directHit && candHit.distance < outBestHit->distance))
		{
			*outBestHit = candHit;
			*outBestSurf = (int)s;
			found = 1;
		}
	}
	return found;
}

static void CommitMonsterNailSlot (int entnum, const qmodel_t *mod, const pinned_tri_hit_t *hit, const float inDir[3],
                                   int superSpike, uint32_t severGen, int severedSurf)
{
	const float *v0 = &s_monsterWorldVerts[(size_t)hit->i0 * 3u];
	const float *v1 = &s_monsterWorldVerts[(size_t)hit->i1 * 3u];
	const float *v2 = &s_monsterWorldVerts[(size_t)hit->i2 * 3u];

	const uint32_t         slotIdx = AllocateMonsterNailSlot (entnum);
	pinned_monster_nail_t *slot = &s_monsterNails[slotIdx];
	const uint32_t         rnd = NextPinnedRand ();
	const float            decalFrac = (float)((rnd >> 18u) & 255u) / 255.0f;

	*slot = (pinned_monster_nail_t){0};
	slot->entnum = entnum;
	slot->model = mod;
	slot->i0 = hit->i0;
	slot->i1 = hit->i1;
	slot->i2 = hit->i2;
	slot->severGen = severGen;
	slot->severedSurf = severedSurf;
	VecCopy3 (hit->bary, slot->bary);
	PinnedNail_EncodeTriangleHit (v0, v1, v2, inDir, slot->localDir);
	VecCopy3 (hit->hitPos, slot->lastWorldPos);
	slot->rollRadians = ((float)(rnd & 1023u) / 1024.0f) * kPinnedTwoPi;
	slot->embedFrac = 0.45f + 0.13f * ((float)((rnd >> 10u) & 255u) / 255.0f);
	slot->decalSizeUnits = (superSpike ? 6.2f : 5.0f) + (superSpike ? 1.4f : 1.2f) * decalFrac;
	slot->decalRot90 = (rnd >> 26u) & 3u;
	slot->spawnTime = cl.time;
	slot->spawnSerial = NextPinnedSerial ();
	slot->superSpike = superSpike ? 1 : 0;
	slot->active = true;
}

void R_PinnedNails_SuppressNextMonsterImpact (const float org[3], int superSpike)
{
	if (!R_GpuParticles_Enabled () || org == NULL)
		return;

	(void)R_GpuParticles_ConsumeTrackedSpike (org, superSpike ? 1 : 0, 48.0f, NULL, NULL);
	s_lastPointBlankTime = cl.time;
}

static void BuildTangentFromNormal (const float normal[3], uint32_t rot90, float outTangent[3])
{
	static const float kFallbackU[3] = {1.0f, 0.0f, 0.0f};
	vec3_t             ref = {0.0f, 0.0f, 1.0f};
	vec3_t             u, v;

	if (fabsf (normal[2]) >= 0.90f)
	{
		ref[0] = 1.0f;
		ref[2] = 0.0f;
	}

	CrossProduct (ref, normal, u);
	VecNormalize3 (u, u, kFallbackU);
	CrossProduct (normal, u, v);

	const uint32_t q = rot90 & 3u;
	const float    signU = (q == 0u || q == 3u) ? 1.0f : -1.0f;
	const float   *axis = (q & 1u) ? v : u;
	for (int r = 0; r < 3; r++)
		outTangent[r] = axis[r] * signU;
}

static uint32_t AcquireWallPinSlot (int entnum, const float anchorPos[3])
{
	for (uint32_t i = 0u; i < MAX_MONSTER_PINNED_NAILS; i++)
	{
		if (s_monsterNails[i].active && s_monsterNails[i].entnum == entnum &&
		    VecDistSq3 (s_monsterNails[i].lastWorldPos, anchorPos) <= 16.0f * 16.0f)
			s_monsterNails[i].active = false;
	}

	uint32_t slotIdx = MAX_WALL_PIN_NAILS;
	for (uint32_t i = 0u; i < MAX_WALL_PIN_NAILS; i++)
	{
		if (s_wallPinNails[i].active && s_wallPinNails[i].entnum == entnum &&
		    VecDistSq3 (s_wallPinNails[i].decalCenterPos, anchorPos) <= 16.0f * 16.0f)
			return i;
		if (!s_wallPinNails[i].active && slotIdx == MAX_WALL_PIN_NAILS)
			slotIdx = i;
	}
	if (slotIdx < MAX_WALL_PIN_NAILS)
		return slotIdx;

	slotIdx = s_wallPinCursor;
	s_wallPinCursor = (s_wallPinCursor + 1u) % MAX_WALL_PIN_NAILS;
	return slotIdx;
}

void R_PinnedNails_AddPermanentWallPin (int entnum, const float wallPos[3], const float anchorPos[3],
                                        const float wallNormal[3], const float inDir[3], float partRadiusQu)
{
	static const float kFallbackDir[3] = {1.0f, 0.0f, 0.0f};

	(void)wallPos;
	(void)wallNormal;
	if (!R_GpuParticles_Enabled () || cl.worldmodel == NULL || cl.time <= 0.0 || anchorPos == NULL ||
	    inDir == NULL || !EnsureSpikeModelCached (1))
		return;

	vec3_t pinDir;
	if (VecNormalize3 (inDir, pinDir, kFallbackDir) <= 0.1f)
		return;

	const uint32_t     slotIdx = AcquireWallPinSlot (entnum, anchorPos);
	pinned_wall_pin_t *pin = &s_wallPinNails[slotIdx];
	const uint32_t     rnd = NextPinnedRand ();
	const float        decalFrac = (float)((rnd >> 18u) & 255u) / 255.0f;
	const float        entryShift = CLAMP (1.5f, partRadiusQu * 0.65f, 4.5f);

	*pin = (pinned_wall_pin_t){0};
	pin->active = true;
	pin->entnum = entnum;
	pin->spawnSerial = NextPinnedSerial ();
	pin->rollRadians = ((float)(rnd & 1023u) / 1024.0f) * kPinnedTwoPi;
	pin->embedFrac = 0.52f;
	pin->decalSizeUnits = 6.8f + 1.2f * decalFrac;
	pin->decalDepthUnits = CLAMP (6.0f, partRadiusQu * 2.4f + 5.0f, 14.0f);
	pin->decalRot90 = (rnd >> 26u) & 3u;
	VecCopy3 (pinDir, pin->pinDir);
	VecMA3 (anchorPos, -entryShift, pinDir, pin->nailHitPos);
	VecCopy3 (anchorPos, pin->decalCenterPos);
	for (int k = 0; k < 3; k++)
		pin->decalNormal[k] = -pinDir[k];
	BuildTangentFromNormal (pin->decalNormal, pin->decalRot90, pin->decalTangent);
}

static int TraceDirectRagdollNailSurface (int entnum, const entity_t *ent, const QrVertex *ragVerts,
                                          const pinned_ray_query_t *query, pinned_tri_hit_t *outHit, int *outSurf)
{
	const aliashdr_t *hdr = (const aliashdr_t *)ent->model->extradata;

	if (ragVerts != NULL)
		return TraceAliasSurfaces (ent, hdr, query, outHit) && BuildMonsterWorldVerts (ent, hdr);

	if (QR_Ragdoll_IsSevered (entnum, ent->model))
	{
		return TraceSeveredRagdollSurfaces (entnum, ent->model, query, outHit, outSurf) && *outSurf >= 0 &&
		       BuildSeveredSurfaceWorldVerts (entnum, ent->model, (uint32_t)(*outSurf), NULL, NULL, NULL);
	}
	return 0;
}

void R_PinnedNails_PinDirectRagdollImpact (int entnum, const float hitPos[3], const float inDir[3], int superSpike)
{
	static const float kFallbackDir[3] = {1.0f, 0.0f, 0.0f};
	vec3_t             normDir;

	if (!R_GpuParticles_Enabled () || cl.worldmodel == NULL || cl.entities == NULL || cl.time <= 0.0 ||
	    hitPos == NULL || inDir == NULL || entnum <= 0 || entnum >= cl.num_entities)
		return;

	const entity_t *ent = &cl.entities[entnum];
	if (!IsPinTargetAliasEntity (ent) || ent->model->extradata == NULL)
		return;
	if (!EnsureSpikeModelCached (superSpike) || VecNormalize3 (inDir, normDir, kFallbackDir) <= 0.1f)
		return;

	const QrVertex *ragVerts = NULL;
	QrTransform     ragTransform;
	if (!QR_Ragdoll_GetRenderState (entnum, ent->model, &ragVerts, &ragTransform, NULL))
		return;

	pinned_ray_query_t query = {0};
	VecCopy3 (hitPos, query.impactOrg);
	VecCopy3 (normDir, query.rayDir);
	query.rayHalfSpan = 36.0f;
	query.maxSnapDist = 24.0f;

	pinned_tri_hit_t bestHit = {0};
	int              bestSurf = -1;
	if (!TraceDirectRagdollNailSurface (entnum, ent, ragVerts, &query, &bestHit, &bestSurf))
		return;

	const uint32_t severGen = QR_Ragdoll_GetSeverGen (entnum, ent->model);
	CommitMonsterNailSlot (entnum, ent->model, &bestHit, normDir, superSpike, severGen, bestSurf);
}

void R_PinnedNails_TryMonsterImpact (const float org[3], const float dir[3], int color, int count)
{
	vec3_t inDir;
	int    superSpike = 0;

	(void)dir;
	if (!R_GpuParticles_Enabled () || cl.worldmodel == NULL || cl.entities == NULL || cl.time <= 0.0)
		return;

	if (!ResolveMonsterSpikeRay (org, color, count, inDir, &superSpike) ||
	    !EnsureSpikeModelCached (superSpike))
		return;

	pinned_ray_query_t query = {0};
	VecCopy3 (org, query.impactOrg);
	VecCopy3 (inDir, query.rayDir);
	query.rayHalfSpan = 56.0f;
	query.maxSnapDist = 30.0f;

	monster_best_hit_t best = {0};
	FindBestMonsterTarget (&query, &best);
	if (best.entnum <= 0 || !BuildMonsterWorldVerts (&cl.entities[best.entnum], best.hdr))
		return;

	const qmodel_t *mod = cl.entities[best.entnum].model;
	const uint32_t  severGen = QR_Ragdoll_GetSeverGen (best.entnum, mod);
	CommitMonsterNailSlot (best.entnum, mod, &best.hit, inDir, superSpike, severGen, -1);
}

static float ComputeNailLengthScale (double spawnTime, float holdTime, float fadeTime)
{
	const float age = (float)(cl.time - spawnTime);
	if (age < 0.0f || age >= holdTime + fadeTime)
		return 0.0f;

	if (age <= holdTime)
		return 1.0f;

	const float rem = 1.0f - (age - holdTime) / fadeTime;
	const float scale = rem * rem;
	return (scale >= 0.03f) ? scale : 0.0f;
}

static const pinned_spike_cache_t *ResolveSpikeCacheSlot (int superSpike)
{
	const pinned_spike_cache_t *cache = &s_spikeCache[superSpike ? 1 : 0];
	if (!IsSpikeCacheSlotValid (cache) && superSpike)
		cache = &s_spikeCache[0];
	return IsSpikeCacheSlotValid (cache) ? cache : NULL;
}

static gltexture_t *ResolveSpikeMaterialTex (const aliashdr_t *hdr)
{
	if (r_lightmap_cheatsafe)
		return whitetexture;

	gltexture_t *tx = (hdr->numskins > 0) ? hdr->gltextures[0][0] : NULL;
	return (tx != NULL) ? tx : notexture;
}

static void AssignSpikeUploadGeometry (const pinned_spike_cache_t *cache, const gltexture_t *tx,
                                       QrGeometryUploadInfo *info)
{
	const qmodel_t   *model = cache->model;
	const aliashdr_t *hdr = cache->hdr;
	const int         q1Pose = (hdr->poseverttype == PV_QUAKE1);

	info->vertexCount = q1Pose ? (uint32_t)hdr->numverts_vbo : (uint32_t)hdr->numverts;
	info->pVertices = model->rtvertices + (q1Pose ? 0 : hdr->firstvertex_vbo);
	info->indexCount = q1Pose ? (uint32_t)hdr->numindexes : (uint32_t)hdr->numindices;
	info->pIndices = model->rtindices + (q1Pose ? 0 : hdr->firstindex);

	if (tx != NULL)
	{
		info->flags = (RT_UV_TRANSFORM_ACTIVE (tx) ? QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT : 0u) |
		              (tx->rtexactnormals ? QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT : 0u);
		info->texCoordScale[0] = tx->rtuvscale[0];
		info->texCoordScale[1] = tx->rtuvscale[1];
		info->texCoordOffset[0] = tx->rtuvoffset[0];
		info->texCoordOffset[1] = tx->rtuvoffset[1];
		info->geomMaterial.layerMaterials[0] = tx->rtmaterial;
	}
	else
	{
		info->texCoordScale[0] = 1.0f;
		info->texCoordScale[1] = 1.0f;
		info->geomMaterial.layerMaterials[0] = QR_NO_MATERIAL;
	}
}

static void UploadSinglePinnedSpike (int superSpike, const pinned_spike_pose_t *pose, uint32_t spawnSerial,
                                     uint32_t slotId)
{
	const pinned_spike_cache_t *cache = ResolveSpikeCacheSlot (superSpike);
	if (cache == NULL)
		return;

	const gltexture_t *tx = ResolveSpikeMaterialTex (cache->hdr);
	QrTransform        spikeTransform;
	PinnedNail_BuildSpikeTransform (&cache->bounds, pose, &spikeTransform);

	vec3_t samplePos;
	VecMA3 (pose->hitPos, -2.5f, pose->forwardDir, samplePos);
	const int cluster = RT_ResolvePointCluster (samplePos);

	QrGeometryUploadInfo info = {0};
	info.uniqueID = PINNED_NAIL_UNIQUEID_TAG | ((uint64_t)spawnSerial << 16) | (uint64_t)slotId;
	info.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
	info.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
	info.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
	AssignSpikeUploadGeometry (cache, tx, &info);
	info.layerColors[0].data[0] = 1.0f;
	info.layerColors[0].data[1] = 1.0f;
	info.layerColors[0].data[2] = 1.0f;
	info.layerColors[0].data[3] = 1.0f;
	info.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
	info.defaultRoughness = CVAR_TO_FLOAT (rt_model_rough);
	info.defaultMetallicity = CVAR_TO_FLOAT (rt_model_metal);
	info.transform = spikeTransform;
	info.clusterOverride = (cluster > 0) ? (uint32_t)cluster : 0u;

	QrResult r = qrUploadGeometry (vulkan_globals.instance, &info);
	QR_CHECK (r);
}

static void UploadWallNailAt (uint32_t idx)
{
	const pinned_wall_nail_t *nail = &s_wallNails[idx];
	if (!nail->active)
		return;

	const float lenScale = ComputeNailLengthScale (nail->spawnTime, 24.0f, 1.5f);
	if (lenScale <= 0.0f)
		return;

	pinned_spike_pose_t pose = {0};
	pose.rollRadians = nail->rollRadians;
	pose.embedFrac = nail->embedFrac;
	pose.lengthScale = lenScale;

	if (nail->brushEntNum > 0)
	{
		if (nail->brushEntNum >= cl.num_entities || cl.entities == NULL)
			return;
		const entity_t *ent = &cl.entities[nail->brushEntNum];
		if (ent->model != nail->brushModel || ent->model == NULL || ent->msgtime != cl.mtime[0])
			return;
		BrushEntityToWorldPose (ent, nail, pose.hitPos, pose.forwardDir);
	}
	else
	{
		VecCopy3 (nail->localPos, pose.hitPos);
		VecCopy3 (nail->localDir, pose.forwardDir);
	}

	UploadSinglePinnedSpike (nail->superSpike, &pose, nail->spawnSerial, idx);
}

static void UploadDynamicBloodNailDecal (const float centerPos[3], const float worldNormal[3],
                                         const float worldTangent[3], float sizeUnits, float depthUnits, float opacity)
{
	const QrMaterial mat = R_GpuParticles_GetBloodNailDecalMaterial ();
	if (mat == QR_NO_MATERIAL)
		return;

	const float effSize = (sizeUnits > 0.0f) ? sizeUnits : 5.4f;
	const float effDepth = (depthUnits > 0.0f) ? depthUnits : 2.6f;
	const float xyScale = effSize * QR_QUAKE_UNIT_IN_METERS;
	const float zScale = effDepth * QR_QUAKE_UNIT_IN_METERS;
	vec3_t      rv;

	CrossProduct (worldNormal, worldTangent, rv);

	QrDecalUploadInfo upload = {0};
	for (int r = 0; r < 3; r++)
	{
		upload.transform.matrix[r][0] = worldTangent[r] * xyScale;
		upload.transform.matrix[r][1] = rv[r] * xyScale;
		upload.transform.matrix[r][2] = worldNormal[r] * zScale;
		upload.transform.matrix[r][3] = centerPos[r];
	}
	upload.material = mat;
	upload.opacity = opacity;
	upload.emissiveHeat = 0.0f;
	upload.flags = QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT;
	QrResult res = qrUploadDecal (vulkan_globals.instance, &upload);
	QR_CHECK (res);
}

static void UploadMonsterNailAt (uint32_t idx)
{
	const pinned_monster_nail_t *nail = &s_monsterNails[idx];
	if (!nail->active)
		return;

	const float lenScale = ComputeNailLengthScale (nail->spawnTime, 45.0f, 1.5f);
	if (lenScale <= 0.0f)
		return;

	pinned_spike_pose_t pose = {0};
	vec3_t              triNormal, triTangent, center;
	if (!EvalMonsterNailFrameRO (nail, pose.hitPos, pose.forwardDir, triNormal, triTangent))
		return;

	pose.rollRadians = nail->rollRadians;
	pose.embedFrac = nail->embedFrac;
	pose.lengthScale = lenScale;
	UploadSinglePinnedSpike (nail->superSpike, &pose, nail->spawnSerial, MAX_WALL_PINNED_NAILS + idx);
	VecMA3 (pose.hitPos, -0.15f, triNormal, center);
	UploadDynamicBloodNailDecal (center, triNormal, triTangent, nail->decalSizeUnits, 2.6f, lenScale);
}

static void UploadWallPinNailAt (uint32_t idx)
{
	const pinned_wall_pin_t *pin = &s_wallPinNails[idx];
	if (!pin->active)
		return;

	pinned_spike_pose_t pose = {0};
	VecCopy3 (pin->nailHitPos, pose.hitPos);
	VecCopy3 (pin->pinDir, pose.forwardDir);
	pose.rollRadians = pin->rollRadians;
	pose.embedFrac = pin->embedFrac;
	pose.lengthScale = 1.0f;
	UploadSinglePinnedSpike (1, &pose, pin->spawnSerial, MAX_WALL_PINNED_NAILS + MAX_MONSTER_PINNED_NAILS + idx);
	UploadDynamicBloodNailDecal (pin->decalCenterPos, pin->decalNormal, pin->decalTangent, pin->decalSizeUnits,
	                             pin->decalDepthUnits, 1.0f);
}

void R_PinnedNails_Upload (void)
{
	if (!R_GpuParticles_Enabled () || !CVAR_TO_BOOL (r_drawentities) ||
	    vulkan_globals.instance == NULL || cl.time <= 0.0)
		return;

	qrUploadLanePush (vulkan_globals.instance, QR_UPLOAD_LANE_ALIAS);
	for (uint32_t i = 0u; i < MAX_WALL_PINNED_NAILS; i++)
		UploadWallNailAt (i);
	for (uint32_t i = 0u; i < MAX_MONSTER_PINNED_NAILS; i++)
		UploadMonsterNailAt (i);
	for (uint32_t i = 0u; i < MAX_WALL_PIN_NAILS; i++)
		UploadWallPinNailAt (i);
	qrUploadLanePop (vulkan_globals.instance);
}
