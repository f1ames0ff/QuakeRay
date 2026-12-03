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
#include "qr_physics.h"
#include "qr_monster_rules.h"
#include "qr_editor.h"
#include "photocam.h"
#include "observer.h"
#include "sv_gibs.h"
#include "qr_qcvm_guard.h"

#include <float.h>
#include <math.h>
#include <string.h>

cvar_t rt_ragdoll = {"rt_ragdoll", "1", CVAR_ARCHIVE};
cvar_t rt_ragdoll_impulse_scale = {"rt_ragdoll_impulse_scale", "1.0", CVAR_ARCHIVE};
cvar_t rt_ragdoll_max_active = {"rt_ragdoll_max_active", "32", CVAR_ARCHIVE};
cvar_t rt_dismember = {"rt_dismember", "1", CVAR_ARCHIVE};
cvar_t rt_dismember_max_chunks = {"rt_dismember_max_chunks", "96", CVAR_ARCHIVE};

extern cvar_t rt_model_rough;
extern cvar_t rt_model_metal;

static const float kDefaultMeatUvBox[4] = {0.14f, 0.25f, 0.36f, 0.75f};

#define MAX_PENDING_KILLS  64
#define MAX_EXPLOSION_HITS 16

typedef struct
{
	qboolean             valid;
	int                  entnum;
	double               time;
	qr_ragdoll_impulse_t impulse;
} qr_pending_kill_t;

typedef struct
{
	qboolean valid;
	double   time;
	float    pos[3];
	float    radius;
} qr_recent_explosion_t;

typedef struct
{
	const qmodel_t *model;
	double          time;
	float           ent_mat12[12];
	int             pose1;
	int             pose2;
	float           blend;
	int             saw_live_pose;
	int             crushed_hidden;
	int             valid;
} qr_ent_hist_t;

static qboolean              s_host_initialized = false;
static qr_pending_kill_t     s_pending_kills[MAX_PENDING_KILLS];
static qr_recent_explosion_t s_explosions[MAX_EXPLOSION_HITS];
static uint32_t              s_explosion_cursor = 0u;
static qr_ent_hist_t        *s_ent_hist = NULL;
static int                   s_ent_hist_cap = 0;
static gltexture_t          *s_meat_texture = NULL;

static void ReloadPhysicsRulesFromFS (void)
{
	static const char *const kRulePaths[] = {"qray.physics.yaml", "gfx/qray.physics.yaml"};

	QR_MonsterRules_InitDefaults ();
	for (size_t i = 0; i < countof (kRulePaths); i++)
	{
		byte *data = COM_LoadFile (kRulePaths[i], NULL);
		if (data != NULL)
		{
			if (com_filesize > 0)
				QR_MonsterRules_LoadYamlBuffer ((const char *)data, (size_t)com_filesize);
			Mem_Free (data);
		}
	}
}

static qboolean IsSolidPhysicsSurface (const msurface_t *s)
{
	if (s == NULL || s->numedges < 3 || s->plane == NULL)
		return false;
	if ((s->flags & (SURF_DRAWSKY | SURF_DRAWTURB | SURF_NOTEXTURE)) != 0)
		return false;
	if (s->texinfo != NULL && s->texinfo->texture != NULL &&
	    QR_MonsterRules_MatchPattern ("*trigger*", s->texinfo->texture->name))
		return false;
	return true;
}

typedef struct
{
	float    *verts;
	uint32_t  v_count;
	uint32_t  v_cap;
	uint32_t *indices;
	uint32_t  i_count;
	uint32_t  i_cap;
} qr_mesh_builder_t;

static void EnsureMeshBuilderCapacity (qr_mesh_builder_t *mb, uint32_t need_v, uint32_t need_i)
{
	if (need_v > mb->v_cap)
	{
		uint32_t cap = (mb->v_cap > 0u) ? (mb->v_cap * 2u) : 1024u;
		while (cap < need_v)
			cap *= 2u;
		mb->verts = (float *)Mem_Realloc (mb->verts, (size_t)cap * 3u * sizeof (float));
		mb->v_cap = cap;
	}
	if (need_i > mb->i_cap)
	{
		uint32_t cap = (mb->i_cap > 0u) ? (mb->i_cap * 2u) : 2048u;
		while (cap < need_i)
			cap *= 2u;
		mb->indices = (uint32_t *)Mem_Realloc (mb->indices, (size_t)cap * sizeof (uint32_t));
		mb->i_cap = cap;
	}
}

static float VecDistSq (const float a[3], const float b[3])
{
	const float dx = a[0] - b[0];
	const float dy = a[1] - b[1];
	const float dz = a[2] - b[2];
	return dx * dx + dy * dy + dz * dz;
}

static uint32_t DeduplicateLoopVerts (float *pts, uint32_t count)
{
	uint32_t write = 0u;

	for (uint32_t i = 0u; i < count; i++)
	{
		const float *p = pts + (size_t)i * 3u;
		if (write == 0u || VecDistSq (p, pts + (size_t)(write - 1u) * 3u) >= 0.01f)
		{
			float *dst = pts + (size_t)write * 3u;
			dst[0] = p[0];
			dst[1] = p[1];
			dst[2] = p[2];
			write++;
		}
	}
	while (write >= 2u && VecDistSq (pts, pts + (size_t)(write - 1u) * 3u) < 0.01f)
		write--;
	return write;
}

static qboolean IsCollinearTJunction (const float prev[3], const float curr[3], const float next[3])
{
	vec3_t seg, d1, d2, cr;

	VectorSubtract (next, prev, seg);
	const float seg_len2 = DotProduct (seg, seg);
	if (seg_len2 < 0.01f)
		return true;

	VectorSubtract (curr, prev, d1);
	VectorSubtract (next, curr, d2);
	if (DotProduct (d1, d2) <= 0.0f)
		return false;

	CrossProduct (d1, seg, cr);
	return DotProduct (cr, cr) < (0.01f * seg_len2);
}

static void RemoveVertexAt (float *pts, uint32_t *io_count, uint32_t idx)
{
	const uint32_t n = *io_count;
	for (uint32_t k = idx; k + 1u < n; k++)
	{
		float       *dst = pts + (size_t)k * 3u;
		const float *src = pts + (size_t)(k + 1u) * 3u;
		dst[0] = src[0];
		dst[1] = src[1];
		dst[2] = src[2];
	}
	*io_count = n - 1u;
}

static uint32_t StripCollinearLoopVerts (float *pts, uint32_t count)
{
	qboolean removed = true;

	while (removed && count >= 3u)
	{
		removed = false;
		for (uint32_t i = 0u; i < count; i++)
		{
			const uint32_t prev_i = (i + count - 1u) % count;
			const uint32_t next_i = (i + 1u) % count;
			if (IsCollinearTJunction (pts + (size_t)prev_i * 3u,
			                          pts + (size_t)i * 3u,
			                          pts + (size_t)next_i * 3u))
			{
				RemoveVertexAt (pts, &count, i);
				removed = true;
				break;
			}
		}
	}
	return count;
}

static void AppendCleanFaceFan (const msurface_t *s, const float *pts, uint32_t count, qr_mesh_builder_t *mb)
{
	const uint32_t base_v = mb->v_count;
	const uint32_t need_v = base_v + count;
	const uint32_t need_i = mb->i_count + (count - 2u) * 3u;

	EnsureMeshBuilderCapacity (mb, need_v, need_i);
	for (uint32_t e = 0u; e < count; e++)
	{
		const float *src = pts + (size_t)e * 3u;
		float       *dst = mb->verts + ((size_t)base_v + (size_t)e) * 3u;
		dst[0] = src[0];
		dst[1] = src[1];
		dst[2] = src[2];
	}
	mb->v_count = need_v;

	const float  sign = (s->flags & SURF_PLANEBACK) ? -1.0f : 1.0f;
	const vec3_t out_n = {s->plane->normal[0] * sign, s->plane->normal[1] * sign, s->plane->normal[2] * sign};
	const float *p0 = mb->verts + (size_t)base_v * 3u;

	for (uint32_t k = 1u; k + 1u < count; k++)
	{
		const uint32_t ia = base_v + k;
		const uint32_t ib = base_v + k + 1u;
		const float   *pa = mb->verts + (size_t)ia * 3u;
		const float   *pb = mb->verts + (size_t)ib * 3u;
		vec3_t         e1, e2, cr;

		VectorSubtract (pa, p0, e1);
		VectorSubtract (pb, p0, e2);
		CrossProduct (e1, e2, cr);
		if (DotProduct (cr, cr) < 0.25f)
			continue;

		const float orient = DotProduct (cr, out_n);
		uint32_t   *dst_i = mb->indices + mb->i_count;
		dst_i[0] = base_v;
		dst_i[1] = (orient >= 0.0f) ? ia : ib;
		dst_i[2] = (orient >= 0.0f) ? ib : ia;
		mb->i_count += 3u;
	}
}

static void AppendFaceTriangles (const qmodel_t *bmodel, const msurface_t *s, qr_mesh_builder_t *mb)
{
	float    stack_pts[64 * 3];
	float   *heap_pts = NULL;
	float   *pts = stack_pts;
	uint32_t count = (uint32_t)s->numedges;

	if (count > 64u)
	{
		heap_pts = (float *)Mem_Alloc ((size_t)count * 3u * sizeof (float));
		pts = heap_pts;
	}

	for (uint32_t e = 0u; e < count; e++)
	{
		const int    lindex = bmodel->surfedges[s->firstedge + (int)e];
		const float *p = (lindex > 0) ? bmodel->vertexes[bmodel->edges[lindex].v[0]].position
		                              : bmodel->vertexes[bmodel->edges[-lindex].v[1]].position;
		float       *dst = pts + (size_t)e * 3u;
		dst[0] = p[0];
		dst[1] = p[1];
		dst[2] = p[2];
	}

	count = DeduplicateLoopVerts (pts, count);
	count = StripCollinearLoopVerts (pts, count);
	if (count >= 3u)
		AppendCleanFaceFan (s, pts, count, mb);

	if (heap_pts != NULL)
		Mem_Free (heap_pts);
}

static int BuildSubmodelMesh (const qmodel_t *bmodel, float **out_verts, uint32_t *out_num_verts,
                              uint32_t **out_indices, uint32_t *out_num_indices)
{
	qr_mesh_builder_t mb = {0};

	if (bmodel == NULL || bmodel->type != mod_brush || bmodel->surfaces == NULL ||
	    bmodel->surfedges == NULL || bmodel->edges == NULL || bmodel->vertexes == NULL)
		return 0;

	for (int k = 0; k < bmodel->nummodelsurfaces; k++)
	{
		const msurface_t *s = &bmodel->surfaces[bmodel->firstmodelsurface + k];
		if (!IsSolidPhysicsSurface (s))
			continue;
		AppendFaceTriangles (bmodel, s, &mb);
	}

	if (mb.v_count < 3u || mb.i_count < 3u)
	{
		Mem_Free (mb.verts);
		Mem_Free (mb.indices);
		return 0;
	}

	*out_verts = mb.verts;
	*out_num_verts = mb.v_count;
	*out_indices = mb.indices;
	*out_num_indices = mb.i_count;
	return 1;
}

static void EnsureEntHistCapacity (int count)
{
	if (count <= s_ent_hist_cap)
		return;

	const int old_cap = s_ent_hist_cap;
	int       new_cap = (old_cap > 0) ? old_cap : 256;
	while (new_cap < count)
		new_cap *= 2;

	s_ent_hist = (qr_ent_hist_t *)Mem_Realloc (s_ent_hist, (size_t)new_cap * sizeof (qr_ent_hist_t));
	for (int i = old_cap; i < new_cap; i++)
		s_ent_hist[i] = (qr_ent_hist_t){0};
	s_ent_hist_cap = new_cap;
}

static void CopyMat12 (float dst[12], const float src[12])
{
	for (int k = 0; k < 12; k++)
		dst[k] = src[k];
}

static void BuildAliasEntityMat12 (const entity_t *ent, float out_mat12[12])
{
	float model_mat[16];

	IdentityMatrix (model_mat);
	R_RotateForEntity (model_mat, (vec_t *)ent->origin, (vec_t *)ent->angles);

	for (int r = 0; r < 3; r++)
	{
		out_mat12[r * 4 + 0] = model_mat[0 * 4 + r];
		out_mat12[r * 4 + 1] = model_mat[1 * 4 + r];
		out_mat12[r * 4 + 2] = model_mat[2 * 4 + r];
		out_mat12[r * 4 + 3] = model_mat[3 * 4 + r];
	}
}

static float ComputeAliasPoseBlend (const entity_t *ent, double interval, int numposes, int p1, int posenum)
{
	double dur;

	if (p1 == posenum)
		return 0.0f;
	dur = (ent->lerptime > 1e-4) ? ent->lerptime : interval;
	if ((ent->lerpflags & LERP_FINISH) != 0 && numposes == 1)
		dur = ent->lerpfinish - ent->lerpstart;
	return (dur > 1e-6) ? (float)CLAMP (0.0, (cl.time - ent->lerpstart) / dur, 1.0) : 1.0f;
}

static void ResolveEntityAliasPoseRO (const entity_t *ent, const aliashdr_t *hdr, int *out_p1, int *out_p2,
                                      float *out_blend)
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
		posenum += (int)(cl.time / ((ent->lerptime > 1e-4) ? ent->lerptime : interval)) % numposes;
	if (posenum < 0 || posenum >= hdr->numposes)
		posenum = 0;

	int p1 = ent->currentpose;
	if (p1 < 0 || p1 >= hdr->numposes)
		p1 = posenum;

	*out_p1 = p1;
	*out_p2 = posenum;
	*out_blend = ComputeAliasPoseBlend (ent, interval, numposes, p1, posenum);
}

static int FindPendingKillSlot (int entnum, qr_ragdoll_impulse_t *out_impulse)
{
	if (!sv.active)
		return 0;
	for (int i = 0; i < MAX_PENDING_KILLS; i++)
	{
		if (s_pending_kills[i].valid && s_pending_kills[i].entnum == entnum)
		{
			const double age = sv.qcvm.time - s_pending_kills[i].time;
			if (out_impulse != NULL)
				*out_impulse = s_pending_kills[i].impulse;
			s_pending_kills[i].valid = false;
			return (age >= -0.05 && age <= 0.5) ? 1 : 0;
		}
	}
	return 0;
}

static void FillFallbackExplosionImpulse (const float ent_org[3], qr_ragdoll_impulse_t *out_imp)
{
	*out_imp = (qr_ragdoll_impulse_t){0};
	for (int i = 0; i < MAX_EXPLOSION_HITS; i++)
	{
		const qr_recent_explosion_t *ex = &s_explosions[i];
		vec3_t                       d;
		if (!ex->valid || (cl.time - ex->time) > 0.25)
			continue;
		VectorSubtract (ent_org, ex->pos, d);
		const float dist = VectorLength (d);
		if (dist <= ex->radius)
		{
			out_imp->has_impulse = 1;
			out_imp->is_explosion = 1;
			VectorCopy (ex->pos, out_imp->hit_pos_qu);
			out_imp->damage = 100.0f;
			return;
		}
	}
}

static void CheckEntityBossFlagsOnServer (int entnum, const char **out_cls, int *out_bossflag)
{
	*out_cls = NULL;
	*out_bossflag = 0;

	if (!sv.active || sv.qcvm.edicts == NULL || entnum <= 0 || entnum >= sv.qcvm.num_edicts)
		return;

	qcvm_t        *prev_vm = QR_QCVM_PushTarget (qcvm, &sv.qcvm, PR_SwitchQCVM);
	const edict_t *ed = EDICT_NUM (entnum);
	if (ed != NULL && !ed->free)
	{
		if (ed->v.classname != 0)
			*out_cls = PR_GetString (ed->v.classname);
		const int boss_ofs = ED_FindFieldOffset ("bossflag");
		if (boss_ofs >= 0)
		{
			const eval_t *val = GetEdictFieldValue ((edict_t *)ed, boss_ofs);
			if (val != NULL && val->_float != 0.0f)
				*out_bossflag = 1;
		}
	}
	QR_QCVM_PopTarget (prev_vm, &sv.qcvm, PR_SwitchQCVM);
}

static int ShouldTriggerRagdoll (int entnum, const entity_t *ent, const qr_ent_hist_t *hist, int pose2,
                                 qr_ragdoll_impulse_t *out_imp)
{
	const qr_rig_t *rig = ent->model->qr_rig;

	if (FindPendingKillSlot (entnum, out_imp))
		return 1;
	if (!sv.active && hist->valid && hist->model == ent->model && hist->saw_live_pose &&
	    pose2 >= 0 && (uint32_t)pose2 < rig->num_poses && rig->pose_is_death[pose2])
	{
		FillFallbackExplosionImpulse (ent->origin, out_imp);
		return 1;
	}
	return 0;
}

static uint32_t FillModelCutSurfaces (const qmodel_t *m, qr_cut_surf_in_t *out_slices, uint32_t cap)
{
	if (m == NULL || m->extradata == NULL || m->rtindices == NULL || out_slices == NULL || cap == 0u)
		return 0u;

	const aliashdr_t *hdr = (const aliashdr_t *)m->extradata;
	if (hdr->nextsurface == NULL && hdr->poseverttype == PV_QUAKE1)
	{
		out_slices[0].first_vert = 0u;
		out_slices[0].num_verts = (uint32_t)hdr->numverts_vbo;
		out_slices[0].num_indices = (uint32_t)hdr->numindexes;
		out_slices[0].local_indices = m->rtindices;
		return (out_slices[0].num_verts > 0u && out_slices[0].num_indices > 0u) ? 1u : 0u;
	}

	uint32_t count = 0u;
	for (const aliashdr_t *surf = hdr; surf != NULL && count < cap; surf = surf->nextsurface)
	{
		out_slices[count].first_vert = (uint32_t)surf->firstvertex_vbo;
		out_slices[count].num_verts = (uint32_t)surf->numverts;
		out_slices[count].num_indices = (uint32_t)surf->numindices;
		out_slices[count].local_indices = m->rtindices + surf->firstindex;
		count++;
	}
	return count;
}

typedef struct qr_spawn_frame_s
{
	int                     pose1;
	int                     pose2;
	float                   blend;
	const float            *curr_mat12;
	const qr_cut_surf_in_t *slices;
	uint32_t                num_slices;
	qboolean                sever;
} qr_spawn_frame_t;

static void InitRagdollSpawnDesc (int entnum, const entity_t *ent, const qr_ent_hist_t *hist, float mass_kg,
                                  const qr_ragdoll_impulse_t *imp, const qr_spawn_frame_t *frame,
                                  qr_ragdoll_spawn_desc_t *out)
{
	const aliashdr_t *hdr = (const aliashdr_t *)ent->model->extradata;
	const qboolean    same_model = (hist->valid && hist->model == ent->model) ? true : false;
	const double      dt = same_model ? (cl.time - hist->time) : 0.0;

	*out = (qr_ragdoll_spawn_desc_t){0};
	out->entnum = entnum;
	out->model_key = ent->model;
	out->rig = ent->model->qr_rig;
	out->total_mass_kg = mass_kg;
	out->pose1 = frame->pose1;
	out->pose2 = frame->pose2;
	out->blend = frame->blend;
	out->prev_pose1 = same_model ? hist->pose1 : frame->pose1;
	out->prev_pose2 = same_model ? hist->pose2 : frame->pose2;
	out->prev_blend = same_model ? hist->blend : frame->blend;
	out->pose_dt = (dt > 1e-4) ? (float)dt : 0.05f;
	out->entity_dt = out->pose_dt;
	CopyMat12 (out->curr_entity_mat12, frame->curr_mat12);
	CopyMat12 (out->prev_entity_mat12, same_model ? hist->ent_mat12 : frame->curr_mat12);
	out->template_verts = ent->model->rtvertices + (size_t)frame->pose1 * (size_t)hdr->numverts_vbo;
	out->num_template_verts = (uint32_t)hdr->numverts_vbo;
	out->impulse_scale = CVAR_TO_FLOAT (rt_ragdoll_impulse_scale);
	out->impulse = *imp;
	out->surfaces = frame->slices;
	out->num_surfaces = frame->num_slices;
	out->skinnum = ent->skinnum;
	for (int k = 0; k < 4; k++)
		out->meat_uv_box[k] = kDefaultMeatUvBox[k];
	out->sever_closest_limb = frame->sever ? 1 : 0;
}

static void TrySpawnRagdollForEntity (int entnum, const entity_t *ent, const qr_ent_hist_t *hist,
                                      int pose1, int pose2, float blend, const float curr_mat12[12])
{
	qr_ragdoll_impulse_t imp = {0};
	if (!ShouldTriggerRagdoll (entnum, ent, hist, pose2, &imp))
		return;

	const char *cls_name = NULL;
	int         has_boss = 0;
	CheckEntityBossFlagsOnServer (entnum, &cls_name, &has_boss);
	if (QR_Monster_IsExcludedBoss (ent->model->name, cls_name, has_boss))
		return;

	float                   mass_kg = 75.0f;
	const qr_monster_tier_t tier = QR_Monster_GetTier (ent->model->name, cls_name, &mass_kg);
	qr_cut_surf_in_t        slices[32];
	const uint32_t          num_slices = FillModelCutSurfaces (ent->model, slices, (uint32_t)countof (slices));
	const qboolean          sever =
	    (CVAR_TO_BOOL (rt_dismember) && tier == QR_MONSTER_TIER_LARGE && imp.is_explosion && num_slices > 0u);

	const qr_spawn_frame_t  frame = {pose1, pose2, blend, curr_mat12, slices, num_slices, sever};
	qr_ragdoll_spawn_desc_t desc;
	InitRagdollSpawnDesc (entnum, ent, hist, mass_kg, &imp, &frame, &desc);
	QR_PhysicsCore_SpawnRagdoll (&desc);
}

static void UpdateActiveRagdollEnvironment (int entnum, const entity_t *ent)
{
	qr_ragdoll_render_t rstate;
	if (!QR_PhysicsCore_GetRagdollRender (entnum, ent->model, &rstate))
		return;

	if (cl.worldmodel != NULL)
	{
		vec3_t           p = {rstate.pelvis_world_qu[0], rstate.pelvis_world_qu[1], rstate.pelvis_world_qu[2]};
		const mleaf_t   *leaf = Mod_PointInLeaf (p, cl.worldmodel);
		const int        in_liq = (leaf != NULL && leaf->contents <= CONTENTS_WATER && leaf->contents > CONTENTS_SOLID) ? 1 : 0;
		QR_PhysicsCore_SetRagdollLiquid (entnum, in_liq);
		QR_PhysicsCore_SetRagdollCluster (entnum, RT_ResolvePointCluster (p));
	}
}

static void SyncKinematicClientBrushes (float dt)
{
	qr_kinematic_sync_t stack_sync[256];
	uint32_t            count = 0u;

	if (cl.entities == NULL || cl.worldmodel == NULL)
		return;

	for (int i = 1; i < cl.num_entities && count < countof (stack_sync); i++)
	{
		const entity_t *ent = &cl.entities[i];
		if (ent->model == NULL || ent->model->type != mod_brush || ent->model->name[0] != '*' ||
		    ent->msgtime != cl.mtime[0])
			continue;
		if (ENTALPHA_DECODE (ent->alpha) <= 0.0f)
			continue;

		float         *verts = NULL;
		uint32_t      *indices = NULL;
		uint32_t       nv = 0u, ni = 0u;
		const uint64_t key = ((uint64_t)(uint32_t)i << 32) | (uint32_t)ent->model->firstmodelsurface;

		if (!BuildSubmodelMesh (ent->model, &verts, &nv, &indices, &ni))
			continue;

		qr_kinematic_sync_t *s = &stack_sync[count++];
		s->brush_key = key;
		s->mesh.vertices_xyz = verts;
		s->mesh.num_vertices = nv;
		s->mesh.indices = indices;
		s->mesh.num_indices = ni;
		VectorCopy (ent->origin, s->origin_qu);
		VectorCopy (ent->angles, s->angles_deg);
	}

	QR_PhysicsCore_SyncKinematicBrushes (stack_sync, count, dt);
	for (uint32_t i = 0u; i < count; i++)
	{
		Mem_Free ((void *)stack_sync[i].mesh.vertices_xyz);
		Mem_Free ((void *)stack_sync[i].mesh.indices);
	}
}

void QR_Physics_Init (void)
{
	if (s_host_initialized)
		return;

	Cvar_RegisterVariable (&rt_ragdoll);
	Cvar_RegisterVariable (&rt_ragdoll_impulse_scale);
	Cvar_RegisterVariable (&rt_ragdoll_max_active);
	Cvar_RegisterVariable (&rt_dismember);
	Cvar_RegisterVariable (&rt_dismember_max_chunks);

	ReloadPhysicsRulesFromFS ();
	QR_PhysicsCore_Init ();
	s_host_initialized = true;
}

void QR_Physics_ClearRagdolls (void)
{
	if (!s_host_initialized)
		return;

	QR_PhysicsCore_ClearDynamic ();
	for (int i = 0; i < MAX_PENDING_KILLS; i++)
		s_pending_kills[i] = (qr_pending_kill_t){0};
	for (int i = 0; i < MAX_EXPLOSION_HITS; i++)
		s_explosions[i] = (qr_recent_explosion_t){0};
	for (int i = 0; i < s_ent_hist_cap; i++)
		s_ent_hist[i] = (qr_ent_hist_t){0};
}

void QR_Physics_Shutdown (void)
{
	if (!s_host_initialized)
		return;

	QR_Physics_ClearRagdolls ();
	Mod_ClearAllRigs ();
	QR_PhysicsCore_Shutdown ();
	QR_MonsterRules_Shutdown ();
	Mem_Free (s_ent_hist);
	s_ent_hist = NULL;
	s_ent_hist_cap = 0;
	s_host_initialized = false;
}

void QR_Physics_OnNewMap (void)
{
	if (!s_host_initialized)
		return;

	ReloadPhysicsRulesFromFS ();
	QR_Physics_ClearRagdolls ();

	s_meat_texture = NULL;
	{
		static const char *const kMeatGibModels[] = {"progs/gib3.mdl", "progs/zom_gib.mdl", "progs/gib1.mdl"};
		for (size_t i = 0; i < countof (kMeatGibModels) && s_meat_texture == NULL; i++)
		{
			qmodel_t *gib = Mod_ForName (kMeatGibModels[i], false);
			if (gib != NULL && gib->extradata != NULL)
			{
				const aliashdr_t *ghdr = (const aliashdr_t *)gib->extradata;
				if (ghdr->numskins > 0)
					s_meat_texture = ghdr->gltextures[0][0];
			}
		}
	}

	if (cl.worldmodel == NULL)
	{
		QR_PhysicsCore_SetWorldMesh (NULL);
		return;
	}

	float    *verts = NULL;
	uint32_t *indices = NULL;
	uint32_t  nv = 0u, ni = 0u;
	if (BuildSubmodelMesh (cl.worldmodel, &verts, &nv, &indices, &ni))
	{
		qr_mesh_desc_t mesh = {verts, nv, indices, ni};
		QR_PhysicsCore_SetWorldMesh (&mesh);
		Mem_Free (verts);
		Mem_Free (indices);
	}
	else
	{
		QR_PhysicsCore_SetWorldMesh (NULL);
	}
}

void QR_Physics_RecordServerKill (int entnum, const qr_ragdoll_impulse_t *impulse)
{
	int free_idx = 0;

	if (!s_host_initialized || !sv.active || entnum <= 0)
		return;

	for (int i = 0; i < MAX_PENDING_KILLS; i++)
	{
		if (s_pending_kills[i].valid && s_pending_kills[i].entnum == entnum)
		{
			free_idx = i;
			break;
		}
		if (!s_pending_kills[i].valid)
			free_idx = i;
	}

	s_pending_kills[free_idx].valid = true;
	s_pending_kills[free_idx].entnum = entnum;
	s_pending_kills[free_idx].time = sv.qcvm.time;
	if (impulse != NULL)
		s_pending_kills[free_idx].impulse = *impulse;
	else
		s_pending_kills[free_idx].impulse = (qr_ragdoll_impulse_t){0};
}

void QR_Physics_CancelServerKill (int entnum)
{
	for (int i = 0; i < MAX_PENDING_KILLS; i++)
	{
		if (s_pending_kills[i].valid && s_pending_kills[i].entnum == entnum)
			s_pending_kills[i].valid = false;
	}
	QR_PhysicsCore_RetireRagdoll (entnum);
}

void QR_Physics_RecordExplosion (const float pos_qu[3], float radius_qu)
{
	if (!s_host_initialized || pos_qu == NULL)
		return;

	qr_recent_explosion_t *ex = &s_explosions[s_explosion_cursor % MAX_EXPLOSION_HITS];
	s_explosion_cursor++;
	ex->valid = true;
	ex->time = cl.time;
	VectorCopy (pos_qu, ex->pos);
	ex->radius = (radius_qu > 1.0f) ? radius_qu : 200.0f;

	const float mins_qu[3] = {pos_qu[0] - ex->radius, pos_qu[1] - ex->radius, pos_qu[2] - ex->radius};
	const float maxs_qu[3] = {pos_qu[0] + ex->radius, pos_qu[1] + ex->radius, pos_qu[2] + ex->radius};
	QR_PhysicsCore_WakeRagdollsInBox (mins_qu, maxs_qu);

	int       retired_ents[16] = {0};
	const int retired = QR_PhysicsCore_ApplyExplosion (pos_qu, ex->radius, 120.0f, 0, retired_ents, 16);
	for (int i = 0; i < retired; i++)
	{
		const int ent = retired_ents[i];
		if (ent > 0 && ent < s_ent_hist_cap && cl.entities != NULL && ent < cl.num_entities)
		{
			s_ent_hist[ent].model = cl.entities[ent].model;
			s_ent_hist[ent].crushed_hidden = 1;
			s_ent_hist[ent].valid = 1;
		}
		QR_Physics_CancelServerKill (ent);
		SV_Gibs_CrushCorpse (ent, pos_qu);
	}
}

int QR_Physics_IsDismemberEnabled (void)
{
	return (s_host_initialized && CVAR_TO_BOOL (rt_dismember)) ? 1 : 0;
}

static void ResolveServerDismemberPose (int entnum, const qmodel_t *mod, int frame, const float origin_qu[3],
                                        const float angles_deg[3], int *out_p1, int *out_p2, float *out_blend,
                                        float out_mat12[12])
{
	const aliashdr_t *hdr = (const aliashdr_t *)mod->extradata;
	float             model_mat[16];
	int               p1 = 0;

	IdentityMatrix (model_mat);
	R_RotateForEntity (model_mat, (vec_t *)origin_qu, (vec_t *)angles_deg);
	for (int r = 0; r < 3; r++)
	{
		out_mat12[r * 4 + 0] = model_mat[0 * 4 + r];
		out_mat12[r * 4 + 1] = model_mat[1 * 4 + r];
		out_mat12[r * 4 + 2] = model_mat[2 * 4 + r];
		out_mat12[r * 4 + 3] = model_mat[3 * 4 + r];
	}
	if (frame >= 0 && frame < hdr->numframes)
	{
		p1 = hdr->frames[frame].firstpose;
		if (p1 < 0 || p1 >= hdr->numposes)
			p1 = 0;
	}
	*out_p1 = p1;
	*out_p2 = p1;
	*out_blend = 0.0f;

	EnsureEntHistCapacity (entnum + 1);
	const qr_ent_hist_t *hist = &s_ent_hist[entnum];
	if (hist->valid && hist->model == mod)
	{
		*out_p1 = hist->pose1;
		*out_p2 = hist->pose2;
		*out_blend = hist->blend;
		CopyMat12 (out_mat12, hist->ent_mat12);
	}
}

static qboolean CanPrepareServerDismember (int entnum, const qmodel_t *mod, qr_cut_surf_in_t *slices,
                                           uint32_t max_slices, uint32_t *out_num_slices, float *out_mass_kg)
{
	if (!s_host_initialized || !CVAR_TO_BOOL (rt_dismember) || entnum <= 0 || mod == NULL)
		return false;
	if (mod->type != mod_alias || mod->qr_rig == NULL || mod->extradata == NULL ||
	    mod->rtvertices == NULL || mod->rtindices == NULL)
		return false;

	const char *cls_name = NULL;
	int         has_boss = 0;
	CheckEntityBossFlagsOnServer (entnum, &cls_name, &has_boss);
	if (QR_Monster_IsExcludedBoss (mod->name, cls_name, has_boss))
		return false;

	const aliashdr_t *hdr = (const aliashdr_t *)mod->extradata;
	*out_num_slices = FillModelCutSurfaces (mod, slices, max_slices);
	if (*out_num_slices == 0u || hdr->numverts_vbo <= 0)
		return false;

	*out_mass_kg = 75.0f;
	QR_Monster_GetTier (mod->name, cls_name, out_mass_kg);
	return true;
}

static void FillServerDismemberDesc (int entnum, const qmodel_t *mod, int p1, int p2, float blend,
                                     const float ent_mat12[12], const qr_ragdoll_impulse_t *impulse,
                                     qr_ragdoll_spawn_desc_t *desc)
{
	const aliashdr_t *hdr = (const aliashdr_t *)mod->extradata;

	desc->entnum = entnum;
	desc->model_key = mod;
	desc->rig = mod->qr_rig;
	desc->pose1 = p1;
	desc->pose2 = p2;
	desc->blend = blend;
	desc->pose_dt = 0.05f;
	desc->entity_dt = 0.05f;
	CopyMat12 (desc->curr_entity_mat12, ent_mat12);
	CopyMat12 (desc->prev_entity_mat12, ent_mat12);
	desc->template_verts = mod->rtvertices + (size_t)p1 * (size_t)hdr->numverts_vbo;
	desc->num_template_verts = (uint32_t)hdr->numverts_vbo;
	desc->impulse_scale = CVAR_TO_FLOAT (rt_ragdoll_impulse_scale);
	if (impulse != NULL)
		desc->impulse = *impulse;
	for (int k = 0; k < 4; k++)
		desc->meat_uv_box[k] = kDefaultMeatUvBox[k];
}

void QR_Physics_RecordServerDismember (int entnum, const void *model_key, int frame, int skinnum,
                                       const float origin_qu[3], const float angles_deg[3],
                                       const qr_ragdoll_impulse_t *impulse)
{
	const qmodel_t  *mod = (const qmodel_t *)model_key;
	qr_cut_surf_in_t slices[32];
	uint32_t         num_slices = 0u;
	float            mass_kg = 75.0f;

	if (!CanPrepareServerDismember (entnum, mod, slices, (uint32_t)countof (slices), &num_slices, &mass_kg))
		return;

	float ent_mat12[12];
	int   p1 = 0, p2 = 0;
	float blend = 0.0f;
	ResolveServerDismemberPose (entnum, mod, frame, origin_qu, angles_deg, &p1, &p2, &blend, ent_mat12);

	qr_ragdoll_spawn_desc_t desc = {0};
	desc.total_mass_kg = mass_kg;
	desc.surfaces = slices;
	desc.num_surfaces = num_slices;
	desc.skinnum = skinnum;
	FillServerDismemberDesc (entnum, mod, p1, p2, blend, ent_mat12, impulse, &desc);

	if (QR_PhysicsCore_SpawnDismemberedChunks (&desc) > 0)
	{
		QR_Physics_CancelServerKill (entnum);
		s_ent_hist[entnum].model = mod;
		s_ent_hist[entnum].crushed_hidden = 1;
		s_ent_hist[entnum].valid = 1;
		vec3_t org = {origin_qu[0], origin_qu[1], origin_qu[2] + 8.0f};
		R_RunParticleEffect (org, vec3_origin, 73, 48);
	}
}

static int IsPoseLive (const qr_rig_t *rig, int pose_idx)
{
	return (pose_idx >= 0 && (uint32_t)pose_idx < rig->num_poses && !rig->pose_is_death[pose_idx]) ? 1 : 0;
}

static void ProcessAliasRagdollEntity (int i, const entity_t *ent)
{
	qr_ent_hist_t *h = &s_ent_hist[i];

	if (ent->model == NULL || ent->msgtime != cl.mtime[0])
	{
		QR_PhysicsCore_RetireRagdoll (i);
		h->crushed_hidden = 0;
		h->valid = 0;
		return;
	}

	if (h->valid && h->model != ent->model)
	{
		QR_PhysicsCore_RetireRagdoll (i);
		h->crushed_hidden = 0;
	}

	if (ent->model->type != mod_alias || ent->model->qr_rig == NULL || ent->model->rtvertices == NULL)
		return;

	const aliashdr_t *hdr = (const aliashdr_t *)ent->model->extradata;
	if (hdr == NULL || hdr->numverts_vbo <= 0)
		return;

	qr_ragdoll_render_t existing;
	if (QR_PhysicsCore_GetRagdollRender (i, ent->model, &existing))
	{
		UpdateActiveRagdollEnvironment (i, ent);
		return;
	}

	int   p1 = 0, p2 = 0;
	float blend = 0.0f;
	float curr_mat12[12];
	ResolveEntityAliasPoseRO (ent, hdr, &p1, &p2, &blend);
	BuildAliasEntityMat12 (ent, curr_mat12);

	const int is_live = IsPoseLive (ent->model->qr_rig, p2);
	if (is_live)
		h->crushed_hidden = 0;

	if (!h->crushed_hidden)
	{
		TrySpawnRagdollForEntity (i, ent, h, p1, p2, blend, curr_mat12);
		UpdateActiveRagdollEnvironment (i, ent);
	}

	h->model = ent->model;
	h->time = cl.time;
	CopyMat12 (h->ent_mat12, curr_mat12);
	h->pose1 = p1;
	h->pose2 = p2;
	h->blend = blend;
	if (is_live)
		h->saw_live_pose = 1;
	h->valid = 1;
}

static void DrainCrushedRagdolls (void)
{
	qr_ragdoll_crush_t crush = {0};

	while (QR_PhysicsCore_PopCrushedRagdoll (&crush))
	{
		QR_Physics_CancelServerKill (crush.entnum);
		if (crush.entnum > 0 && crush.entnum < s_ent_hist_cap && cl.entities != NULL && crush.entnum < cl.num_entities)
		{
			s_ent_hist[crush.entnum].model = cl.entities[crush.entnum].model;
			s_ent_hist[crush.entnum].crushed_hidden = 1;
			s_ent_hist[crush.entnum].valid = 1;
		}

		const int sv_gibbed = SV_Gibs_CrushCorpse (crush.entnum, crush.pos_qu);
		vec3_t    org = {crush.pos_qu[0], crush.pos_qu[1], crush.pos_qu[2] + 8.0f};
		R_RunParticleEffect (org, vec3_origin, 73, 48);

		if (!sv_gibbed)
		{
			sfx_t *sfx = S_PrecacheSound ("player/udeath.wav");
			if (sfx != NULL)
				S_StartSound (crush.entnum, 0, sfx, org, 1.0f, 1.0f);
		}
	}
}

static qboolean IsPhysicsClockFrozen (void)
{
	return cl.paused || QR_Editor_Frozen () || PhotoCam_Frozen () || Observer_Frozen ();
}

static void UpdateActiveChunksEnv (float dt)
{
	for (uint32_t s = 0u; s < QR_MAX_ACTIVE_CHUNKS; s++)
	{
		qr_chunk_render_t cr;
		if (!QR_PhysicsCore_GetChunkRender (s, &cr) || !cr.active)
			continue;

		vec3_t curr = {cr.curr_pos_qu[0], cr.curr_pos_qu[1], cr.curr_pos_qu[2]};
		int    in_liquid = 0;
		if (cl.worldmodel != NULL)
		{
			const mleaf_t *leaf = Mod_PointInLeaf (curr, cl.worldmodel);
			if (leaf != NULL && leaf->contents < CONTENTS_SOLID && leaf->contents != CONTENTS_EMPTY)
				in_liquid = 1;
		}
		QR_PhysicsCore_SetChunkEnv (s, in_liquid, RT_ResolvePointCluster (curr));

		if (dt > 0.0f && !cr.sleeping && !cr.is_weapon_prop && cr.age_sec < 2.2)
		{
			vec3_t prev = {cr.prev_pos_qu[0], cr.prev_pos_qu[1], cr.prev_pos_qu[2]};
			vec3_t d;
			VectorSubtract (curr, prev, d);
			if (DotProduct (d, d) >= 2.25f)
				R_RocketTrail (prev, curr, 2);
		}
	}
}

void QR_Physics_OnClientRelink (void)
{
	if (!s_host_initialized || cls.signon != SIGNONS || cl.worldmodel == NULL || cl.entities == NULL)
		return;

	if (!CVAR_TO_BOOL (rt_ragdoll))
	{
		QR_Physics_ClearRagdolls ();
		return;
	}

	float dt = (float)(cl.time - cl.oldtime);
	if (IsPhysicsClockFrozen () || dt <= 0.0f)
		dt = 0.0f;
	else if (dt > 0.05f)
		dt = 0.05f;

	EnsureEntHistCapacity (cl.num_entities + 1);

	for (int i = 1; i < cl.num_entities; i++)
		ProcessAliasRagdollEntity (i, &cl.entities[i]);

	QR_PhysicsCore_SetDismemberEnabled (CVAR_TO_BOOL (rt_dismember) ? 1 : 0);

	if (dt > 0.0f)
	{
		SyncKinematicClientBrushes (dt);
		QR_PhysicsCore_Step (dt);
		DrainCrushedRagdolls ();
	}
	QR_PhysicsCore_UpdateRagdollsSkinning ((int)CVAR_TO_FLOAT (rt_ragdoll_max_active));
	QR_PhysicsCore_UpdateChunks (dt, (int)CVAR_TO_FLOAT (rt_dismember_max_chunks));
	UpdateActiveChunksEnv (dt);
}

int QR_Ragdoll_GetRenderState (int entnum, const void *model_key, const QrVertex **out_verts,
                               QrTransform *out_transform, int *out_cluster)
{
	qr_ragdoll_render_t r;

	if (!s_host_initialized || !CVAR_TO_BOOL (rt_ragdoll) || entnum <= 0 || model_key == NULL)
		return 0;
	if (!QR_PhysicsCore_GetRagdollRender (entnum, model_key, &r) || !r.active)
		return 0;

	if (out_verts != NULL)
		*out_verts = r.vertices;
	if (out_transform != NULL)
		*out_transform = r.transform;
	if (out_cluster != NULL)
		*out_cluster = r.cluster;
	return 1;
}

int QR_Ragdoll_GetWorldOrigin (int entnum, const void *model_key, float out_pos_qu[3])
{
	qr_ragdoll_render_t r;

	if (!s_host_initialized || !CVAR_TO_BOOL (rt_ragdoll) || entnum <= 0 || model_key == NULL)
		return 0;
	if (!QR_PhysicsCore_GetRagdollRender (entnum, model_key, &r) || !r.active)
		return 0;
	if (out_pos_qu != NULL)
	{
		out_pos_qu[0] = r.pelvis_world_qu[0];
		out_pos_qu[1] = r.pelvis_world_qu[1];
		out_pos_qu[2] = r.pelvis_world_qu[2];
	}
	return 1;
}

int QR_Ragdoll_IsCorpseHidden (int entnum, const void *model_key)
{
	if (!s_host_initialized || !CVAR_TO_BOOL (rt_ragdoll) || entnum <= 0 || entnum >= s_ent_hist_cap ||
	    model_key == NULL)
		return 0;

	const qr_ent_hist_t *h = &s_ent_hist[entnum];
	return (h->valid && h->crushed_hidden && h->model == model_key) ? 1 : 0;
}

int QR_Ragdoll_IsSevered (int entnum, const void *model_key)
{
	qr_ragdoll_render_t r;

	if (!s_host_initialized || !CVAR_TO_BOOL (rt_ragdoll) || entnum <= 0 || model_key == NULL)
		return 0;
	return (QR_PhysicsCore_GetRagdollRender (entnum, model_key, &r) && r.active && r.is_severed) ? 1 : 0;
}

int QR_Ragdoll_GetSeveredSurface (int entnum, const void *model_key, uint32_t surf_idx, const QrVertex **out_v,
                                  uint32_t *out_nv, const uint32_t **out_idx, uint32_t *out_ni)
{
	qr_chunk_surf_render_t s = {0};

	if (!QR_PhysicsCore_GetSeveredRagdollSurface (entnum, model_key, surf_idx, &s))
		return 0;
	if (out_v != NULL)
		*out_v = s.vertices;
	if (out_nv != NULL)
		*out_nv = s.num_vertices;
	if (out_idx != NULL)
		*out_idx = s.indices;
	if (out_ni != NULL)
		*out_ni = s.num_indices;
	return 1;
}

int QR_Ragdoll_GetSeveredCap (int entnum, const void *model_key, const QrVertex **out_v, uint32_t *out_nv,
                              const uint32_t **out_idx, uint32_t *out_ni)
{
	qr_chunk_surf_render_t cap = {0};

	if (!QR_PhysicsCore_GetSeveredRagdollCap (entnum, model_key, &cap))
		return 0;
	if (out_v != NULL)
		*out_v = cap.vertices;
	if (out_nv != NULL)
		*out_nv = cap.num_vertices;
	if (out_idx != NULL)
		*out_idx = cap.indices;
	if (out_ni != NULL)
		*out_ni = cap.num_indices;
	return 1;
}

static void UploadChunkGeometry (const qr_chunk_surf_render_t *geom, const gltexture_t *tx, qboolean exact_normals,
                                 uint64_t unique_id, const QrTransform *transform, int cluster)
{
	if (geom == NULL || geom->vertices == NULL || geom->indices == NULL || geom->num_vertices == 0u ||
	    geom->num_indices == 0u)
		return;
	if (tx == NULL)
		tx = notexture;

	QrGeometryUploadFlags flags =
	    (tx->rtalphatest ? QR_GEOMETRY_UPLOAD_ALPHA_TRANSMISSION_BIT : 0u) |
	    (RT_UV_TRANSFORM_ACTIVE (tx) ? QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT : 0u) |
	    ((exact_normals || tx->rtexactnormals) ? QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT : 0u);

	QrGeometryUploadInfo info = {
		.uniqueID = unique_id,
		.flags = flags,
		.geomType = QR_GEOMETRY_TYPE_DYNAMIC,
		.passThroughType =
		    tx->rtalphatest ? QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED : QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
		.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
		.vertexCount = geom->num_vertices,
		.pVertices = geom->vertices,
		.indexCount = geom->num_indices,
		.pIndices = geom->indices,
		.layerColors = {RT_COLOR_WHITE},
		.layerBlendingTypes = {QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE},
		.texCoordScale = {tx->rtuvscale[0], tx->rtuvscale[1]},
		.texCoordOffset = {tx->rtuvoffset[0], tx->rtuvoffset[1]},
		.geomMaterial = {tx->rtmaterial, QR_NO_MATERIAL},
		.defaultRoughness = CVAR_TO_FLOAT (rt_model_rough),
		.defaultMetallicity = CVAR_TO_FLOAT (rt_model_metal),
		.defaultEmission = 0,
		.transform = *transform,
		.clusterOverride = (cluster > 0) ? (uint32_t)cluster : 0u,
	};
	TexMgr_FillSubsurfaceUpload (tx, &info);

	const QrResult r = qrUploadGeometry (vulkan_globals.instance, &info);
	QR_CHECK (r);
}

gltexture_t *QR_Physics_GetMeatTexture (void)
{
	return s_meat_texture;
}

static const gltexture_t *PickChunkSurfaceTexture (const aliashdr_t *surf, int skinnum)
{
	if (r_lightmap_cheatsafe)
		return whitetexture;
	const int sk = (skinnum >= 0 && skinnum < surf->numskins) ? skinnum : 0;
	return (surf->numskins > 0) ? surf->gltextures[sk][0] : NULL;
}

static void UploadSingleChunkSlot (uint32_t slot)
{
	qr_chunk_render_t cr;
	if (!QR_PhysicsCore_GetChunkRender (slot, &cr) || !cr.active)
		return;

	const qmodel_t *m = (const qmodel_t *)cr.model_key;
	if (m == NULL || m->needload || m->type != mod_alias || m->extradata == NULL)
		return;

	const uint64_t    base_id = 0x43484E4B00000000ULL | ((uint64_t)slot << 8);
	const aliashdr_t *surf = (const aliashdr_t *)m->extradata;
	for (uint32_t s = 0u; s < cr.num_surfaces && surf != NULL; s++, surf = surf->nextsurface)
	{
		if (cr.surfaces[s].num_indices == 0u)
			continue;
		const gltexture_t *tx = PickChunkSurfaceTexture (surf, cr.skinnum);
		UploadChunkGeometry (&cr.surfaces[s], tx, false, base_id | s, &cr.transform, cr.cluster);
	}

	if (cr.meat_cap.num_indices >= 3u)
	{
		const gltexture_t *meat = r_lightmap_cheatsafe ? whitetexture : s_meat_texture;
		UploadChunkGeometry (&cr.meat_cap, meat, true, base_id | 0xFEULL, &cr.transform, cr.cluster);
	}
}

void QR_Physics_UploadChunks (void)
{
	if (!s_host_initialized || (!CVAR_TO_BOOL (rt_ragdoll) && !CVAR_TO_BOOL (rt_dismember)) ||
	    !CVAR_TO_BOOL (r_drawentities) || vulkan_globals.instance == NULL || cl.time <= 0.0)
		return;

	qrUploadLanePush (vulkan_globals.instance, QR_UPLOAD_LANE_ALIAS);
	for (uint32_t slot = 0u; slot < QR_MAX_ACTIVE_CHUNKS; slot++)
		UploadSingleChunkSlot (slot);
	qrUploadLanePop (vulkan_globals.instance);
}
