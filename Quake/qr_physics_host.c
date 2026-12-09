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
#include "photocam.h"
#include "observer.h"
#include "sv_gibs.h"
#include "r_gpu_part.h"
#include "r_pinned_nails.h"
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
extern cvar_t rt_alias_persistent;

static const float kDefaultMeatUvBox[4] = {0.14f, 0.25f, 0.36f, 0.75f};
static uint32_t    s_static_chunk_covered_count = 0u;
static uint64_t    s_static_chunk_covered_mut_gen = 0u;

#define MAX_PENDING_KILLS  64
#define MAX_EXPLOSION_HITS 16

typedef struct
{
	int   valid;
	int   pose1;
	int   pose2;
	float blend;
	float ent_mat12[12];
} qr_pending_pose_t;

typedef struct
{
	qboolean             valid;
	int                  entnum;
	double               time;
	double               cl_time;
	qr_ragdoll_impulse_t impulse;
	qr_pending_pose_t    pose;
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
	float           live_ent_mat12[12];
	int             live_pose1;
	int             live_pose2;
	float           live_blend;
	double          live_time;
	int             has_live_snapshot;
} qr_ent_hist_t;

static qboolean              s_host_initialized = false;
static qr_pending_kill_t     s_pending_kills[MAX_PENDING_KILLS];
static qr_recent_explosion_t s_explosions[MAX_EXPLOSION_HITS];
static uint32_t              s_explosion_cursor = 0u;
typedef struct
{
	qboolean valid;
	double   cl_time;
	float    pos[3];
	float    damage;
	int      weapon_class;
	int      has_quad;
} qr_sv_exp_hint_t;
static qr_sv_exp_hint_t      s_sv_exp_hints[MAX_EXPLOSION_HITS];
static uint32_t              s_sv_exp_hint_cursor = 0u;
static qr_ent_hist_t        *s_ent_hist = NULL;
static int                   s_ent_hist_cap = 0;
static gltexture_t          *s_meat_texture = NULL;

typedef struct
{
	double   start_time;
	double   end_time;
	double   next_drip_time;
	qboolean active;
	int      entnum;
	float    duration;
	uint32_t rng;
	vec3_t   pos_qu;
	vec3_t   wall_normal;
} qr_wall_pin_bleed_t;

static qr_wall_pin_bleed_t   s_wall_pin_bleeds[QR_MAX_ACTIVE_RAGDOLLS];

static int LoadPresetOsFile (const char *os_path, uint8_t source_scope)
{
	FILE  *f = fopen (os_path, "rb");
	long   sz;
	char  *buf;
	int    ok;

	if (!f)
		return 0;
	if (fseek (f, 0, SEEK_END) != 0)
	{
		fclose (f);
		return 0;
	}
	sz = ftell (f);
	if (sz <= 0 || sz > 16 * 1024 * 1024 || fseek (f, 0, SEEK_SET) != 0)
	{
		fclose (f);
		return 0;
	}
	buf = (char *)Mem_Alloc ((size_t)sz + 1u);
	if (!buf)
	{
		fclose (f);
		return 0;
	}
	if (fread (buf, 1u, (size_t)sz, f) != (size_t)sz)
	{
		Mem_Free (buf);
		fclose (f);
		return 0;
	}
	buf[sz] = '\0';
	fclose (f);
	ok = QR_DismemberPresets_LoadYamlBuffer (buf, (size_t)sz, source_scope);
	Mem_Free (buf);
	return ok;
}

static void LoadPresetOsFileIfNew (const char *os_path, uint8_t source_scope,
                                   char loaded_paths[MAX_BASEDIRS + 2][MAX_OSPATH], int *loaded_count)
{
	if (!os_path || !os_path[0])
		return;
	for (int i = 0; i < *loaded_count; i++)
	{
		if (COM_PathMatches (loaded_paths[i], os_path))
			return;
	}
	if (*loaded_count < MAX_BASEDIRS + 2)
		q_strlcpy (loaded_paths[(*loaded_count)++], os_path, MAX_OSPATH);
	if (LoadPresetOsFile (os_path, source_scope))
		Con_Printf ("QR: loaded %u dismemberment presets from %s\n", (unsigned)QR_DismemberPresets_Count (), os_path);
}

void QR_Physics_ReloadDismemberPresets (void)
{
	char  loaded_paths[MAX_BASEDIRS + 2][MAX_OSPATH];
	int   loaded_count = 0;
	char  path_buf[MAX_OSPATH];
	byte *gfx_buf;

	QR_DismemberPresets_Init ();
	QR_DismemberPresets_Clear ();

	gfx_buf = COM_LoadFile ("gfx/qray.dismember.yaml", NULL);
	if (gfx_buf != NULL)
	{
		if (com_filesize > 0)
			QR_DismemberPresets_LoadYamlBuffer ((const char *)gfx_buf, (size_t)com_filesize, 0u);
		Mem_Free (gfx_buf);
	}

	for (int i = 0; i < com_numbasedirs; i++)
	{
		if (com_basedirs[i][0] == '\0' || COM_PathMatches (com_basedirs[i], com_basedir))
			continue;
		q_snprintf (path_buf, sizeof (path_buf), "%s/id1/qray.dismember.yaml", com_basedirs[i]);
		LoadPresetOsFileIfNew (path_buf, 0u, loaded_paths, &loaded_count);
	}

	if (com_basedir[0] != '\0')
	{
		q_snprintf (path_buf, sizeof (path_buf), "%s/id1/qray.dismember.yaml", com_basedir);
		LoadPresetOsFileIfNew (path_buf, 0u, loaded_paths, &loaded_count);
	}

	if (com_gamedir[0] != '\0')
	{
		const char   *tail = COM_SkipPath (com_gamedir);
		const uint8_t scope = (q_strcasecmp (tail, "id1") == 0) ? 0u : 1u;
		q_snprintf (path_buf, sizeof (path_buf), "%s/qray.dismember.yaml", com_gamedir);
		LoadPresetOsFileIfNew (path_buf, scope, loaded_paths, &loaded_count);
	}
}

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
	QR_Physics_ReloadDismemberPresets ();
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

static void BuildServerEntityMat12 (const float origin[3], const float angles[3], float out_mat12[12])
{
	float model_mat[16];

	IdentityMatrix (model_mat);
	R_RotateForEntity (model_mat, (vec_t *)origin, (vec_t *)angles);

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

static int CheckPendingKillReady (int entnum, qr_ragdoll_impulse_t *out_impulse, qr_pending_pose_t *out_pose)
{
	if (!sv.active)
		return 0;
	for (int i = 0; i < MAX_PENDING_KILLS; i++)
	{
		qr_pending_kill_t *pk = &s_pending_kills[i];
		if (!pk->valid || pk->entnum != entnum)
			continue;

		const double sv_age = sv.qcvm.time - pk->time;
		if (sv_age < -0.05 || sv_age > 0.90)
		{
			pk->valid = false;
			return 0;
		}
		if (out_impulse != NULL)
			*out_impulse = pk->impulse;
		if (out_pose != NULL)
			*out_pose = pk->pose;
		pk->valid = false;
		return 1;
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
                                 qr_ragdoll_impulse_t *out_imp, qr_pending_pose_t *out_pose)
{
	const qr_rig_t *rig = ent->model->qr_rig;

	if (out_pose != NULL)
		out_pose->valid = 0;

	if (CheckPendingKillReady (entnum, out_imp, out_pose))
		return 1;
	if (!sv.active && hist->valid && hist->model == ent->model && hist->saw_live_pose &&
	    pose2 >= 0 && (uint32_t)pose2 < rig->num_poses && rig->pose_is_death[pose2])
	{
		FillFallbackExplosionImpulse (ent->origin, out_imp);
		return 1;
	}
	return 0;
}

float *QR_Physics_BuildModelRefPositions (const void *model_key, int ref_frame, uint32_t *out_num_verts)
{
	const qmodel_t   *mod = (const qmodel_t *)model_key;
	const aliashdr_t *hdr;
	int               frame, pose, nv;
	const QrVertex   *src;
	qboolean          q1_scale;
	float            *xyz;

	if (out_num_verts != NULL)
		*out_num_verts = 0u;
	if (mod == NULL || mod->type != mod_alias || mod->extradata == NULL || mod->rtvertices == NULL)
		return NULL;

	hdr = (const aliashdr_t *)mod->extradata;
	nv = hdr->numverts_vbo;
	if (nv <= 0 || hdr->numposes <= 0 || hdr->numframes <= 0)
		return NULL;

	frame = CLAMP (0, ref_frame, hdr->numframes - 1);
	pose = CLAMP (0, hdr->frames[frame].firstpose, hdr->numposes - 1);
	src = mod->rtvertices + (size_t)pose * (size_t)nv;
	q1_scale = (hdr->poseverttype == PV_QUAKE1) ? true : false;
	xyz = (float *)Mem_Alloc ((size_t)nv * 3u * sizeof (float));
	if (xyz == NULL)
		return NULL;

	for (int i = 0; i < nv; i++)
	{
		for (int a = 0; a < 3; a++)
			xyz[i * 3 + a] = q1_scale ? (hdr->scale_origin[a] + hdr->scale[a] * src[i].position[a])
			                          : src[i].position[a];
	}
	if (out_num_verts != NULL)
		*out_num_verts = (uint32_t)nv;
	return xyz;
}

void QR_Physics_FreeModelRefPositions (float *buf)
{
	if (buf != NULL)
		Mem_Free (buf);
}

static const qr_dismember_preset_t *LookupSpawnPresetForModel (const qmodel_t *mod)
{
	const aliashdr_t *hdr;
	if (mod == NULL || mod->extradata == NULL)
		return NULL;
	hdr = (const aliashdr_t *)mod->extradata;
	if (hdr->poseverttype == PV_MD5 && mod->qr_rig != NULL && mod->qr_rig->is_native_md5 != 0)
		return NULL;
	return QR_DismemberPresets_Find (mod->name, mod->qr_topology_hash);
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
	int                     sever_count;
} qr_spawn_frame_t;

typedef struct
{
	const entity_t             *ent;
	const qr_ent_hist_t        *hist;
	const qr_ragdoll_impulse_t *imp;
	const qr_spawn_frame_t     *frame;
	const qr_dismember_preset_t *preset;
	const float                *ref_positions_xyz;
	float                       mass_kg;
	int                         entnum;
} qr_spawn_desc_build_t;

static void InitRagdollSpawnDesc (const qr_spawn_desc_build_t *src, qr_ragdoll_spawn_desc_t *out)
{
	const aliashdr_t *hdr = (const aliashdr_t *)src->ent->model->extradata;
	const qboolean    same_model = (src->hist->valid && src->hist->model == src->ent->model) ? true : false;

	*out = (qr_ragdoll_spawn_desc_t){0};
	out->entnum = src->entnum;
	out->model_key = src->ent->model;
	out->rig = src->ent->model->qr_rig;
	out->total_mass_kg = src->mass_kg;
	out->pose1 = src->frame->pose1;
	out->pose2 = src->frame->pose2;
	out->blend = src->frame->blend;
	out->prev_pose1 = src->frame->pose1;
	out->prev_pose2 = src->frame->pose2;
	out->prev_blend = src->frame->blend;
	out->pose_dt = 0.05f;
	CopyMat12 (out->curr_entity_mat12, src->frame->curr_mat12);
	if (same_model && (cl.time - src->hist->time) > 1e-4)
	{
		CopyMat12 (out->prev_entity_mat12, src->hist->ent_mat12);
		out->entity_dt = CLAMP (0.016f, (float)(cl.time - src->hist->time), 0.10f);
	}
	else
	{
		CopyMat12 (out->prev_entity_mat12, src->frame->curr_mat12);
		out->entity_dt = 0.05f;
	}
	out->template_verts = src->ent->model->rtvertices + (size_t)src->frame->pose1 * (size_t)hdr->numverts_vbo;
	out->num_template_verts = (uint32_t)hdr->numverts_vbo;
	out->impulse_scale = CVAR_TO_FLOAT (rt_ragdoll_impulse_scale);
	out->impulse = *src->imp;
	out->surfaces = src->frame->slices;
	out->num_surfaces = src->frame->num_slices;
	out->skinnum = src->ent->skinnum;
	for (int k = 0; k < 4; k++)
		out->meat_uv_box[k] = kDefaultMeatUvBox[k];
	out->sever_closest_limb = src->frame->sever_count;
	out->preset = src->preset;
	out->ref_positions_xyz = src->ref_positions_xyz;
}

static int IsPoseLive (const qr_rig_t *rig, int pose_idx)
{
	return (pose_idx >= 0 && (uint32_t)pose_idx < rig->num_poses && !rig->pose_is_death[pose_idx]) ? 1 : 0;
}

static sfx_t *TryPrecacheGoreSound (const char *rel_name)
{
	char full[MAX_QPATH];

	if (rel_name == NULL || !rel_name[0])
		return NULL;
	q_snprintf (full, sizeof (full), "sound/%s", rel_name);
	if (!COM_FileExists (full, NULL))
		return NULL;
	return S_PrecacheSound (rel_name);
}

static void PrecacheGoreSounds (void)
{
	static const char *const kGoreSounds[] = {
		"player/udeath.wav",
		"player/gib.wav",
		"zombie/z_fall.wav",
		"zombie/z_hit.wav",
		"zombie/z_miss.wav",
		"weapons/tink1.wav",
	};

	for (size_t i = 0; i < countof (kGoreSounds); i++)
		TryPrecacheGoreSound (kGoreSounds[i]);
}

static void PlayGoreSampleFallback (const char *const *candidates, size_t count, const float pos_qu[3], float fvol)
{
	if (pos_qu == NULL || candidates == NULL)
		return;

	sfx_t      *sfx = NULL;
	const char *chosen = NULL;
	for (size_t i = 0; i < count && sfx == NULL; i++)
	{
		sfx = TryPrecacheGoreSound (candidates[i]);
		if (sfx != NULL)
			chosen = candidates[i];
	}
	if (sfx == NULL)
		return;

	vec3_t org = {pos_qu[0], pos_qu[1], pos_qu[2]};
	/* entnum=-1, chan=0 avoids cutting off the monster's death groan on its entity voice channel. */
	S_StartSound (-1, 0, sfx, org, fvol, 1.0f);
	Con_DPrintf ("QR gore sound: sample=%s vol=%.2f\n", chosen, fvol);
}

static void PlayLimbSeverSound (const float pos_qu[3], float fvol)
{
	static const char *const kLimbSeverSounds[] = {"zombie/z_hit.wav", "zombie/z_miss.wav", "player/gib.wav"};
	PlayGoreSampleFallback (kLimbSeverSounds, countof (kLimbSeverSounds), pos_qu, fvol);
}

static void PlayFullGibSound (const float pos_qu[3], float fvol)
{
	static const char *const kFullGibSounds[] = {"player/udeath.wav", "player/gib.wav"};
	PlayGoreSampleFallback (kFullGibSounds, countof (kFullGibSounds), pos_qu, fvol);
}

static void PlayGoreSoundKind (qr_gore_sound_kind_t kind, const float pos_qu[3], float fvol)
{
	if (kind == QR_GORE_SOUND_ORIGINAL_GIB)
		PlayFullGibSound (pos_qu, fvol);
	else if (kind == QR_GORE_SOUND_LIMB_SEVER)
		PlayLimbSeverSound (pos_qu, fvol);
}

static qboolean ResolveRagdollSpawnPose (const entity_t *ent, const qr_ent_hist_t *hist,
                                          const qr_pending_pose_t *pending_pose, qr_spawn_frame_t *io_frame)
{
	if (IsPoseLive (ent->model->qr_rig, io_frame->pose2))
		return false;

	const qboolean has_hist_snap = (hist->valid && hist->model == ent->model && hist->has_live_snapshot) ? true : false;
	if (has_hist_snap && (cl.time - hist->live_time) <= 0.50)
	{
		io_frame->pose1 = hist->live_pose1;
		io_frame->pose2 = hist->live_pose2;
		io_frame->blend = hist->live_blend;
		io_frame->curr_mat12 = hist->live_ent_mat12;
		return true;
	}
	if (pending_pose->valid && IsPoseLive (ent->model->qr_rig, pending_pose->pose2))
	{
		io_frame->pose1 = pending_pose->pose1;
		io_frame->pose2 = pending_pose->pose2;
		io_frame->blend = pending_pose->blend;
		io_frame->curr_mat12 = pending_pose->ent_mat12;
		return true;
	}
	if (has_hist_snap)
	{
		/* Last known live frame, even if it is older than the freshness window. */
		io_frame->pose1 = hist->live_pose1;
		io_frame->pose2 = hist->live_pose2;
		io_frame->blend = hist->live_blend;
		io_frame->curr_mat12 = hist->live_ent_mat12;
		return true;
	}
	return false;
}

static void ApplyPresetTierOverrides (const qr_dismember_preset_t *preset, qr_monster_tier_t *io_tier,
                                      float *io_mass_kg, qboolean *io_nogib)
{
	if (preset == NULL)
		return;
	if (preset->tier_override == QR_TIER_OVR_NOGIB)
		*io_nogib = true;
	else if (preset->tier_override == QR_TIER_OVR_LARGE)
	{
		*io_tier = QR_MONSTER_TIER_LARGE;
		*io_mass_kg = 150.0f;
	}
	else if (preset->tier_override == QR_TIER_OVR_NORMAL && *io_tier == QR_MONSTER_TIER_LARGE)
	{
		*io_tier = QR_MONSTER_TIER_MEDIUM;
		*io_mass_kg = 75.0f;
	}
}

typedef struct
{
	const qr_dismember_preset_t *preset;
	float                       *ref_xyz;
	qr_monster_tier_t            tier;
	float                        mass_kg;
	qboolean                     nogib;
	int                          total_non_torso;
	int                          native_md5;
	int                          sever_count;
} qr_spawn_cut_meta_t;

static int IsNativeMd5Model (const qmodel_t *mod, const aliashdr_t *hdr)
{
	return (hdr != NULL && hdr->poseverttype == PV_MD5 && mod->qr_rig != NULL &&
	        mod->qr_rig->is_native_md5 != 0)
	           ? 1
	           : 0;
}

static void ComputeSpawnCutMeta (const entity_t *ent, const qr_ragdoll_impulse_t *imp, uint32_t num_slices,
                                 const char *cls_name, qr_spawn_cut_meta_t *out)
{
	*out = (qr_spawn_cut_meta_t){0};
	out->preset = LookupSpawnPresetForModel (ent->model);
	out->mass_kg = 75.0f;
	out->tier = QR_Monster_GetTier (ent->model->name, cls_name, &out->mass_kg);
	out->nogib = (QR_Monster_IsNoGib (ent->model->name, cls_name) != 0) ? true : false;
	ApplyPresetTierOverrides (out->preset, &out->tier, &out->mass_kg, &out->nogib);

	const aliashdr_t *hdr = (const aliashdr_t *)ent->model->extradata;
	out->native_md5 = IsNativeMd5Model (ent->model, hdr);
	if (hdr != NULL && !(hdr->poseverttype == PV_MD5 && out->native_md5 == 0))
		out->total_non_torso = QR_MeshCut_CountNonTorsoParts (ent->model->qr_rig, out->preset);

	if (CVAR_TO_BOOL (rt_dismember) && !out->nogib && out->total_non_torso > 0 && num_slices > 0u &&
	    imp->allow_gib != 0 && imp->sever_count > 0)
		out->sever_count = imp->sever_count;

	out->ref_xyz = (out->preset != NULL) ? QR_Physics_BuildModelRefPositions (ent->model, out->preset->ref_frame, NULL)
	                                     : NULL;
}

static void ReportRagdollSpawnResult (int entnum, const entity_t *ent, const qr_ragdoll_impulse_t *imp,
                                      const qr_spawn_cut_meta_t *meta)
{
	if (meta->sever_count <= 0)
	{
		Con_DPrintf ("QR ragdoll: ent=%d model=%s md5=%d preset=%d\n", entnum, ent->model->name, meta->native_md5,
		             (meta->preset != NULL) ? 1 : 0);
		return;
	}

	vec3_t org;
	if (imp->has_impulse != 0)
	{
		VectorCopy (imp->hit_pos_qu, org);
	}
	else
	{
		org[0] = ent->origin[0];
		org[1] = ent->origin[1];
		org[2] = ent->origin[2] + 16.0f;
	}
	R_RunParticleEffect (org, vec3_origin, 73, 48);

	qr_ragdoll_render_t spawned_r = {0};
	const int           limb_severed =
	    (QR_PhysicsCore_GetRagdollRender (entnum, ent->model, &spawned_r) && spawned_r.limb_severed != 0) ? 1 : 0;
	const qr_gore_sound_kind_t snd = QR_Monster_ResolveInitialKillSound (imp->allow_gib, meta->sever_count, limb_severed);
	PlayGoreSoundKind (snd, org, 1.0f);
	Con_DPrintf ("QR sever: ent=%d model=%s sever_n=%d hit=(%.1f %.1f %.1f) md5=%d preset=%d\n", entnum,
	             ent->model->name, meta->sever_count, org[0], org[1], org[2], meta->native_md5,
	             (meta->preset != NULL) ? 1 : 0);
}

static void TrySpawnRagdollForEntity (int entnum, const entity_t *ent, const qr_ent_hist_t *hist,
                                      int pose1, int pose2, float blend, const float curr_mat12[12])
{
	qr_ragdoll_impulse_t imp = {0};
	qr_pending_pose_t    pending_pose = {0};
	if (!ShouldTriggerRagdoll (entnum, ent, hist, pose2, &imp, &pending_pose))
		return;

	const char *cls_name = NULL;
	int         has_boss = 0;
	CheckEntityBossFlagsOnServer (entnum, &cls_name, &has_boss);
	if (QR_Monster_IsExcludedBoss (ent->model->name, cls_name, has_boss))
		return;

	qr_cut_surf_in_t slices[32];
	const uint32_t   num_slices = FillModelCutSurfaces (ent->model, slices, (uint32_t)countof (slices));
	qr_spawn_cut_meta_t meta;
	ComputeSpawnCutMeta (ent, &imp, num_slices, cls_name, &meta);

	qr_spawn_frame_t frame = {pose1, pose2, blend, curr_mat12, slices, num_slices, meta.sever_count};
	const qboolean   spawn_from_snapshot = ResolveRagdollSpawnPose (ent, hist, &pending_pose, &frame);

	const qr_spawn_desc_build_t build = {ent, hist, &imp, &frame, meta.preset, meta.ref_xyz, meta.mass_kg, entnum};
	qr_ragdoll_spawn_desc_t     desc;
	InitRagdollSpawnDesc (&build, &desc);
	desc.tier_hint = (meta.tier == QR_MONSTER_TIER_LARGE) ? 2 : 1;
	desc.disable_post_death_dismember = (meta.nogib || meta.total_non_torso <= 0) ? 1 : 0;
	desc.allow_wall_pin = QR_Monster_CanWallPin (ent->model->name, cls_name, meta.tier);
	if (spawn_from_snapshot)
	{
		/* Do not derive a fake death velocity from the death-pose transform. */
		CopyMat12 (desc.prev_entity_mat12, desc.curr_entity_mat12);
		desc.entity_dt = 0.05f;
	}
	if (QR_PhysicsCore_SpawnRagdoll (&desc))
		ReportRagdollSpawnResult (entnum, ent, &imp, &meta);
	QR_Physics_FreeModelRefPositions (meta.ref_xyz);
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

		if (!QR_PhysicsCore_HasKinematicBrush (key))
		{
			if (!BuildSubmodelMesh (ent->model, &verts, &nv, &indices, &ni))
				continue;
		}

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
		if (stack_sync[i].mesh.vertices_xyz != NULL)
			Mem_Free ((void *)stack_sync[i].mesh.vertices_xyz);
		if (stack_sync[i].mesh.indices != NULL)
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
	{
		qr_physics_config_t core_cfg;
		QR_PhysicsHost_FillCoreConfig (&core_cfg);
		QR_PhysicsCore_InitEx (&core_cfg);
	}
	s_host_initialized = true;
}

static void ClearWallPinBleeds (void)
{
	for (size_t i = 0; i < countof (s_wall_pin_bleeds); i++)
		s_wall_pin_bleeds[i] = (qr_wall_pin_bleed_t){0};
}

void QR_Physics_ClearRagdolls (void)
{
	if (!s_host_initialized)
		return;

	QR_PhysicsCore_ClearDynamic ();
	ClearWallPinBleeds ();
	for (int i = 0; i < MAX_PENDING_KILLS; i++)
		s_pending_kills[i] = (qr_pending_kill_t){0};
	for (int i = 0; i < MAX_EXPLOSION_HITS; i++)
	{
		s_explosions[i] = (qr_recent_explosion_t){0};
		s_sv_exp_hints[i] = (qr_sv_exp_hint_t){0};
	}
	s_sv_exp_hint_cursor = 0u;
	for (int i = 0; i < s_ent_hist_cap; i++)
		s_ent_hist[i] = (qr_ent_hist_t){0};
}

static void ClearRagdollHostState (void)
{
	if (!s_host_initialized)
		return;

	QR_PhysicsCore_ClearRagdollsOnly ();
	ClearWallPinBleeds ();
	for (int i = 0; i < MAX_PENDING_KILLS; i++)
		s_pending_kills[i] = (qr_pending_kill_t){0};
	for (int i = 0; i < s_ent_hist_cap; i++)
		s_ent_hist[i] = (qr_ent_hist_t){0};
}

static void RefreshMeatTexture (void)
{
	static const char *const kMeatGibModels[] = {"progs/gib3.mdl", "progs/zom_gib.mdl", "progs/gib1.mdl"};
	s_meat_texture = NULL;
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

void QR_Physics_PreReloadModels (void)
{
	if (!s_host_initialized)
		return;
	QR_Physics_ClearRagdolls ();
	s_meat_texture = NULL;
}

void QR_Physics_PostReloadModels (void)
{
	if (!s_host_initialized)
		return;
	RefreshMeatTexture ();
}

void QR_Physics_Shutdown (void)
{
	if (!s_host_initialized)
		return;

	QR_Physics_ClearRagdolls ();
	s_static_chunk_covered_count = 0u;
	s_static_chunk_covered_mut_gen = 0u;
	s_meat_texture = NULL;
	Mod_ClearAllRigs ();
	QR_PhysicsCore_Shutdown ();
	QR_DismemberPresets_Shutdown ();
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
	RefreshMeatTexture ();
	PrecacheGoreSounds ();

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

static int ResolveLastLiveServerPose (const qmodel_t *mod, const aliashdr_t *hdr, int frame)
{
	if (frame < 0 || frame >= hdr->numframes)
		frame = 0;

	/* Killed() is normally called before the death animation is selected. If a
	 * monster dies after it, walk back to the last live animation frame. */
	for (int f = frame; f >= 0; f--)
	{
		const int p = hdr->frames[f].firstpose;
		if (p >= 0 && p < hdr->numposes && mod->qr_rig->pose_is_death[p] == 0u)
			return p;
	}

	const int fallback = hdr->frames[frame].firstpose;
	return (fallback >= 0 && fallback < hdr->numposes) ? fallback : 0;
}

static void CaptureServerKillPose (int entnum, qr_pending_pose_t *out_pose)
{
	out_pose->valid = 0;
	if (!sv.active || sv.qcvm.edicts == NULL || entnum <= 0)
		return;

	qcvm_t  *prev_vm = QR_QCVM_PushTarget (qcvm, &sv.qcvm, PR_SwitchQCVM);
	edict_t *ed = EDICT_NUM (entnum);
	if (ed != NULL && !ed->free)
	{
		const qmodel_t *mod = SV_ModelForIndex ((int)ed->v.modelindex);
		if (mod != NULL && mod->type == mod_alias && mod->extradata != NULL && mod->qr_rig != NULL)
		{
			const aliashdr_t *hdr = (const aliashdr_t *)mod->extradata;
			const int         pose = ResolveLastLiveServerPose (mod, hdr, (int)ed->v.frame);
			out_pose->valid = 1;
			out_pose->pose1 = pose;
			out_pose->pose2 = pose;
			out_pose->blend = 0.0f;
			BuildServerEntityMat12 (ed->v.origin, ed->v.angles, out_pose->ent_mat12);
		}
	}
	QR_QCVM_PopTarget (prev_vm, &sv.qcvm, PR_SwitchQCVM);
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
	s_pending_kills[free_idx].cl_time = cl.time;
	if (impulse != NULL)
		s_pending_kills[free_idx].impulse = *impulse;
	else
		s_pending_kills[free_idx].impulse = (qr_ragdoll_impulse_t){0};
	s_pending_kills[free_idx].pose = (qr_pending_pose_t){0};
	CaptureServerKillPose (entnum, &s_pending_kills[free_idx].pose);
}

static void BlendKillImpulseVectors (qr_ragdoll_impulse_t *imp, float damage, const float hit_pos_qu[3],
                                     const float hit_dir[3])
{
	const float w0 = fmaxf (imp->damage, 0.0f);
	const float w1 = fmaxf (damage, 0.0f);
	const float wsum = w0 + w1;

	if (hit_pos_qu != NULL && wsum > 1e-4f)
	{
		for (int a = 0; a < 3; a++)
			imp->hit_pos_qu[a] = (imp->hit_pos_qu[a] * w0 + hit_pos_qu[a] * w1) / wsum;
	}
	if (hit_dir == NULL)
		return;

	if (wsum > 1e-4f && VectorLength (imp->hit_dir) > 0.05f)
	{
		vec3_t avg_dir;
		for (int a = 0; a < 3; a++)
			avg_dir[a] = imp->hit_dir[a] * w0 + hit_dir[a] * w1;
		if (VectorLength (avg_dir) > 1e-4f)
		{
			VectorNormalize (avg_dir);
			VectorCopy (avg_dir, imp->hit_dir);
		}
	}
	else
	{
		VectorCopy (hit_dir, imp->hit_dir);
	}
}

void QR_Physics_AccumulatePendingKillImpulse (int entnum, float damage, const float hit_pos_qu[3],
                                              const float hit_dir[3], int is_explosion, int is_direct_hit)
{
	if (!s_host_initialized || !sv.active || entnum <= 0)
		return;

	for (int i = 0; i < MAX_PENDING_KILLS; i++)
	{
		qr_pending_kill_t *pk = &s_pending_kills[i];
		if (!pk->valid || pk->entnum != entnum || fabs (sv.qcvm.time - pk->time) > 0.05)
			continue;

		BlendKillImpulseVectors (&pk->impulse, damage, hit_pos_qu, hit_dir);
		pk->impulse.damage += damage;
		pk->impulse.is_explosion |= is_explosion;
		pk->impulse.is_direct_hit |= is_direct_hit;
		pk->impulse.has_impulse = 1;
		return;
	}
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

static void RetireCorpseFromPhysics (int ent, const float pos_qu[3], int had_custom_chunks, int is_limb_retire)
{
	QR_Physics_CancelServerKill (ent);
	if (ent > 0 && ent < s_ent_hist_cap && cl.entities != NULL && ent < cl.num_entities)
	{
		s_ent_hist[ent].model = cl.entities[ent].model;
		s_ent_hist[ent].crushed_hidden = 1;
		s_ent_hist[ent].valid = 1;
	}

	const int sv_gibbed = SV_Gibs_CrushCorpse (ent, pos_qu, had_custom_chunks, is_limb_retire ? 0 : 1);
	vec3_t    org = {pos_qu[0], pos_qu[1], pos_qu[2] + 8.0f};
	R_RunParticleEffect (org, vec3_origin, 73, 48);

	if (is_limb_retire)
		PlayGoreSoundKind (QR_Monster_ResolvePostDeathSound (0, 1), org, 0.80f);
	else if (!sv_gibbed)
		PlayGoreSoundKind (QR_Monster_ResolvePostDeathSound (1, 0), org, 1.0f);
}

void QR_Physics_RecordServerExplosionHint (const float pos_qu[3], float damage, int weapon_class, int has_quad)
{
	if (!s_host_initialized || pos_qu == NULL || damage <= 0.0f)
		return;

	qr_sv_exp_hint_t *h = &s_sv_exp_hints[s_sv_exp_hint_cursor % MAX_EXPLOSION_HITS];
	s_sv_exp_hint_cursor++;
	h->valid = true;
	h->cl_time = cl.time;
	VectorCopy (pos_qu, h->pos);
	h->damage = damage;
	h->weapon_class = weapon_class;
	h->has_quad = has_quad;
}

static void ConsumeMatchingExplosionHint (const float pos_qu[3], float *out_damage, int *out_weapon_class,
                                          int *out_has_quad)
{
	int   best_idx = -1;
	float best_d2 = 48.0f * 48.0f;

	*out_damage = 120.0f;
	*out_weapon_class = QR_WEAPON_ROCKET;
	*out_has_quad = 0;

	for (int i = 0; i < MAX_EXPLOSION_HITS; i++)
	{
		const qr_sv_exp_hint_t *h = &s_sv_exp_hints[i];
		if (!h->valid || fabs (cl.time - h->cl_time) > 0.25)
			continue;
		const float dx = pos_qu[0] - h->pos[0];
		const float dy = pos_qu[1] - h->pos[1];
		const float dz = pos_qu[2] - h->pos[2];
		const float d2 = dx * dx + dy * dy + dz * dz;
		if (d2 <= best_d2)
		{
			best_d2 = d2;
			best_idx = i;
		}
	}

	if (best_idx >= 0)
	{
		*out_damage = s_sv_exp_hints[best_idx].damage;
		*out_weapon_class = s_sv_exp_hints[best_idx].weapon_class;
		*out_has_quad = s_sv_exp_hints[best_idx].has_quad;
		s_sv_exp_hints[best_idx].valid = false;
	}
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

	float damage = 120.0f;
	int   weapon_class = QR_WEAPON_ROCKET;
	int   has_quad = 0;
	ConsumeMatchingExplosionHint (pos_qu, &damage, &weapon_class, &has_quad);

	int                            retired_ents[16] = {0};
	float                          sever_pos[16][3] = {{0}};
	int                            sever_count = 0;
	const int                      allow_dism = CVAR_TO_BOOL (rt_dismember) ? 1 : 0;
	const qr_physics_explosion_desc_t edesc = {
		{pos_qu[0], pos_qu[1], pos_qu[2]}, ex->radius, damage, weapon_class, has_quad, allow_dism,
	};
	qr_physics_explosion_out_t eout = {retired_ents, sever_pos, &sever_count, 16, 16};
	const int                  retired = QR_PhysicsCore_ApplyExplosionEx (&edesc, &eout);
	for (int i = 0; i < retired; i++)
		RetireCorpseFromPhysics (retired_ents[i], pos_qu, 1, 1);

	for (int i = 0; i < sever_count; i++)
	{
		vec3_t sorg = {sever_pos[i][0], sever_pos[i][1], sever_pos[i][2]};
		R_RunParticleEffect (sorg, vec3_origin, 73, 48);
		PlayGoreSoundKind (QR_Monster_ResolvePostDeathSound (0, 1), sorg, 0.75f);
	}
}

static void ApplyDirectHitRayEffects (int weapon_class, const float hit_pos_qu[3], const int retired_ents[4],
                                      int retired_count, int severed)
{
	if (retired_count > 0)
	{
		for (int i = 0; i < retired_count; i++)
			RetireCorpseFromPhysics (retired_ents[i], hit_pos_qu, 1, 1);
		return;
	}

	vec3_t org = {hit_pos_qu[0], hit_pos_qu[1], hit_pos_qu[2]};
	if (severed != 0)
	{
		R_RunParticleEffect (org, vec3_origin, 73, 48);
		PlayGoreSoundKind (QR_Monster_ResolvePostDeathSound (0, 1), org, 0.75f);
		return;
	}

	const int blood_cnt =
	    (weapon_class == QR_WEAPON_NAILGUN) ? 10 : ((weapon_class == QR_WEAPON_SUPER_NAILGUN) ? 18 : 14);
	R_RunParticleEffect (org, vec3_origin, 73, blood_cnt);
}

int QR_Physics_RecordDirectHitRayEx (const qr_physics_direct_ray_desc_t *desc, qr_physics_direct_ray_out_t *out)
{
	if (out != NULL)
		*out = (qr_physics_direct_ray_out_t){0};

	if (desc == NULL || !s_host_initialized || !CVAR_TO_BOOL (rt_ragdoll) || !QR_PhysicsCore_HasActiveRagdolls ())
		return 0;

	int                             hit_ent = 0;
	int                             retired_ents[4] = {0};
	int                             retired_count = 0;
	int                             severed = 0;
	float                           hit_pos_qu[3] = {0.0f, 0.0f, 0.0f};
	const int                       allow_dism = CVAR_TO_BOOL (rt_dismember) ? 1 : 0;
	const qr_physics_hit_ray_desc_t rdesc = {
		{desc->start_qu[0], desc->start_qu[1], desc->start_qu[2]},
		{desc->end_qu[0], desc->end_qu[1], desc->end_qu[2]},
		desc->radius_qu,
		desc->damage,
		desc->ignore_entnum,
		desc->weapon_class,
		desc->has_quad,
		desc->cut_seed,
		allow_dism,
	};
	qr_physics_hit_ray_out_t rout = {&hit_ent, retired_ents, &retired_count, hit_pos_qu, &severed, 4};

	if (!QR_PhysicsCore_ApplyHitRay (&rdesc, &rout))
		return 0;

	if (out != NULL)
	{
		out->hit_entnum = hit_ent;
		VectorCopy (hit_pos_qu, out->hit_pos_qu);
		out->severed = severed;
		out->retired_count = retired_count;
	}
	if (desc->suppress_auto_nail_pin != 0)
		R_PinnedNails_SuppressNextMonsterImpact (hit_pos_qu, (desc->weapon_class == QR_WEAPON_SUPER_NAILGUN) ? 1 : 0);

	ApplyDirectHitRayEffects (desc->weapon_class, hit_pos_qu, retired_ents, retired_count, severed);
	return 1;
}

void QR_Physics_RecordDirectHitRay (const float start_qu[3], const float end_qu[3], int weapon_class, float damage,
                                    int has_quad, uint32_t cut_seed)
{
	if (start_qu == NULL || end_qu == NULL)
		return;
	const qr_physics_direct_ray_desc_t desc = {
		.start_qu = {start_qu[0], start_qu[1], start_qu[2]},
		.end_qu = {end_qu[0], end_qu[1], end_qu[2]},
		.radius_qu = 0.0f,
		.ignore_entnum = -1,
		.weapon_class = weapon_class,
		.damage = damage,
		.has_quad = has_quad,
		.cut_seed = cut_seed,
		.suppress_auto_nail_pin = 0,
	};
	(void)QR_Physics_RecordDirectHitRayEx (&desc, NULL);
}

int QR_Physics_IsRagdollEnabled (void)
{
	return (s_host_initialized && CVAR_TO_BOOL (rt_ragdoll)) ? 1 : 0;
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

static qboolean ValidateServerDismemberModel (int entnum, const qmodel_t *mod, qboolean require_dismember)
{
	const qboolean mode_on =
	    require_dismember ? CVAR_TO_BOOL (rt_dismember) : (CVAR_TO_BOOL (rt_ragdoll) || CVAR_TO_BOOL (rt_dismember));
	if (!s_host_initialized || !mode_on || entnum <= 0 || mod == NULL)
		return false;
	if (mod->type != mod_alias || mod->extradata == NULL || mod->rtvertices == NULL || mod->rtindices == NULL)
		return false;

	const aliashdr_t *hdr = (const aliashdr_t *)mod->extradata;
	return (mod->qr_rig != NULL || hdr->poseverttype != PV_MD5) ? true : false;
}

static qboolean CanPrepareServerDismember (int entnum, const qmodel_t *mod, qr_cut_surf_in_t *slices,
                                           uint32_t max_slices, uint32_t *out_num_slices, float *out_mass_kg,
                                           qboolean require_dismember)
{
	if (!ValidateServerDismemberModel (entnum, mod, require_dismember))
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

static QrVertex *BuildUnriggedPosedTemplate (const qmodel_t *mod, int p1, int p2, float blend)
{
	const aliashdr_t *hdr = (const aliashdr_t *)mod->extradata;
	const int         nv = hdr->numverts_vbo;
	if (nv <= 0 || hdr->numposes <= 0)
		return NULL;

	const int       c1 = CLAMP (0, p1, hdr->numposes - 1);
	const int       c2 = CLAMP (0, p2, hdr->numposes - 1);
	const QrVertex *v1 = mod->rtvertices + (size_t)c1 * (size_t)nv;
	const QrVertex *v2 = mod->rtvertices + (size_t)c2 * (size_t)nv;
	const qboolean  q1_scale = (hdr->poseverttype == PV_QUAKE1) ? true : false;
	QrVertex       *out = (QrVertex *)Mem_Alloc ((size_t)nv * sizeof (QrVertex));
	const float     u = 1.0f - blend;

	for (int i = 0; i < nv; i++)
	{
		out[i] = v1[i];
		for (int a = 0; a < 3; a++)
		{
			const float p = v1[i].position[a] * u + v2[i].position[a] * blend;
			out[i].position[a] = q1_scale ? (hdr->scale_origin[a] + hdr->scale[a] * p) : p;
			out[i].normal[a] = v1[i].normal[a] * u + v2[i].normal[a] * blend;
		}
		VectorNormalize (out[i].normal);
	}
	return out;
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

static void FinalizeServerMeshSpawn (int entnum, const qmodel_t *mod, const float origin_qu[3],
                                     qboolean full_dismember, int spawned)
{
	if (spawned <= 0)
		return;
	if (full_dismember)
	{
		QR_Physics_CancelServerKill (entnum);
		s_ent_hist[entnum].model = mod;
		s_ent_hist[entnum].crushed_hidden = 1;
		s_ent_hist[entnum].valid = 1;
		vec3_t org = {origin_qu[0], origin_qu[1], origin_qu[2] + 8.0f};
		R_RunParticleEffect (org, vec3_origin, 73, 48);
	}
	else
	{
		Con_DPrintf ("QR weapon drop: ent=%d model=%s weapons=%d\n", entnum, mod->name, spawned);
	}
}

static int ExecuteServerMeshSpawn (int entnum, const void *model_key, int frame, int skinnum,
                                   const float origin_qu[3], const float angles_deg[3],
                                   const qr_ragdoll_impulse_t *impulse, qboolean full_dismember)
{
	const qmodel_t  *mod = (const qmodel_t *)model_key;
	qr_cut_surf_in_t slices[32];
	uint32_t         num_slices = 0u;
	float            mass_kg = 75.0f;
	int              spawned = 0;

	if (!CanPrepareServerDismember (entnum, mod, slices, (uint32_t)countof (slices), &num_slices, &mass_kg,
	                                full_dismember))
		return 0;

	const qr_dismember_preset_t *preset = LookupSpawnPresetForModel (mod);
	if (!full_dismember && mod->qr_rig == NULL &&
	    (preset == NULL || !QR_DismemberPresets_HasKind (preset, QR_CUT_KIND_WEAPON)))
		return 0;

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

	const qboolean need_ref = (preset != NULL && (full_dismember || QR_DismemberPresets_HasKind (preset, QR_CUT_KIND_WEAPON)));
	float         *ref_xyz = need_ref ? QR_Physics_BuildModelRefPositions (mod, preset->ref_frame, NULL) : NULL;
	desc.preset = preset;
	desc.ref_positions_xyz = ref_xyz;

	QrVertex *posed_tpl = NULL;
	if (mod->qr_rig == NULL)
	{
		posed_tpl = BuildUnriggedPosedTemplate (mod, p1, p2, blend);
		if (posed_tpl == NULL)
		{
			QR_Physics_FreeModelRefPositions (ref_xyz);
			return 0;
		}
		desc.template_verts = posed_tpl;
	}

	spawned = full_dismember ? QR_PhysicsCore_SpawnDismemberedChunks (&desc)
	                         : QR_PhysicsCore_SpawnDetachedWeaponsOnly (&desc);
	FinalizeServerMeshSpawn (entnum, mod, origin_qu, full_dismember, spawned);
	QR_Physics_FreeModelRefPositions (ref_xyz);
	if (posed_tpl != NULL)
		Mem_Free (posed_tpl);
	return (spawned > 0) ? spawned : 0;
}

int QR_Physics_RecordServerDismember (int entnum, const void *model_key, int frame, int skinnum,
                                      const float origin_qu[3], const float angles_deg[3],
                                      const qr_ragdoll_impulse_t *impulse)
{
	return ExecuteServerMeshSpawn (entnum, model_key, frame, skinnum, origin_qu, angles_deg, impulse, true);
}

int QR_Physics_RecordServerWeaponDrop (int entnum, const void *model_key, int frame, int skinnum,
                                       const float origin_qu[3], const float angles_deg[3],
                                       const qr_ragdoll_impulse_t *impulse)
{
	return ExecuteServerMeshSpawn (entnum, model_key, frame, skinnum, origin_qu, angles_deg, impulse, false);
}

static qboolean RetireInactiveOrSwappedEntity (int i, const entity_t *ent, qr_ent_hist_t *h)
{
	if (ent->model == NULL)
	{
		QR_PhysicsCore_RetireRagdoll (i);
		h->crushed_hidden = 0;
		h->valid = 0;
		h->has_live_snapshot = 0;
		return true;
	}

	if (ent->msgtime != cl.mtime[0])
	{
		if (QR_PhysicsCore_IsRagdollWallPinned (i) != 0)
			return true;
		/* The entity is not in this client frame. Keep its last live pose:
		 * the ragdoll must start from the frame the monster died on, not
		 * from a death animation frame. */
		QR_PhysicsCore_RetireRagdoll (i);
		h->crushed_hidden = 0;
		return true;
	}

	if (h->valid && h->model != ent->model)
	{
		QR_PhysicsCore_RetireRagdoll (i);
		h->crushed_hidden = 0;
		h->has_live_snapshot = 0;
	}
	return false;
}

static void ProcessAliasRagdollEntity (int i, const entity_t *ent)
{
	qr_ent_hist_t *h = &s_ent_hist[i];

	if (RetireInactiveOrSwappedEntity (i, ent, h))
		return;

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

	if (is_live)
	{
		CopyMat12 (h->live_ent_mat12, curr_mat12);
		h->live_pose1 = p1;
		h->live_pose2 = p2;
		h->live_blend = blend;
		h->live_time = cl.time;
		h->has_live_snapshot = 1;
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
		RetireCorpseFromPhysics (crush.entnum, crush.pos_qu, (crush.chunks_spawned > 0) ? 1 : 0, 0);
}

static void RegisterWallPinBleed (int entnum, const float pos_qu[3], const float wall_normal[3], float duration_sec)
{
	int    slot_idx = -1;
	double oldest_start = 1e30;
	int    oldest_idx = 0;

	for (int i = 0; i < (int)countof (s_wall_pin_bleeds); i++)
	{
		if (s_wall_pin_bleeds[i].active && s_wall_pin_bleeds[i].entnum == entnum)
		{
			slot_idx = i;
			break;
		}
		if (!s_wall_pin_bleeds[i].active && slot_idx < 0)
			slot_idx = i;
		if (s_wall_pin_bleeds[i].active && s_wall_pin_bleeds[i].start_time < oldest_start)
		{
			oldest_start = s_wall_pin_bleeds[i].start_time;
			oldest_idx = i;
		}
	}
	if (slot_idx < 0)
		slot_idx = oldest_idx;

	const float         dur = CLAMP (1.0f, duration_sec, 3.0f);
	qr_wall_pin_bleed_t *b = &s_wall_pin_bleeds[slot_idx];
	*b = (qr_wall_pin_bleed_t){0};
	b->active = true;
	b->entnum = entnum;
	VectorCopy (pos_qu, b->pos_qu);
	VectorCopy (wall_normal, b->wall_normal);
	b->duration = dur;
	b->start_time = cl.time;
	b->end_time = cl.time + (double)dur;
	b->next_drip_time = cl.time + 0.04;
	b->rng = (uint32_t)(entnum * 747796405u) ^ (uint32_t)(int)lrintf (pos_qu[0] * 17.0f + pos_qu[2] * 31.0f);
	if (b->rng == 0u)
		b->rng = 1u;
}

static void DrainWallPinEvents (void)
{
	qr_wall_pin_event_t ev = {0};

	while (QR_PhysicsCore_PopWallPinEvent (&ev))
	{
		if (sv.active && sv.qcvm.edicts != NULL && ev.entnum > 0 && ev.entnum < sv.qcvm.num_edicts)
		{
			qcvm_t  *prev_vm = QR_QCVM_PushTarget (qcvm, &sv.qcvm, PR_SwitchQCVM);
			edict_t *ed = EDICT_NUM (ev.entnum);
			if (ed != NULL && !ed->free && ((int)ed->v.flags & FL_MONSTER) != 0 &&
			    ed->v.solid == SOLID_NOT && ed->v.health <= 0.0f)
			{
				VectorCopy (ev.pin_anchor_qu, ed->v.origin);
				SV_LinkEdict (ed, false);
			}
			QR_QCVM_PopTarget (prev_vm, &sv.qcvm, PR_SwitchQCVM);
		}

		R_PinnedNails_AddPermanentWallPin (ev.entnum, ev.wall_pos_qu, ev.pin_anchor_qu, ev.wall_normal, ev.pin_dir,
		                                   ev.part_radius_qu);

		vec3_t wall_pos = {ev.wall_pos_qu[0], ev.wall_pos_qu[1], ev.wall_pos_qu[2]};
		sfx_t *tink_sfx = TryPrecacheGoreSound ("weapons/tink1.wav");
		if (tink_sfx != NULL)
			S_StartSound (-1, 0, tink_sfx, wall_pos, 0.55f, 1.0f);
		sfx_t *hit_sfx = TryPrecacheGoreSound ("zombie/z_hit.wav");
		if (hit_sfx != NULL)
			S_StartSound (-1, 0, hit_sfx, wall_pos, 0.70f, 1.0f);

		vec3_t wound_pos;
		VectorMA (ev.pin_anchor_qu, 1.5f, ev.wall_normal, wound_pos);
		vec3_t spray_dir = {ev.wall_normal[0], ev.wall_normal[1], ev.wall_normal[2] + 0.10f};
		VectorNormalize (spray_dir);
		if (R_GpuParticles_BloodMode () > 0)
			R_GpuParticles_SpawnBlood (wound_pos, spray_dir, 73, 18, 0);
		else
			R_RunParticleEffect (wound_pos, spray_dir, 73, 18);

		RegisterWallPinBleed (ev.entnum, wound_pos, ev.wall_normal, ev.bleed_duration_sec);
	}
}

static void UpdateWallPinBleeds (void)
{
	for (size_t i = 0; i < countof (s_wall_pin_bleeds); i++)
	{
		qr_wall_pin_bleed_t *b = &s_wall_pin_bleeds[i];
		if (!b->active)
			continue;

		if (cl.time >= b->end_time || cl.time < b->start_time - 1.0)
		{
			b->active = false;
			continue;
		}
		if (cl.time >= b->next_drip_time)
		{
			const float rem = CLAMP (0.0f, (float)((b->end_time - cl.time) / b->duration), 1.0f);
			const int   cnt = 3 + (int)(rem * 5.0f);
			R_GpuParticles_SpawnBloodStream (b->pos_qu, b->wall_normal, cnt);
			b->rng = b->rng * 1664525u + 1013904223u;
			const float rand01 = (float)((b->rng >> 16u) & 255u) / 255.0f;
			b->next_drip_time = cl.time + 0.055 + 0.040 * (double)rand01;
		}
	}
}

static void PlayChunkImpactSound (const qr_chunk_impact_t *imp)
{
	const float t = CLAMP (0.0f, (imp->speed_m_s - 1.35f) / (8.0f - 1.35f), 1.0f);
	const float bounce_scale = (imp->bounce_index == 0) ? 1.0f : (imp->bounce_index == 1 ? 0.68f : 0.45f);
	const float liq_scale = imp->in_liquid ? 0.55f : 1.0f;
	vec3_t      org = {imp->pos_qu[0], imp->pos_qu[1], imp->pos_qu[2]};

	if (imp->is_weapon_prop)
	{
		sfx_t *sfx = TryPrecacheGoreSound ("weapons/tink1.wav");
		if (sfx != NULL)
		{
			const float vol = (0.20f + 0.24f * t) * bounce_scale * liq_scale;
			S_StartSound (-1, 0, sfx, org, vol, 1.4f);
		}
		return;
	}

	const uint32_t pick = (uint32_t)(imp->chunk_seq + (uint64_t)imp->bounce_index);
	const char    *sample;
	if (!imp->is_heavy_remnant && imp->speed_m_s >= 4.2f)
		sample = (pick & 1u) ? "zombie/z_miss.wav" : "zombie/z_fall.wav";
	else
		sample = ((pick & 3u) == 0u) ? "zombie/z_miss.wav" : "zombie/z_fall.wav";

	sfx_t *sfx = TryPrecacheGoreSound (sample);
	if (sfx != NULL)
	{
		const float vol = (0.28f + 0.42f * t) * bounce_scale * liq_scale;
		S_StartSound (-1, 0, sfx, org, vol, 1.25f);
	}
}

static void DrainChunkImpacts (void)
{
	qr_chunk_impact_t items[32];
	int               count = 0;
	qr_chunk_impact_t tmp = {0};

	while (QR_PhysicsCore_PopChunkImpact (&tmp))
	{
		if (count < (int)countof (items))
			items[count++] = tmp;
	}
	if (count == 0)
		return;

	const int max_play = q_min (count, 3);
	for (int i = 0; i < max_play; i++)
	{
		int best = i;
		for (int j = i + 1; j < count; j++)
		{
			if (items[j].speed_m_s > items[best].speed_m_s)
				best = j;
		}
		if (best != i)
		{
			const qr_chunk_impact_t swap_tmp = items[i];
			items[i] = items[best];
			items[best] = swap_tmp;
		}
		PlayChunkImpactSound (&items[i]);
	}
}

static qboolean IsPhysicsClockFrozen (void)
{
	return cl.paused || PhotoCam_Frozen () || Observer_Frozen ();
}

static void UpdateActiveChunksEnv (float dt)
{
	if (QR_PhysicsCore_GetDynamicChunkCount () == 0u)
		return;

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

	const qboolean ragdoll_on = CVAR_TO_BOOL (rt_ragdoll);
	const qboolean dismember_on = CVAR_TO_BOOL (rt_dismember);

	if (!ragdoll_on && !dismember_on)
	{
		QR_PhysicsCore_SetDismemberEnabled (0);
		QR_Physics_ClearRagdolls ();
		return;
	}

	float dt = (float)(cl.time - cl.oldtime);
	if (IsPhysicsClockFrozen () || dt <= 0.0f)
		dt = 0.0f;
	else if (dt > 0.05f)
		dt = 0.05f;

	if (ragdoll_on)
	{
		EnsureEntHistCapacity (cl.num_entities + 1);

		for (int i = 1; i < cl.num_entities; i++)
			ProcessAliasRagdollEntity (i, &cl.entities[i]);
	}
	else
	{
		/* rt_dismember can run without ragdolls: retire ragdoll state only, keep chunks alive. */
		ClearRagdollHostState ();
	}

	QR_PhysicsCore_SetDismemberEnabled (dismember_on ? 1 : 0);

	if (dt > 0.0f)
	{
		SyncKinematicClientBrushes (dt);
		QR_PhysicsCore_Step (dt);
		DrainWallPinEvents ();
		DrainCrushedRagdolls ();
		DrainChunkImpacts ();
		UpdateWallPinBleeds ();
	}
	if (ragdoll_on)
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

uint32_t QR_Ragdoll_GetSeverGen (int entnum, const void *model_key)
{
	qr_ragdoll_render_t r;

	if (!s_host_initialized || !CVAR_TO_BOOL (rt_ragdoll) || entnum <= 0 || model_key == NULL)
		return 0u;
	return (QR_PhysicsCore_GetRagdollRender (entnum, model_key, &r) && r.active) ? r.sever_gen : 0u;
}

uint32_t QR_Ragdoll_GetSeveredSurfaceCount (int entnum, const void *model_key)
{
	if (!s_host_initialized || !CVAR_TO_BOOL (rt_ragdoll) || entnum <= 0 || model_key == NULL)
		return 0u;
	return QR_PhysicsCore_GetSeveredRagdollSurfaceCount (entnum, model_key);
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
                                 QrGeometryType geom_type, uint64_t unique_id, const QrTransform *transform,
                                 int cluster)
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
		.geomType = geom_type,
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

static void UploadSingleChunkRender (const qr_chunk_render_t *cr, QrGeometryType geom_type, uint64_t base_id)
{
	if (cr == NULL || !cr->active)
		return;

	const qmodel_t *m = (const qmodel_t *)cr->model_key;
	if (m == NULL || m->needload || m->type != mod_alias || m->extradata == NULL)
		return;

	int cluster = cr->cluster;
	if (cluster <= 0 && cl.worldmodel != NULL)
	{
		vec3_t pos = {cr->curr_pos_qu[0], cr->curr_pos_qu[1], cr->curr_pos_qu[2]};
		cluster = RT_ResolvePointCluster (pos);
	}

	const aliashdr_t *surf = (const aliashdr_t *)m->extradata;
	for (uint32_t s = 0u; s < cr->num_surfaces && surf != NULL; s++, surf = surf->nextsurface)
	{
		if (cr->surfaces[s].num_indices == 0u)
			continue;
		const gltexture_t *tx = PickChunkSurfaceTexture (surf, cr->skinnum);
		UploadChunkGeometry (&cr->surfaces[s], tx, false, geom_type, base_id | s, &cr->transform, cluster);
	}

	if (cr->meat_cap.num_indices >= 3u)
	{
		const gltexture_t *meat = r_lightmap_cheatsafe ? whitetexture : s_meat_texture;
		UploadChunkGeometry (&cr->meat_cap, meat, true, geom_type, base_id | 0xFEULL, &cr->transform, cluster);
	}
}

static qboolean CanUseStaticChunks (void)
{
	return s_host_initialized && CVAR_TO_BOOL (rt_alias_persistent) && CVAR_TO_BOOL (r_drawentities) &&
	       !r_lightmap_cheatsafe && (CVAR_TO_BOOL (rt_ragdoll) || CVAR_TO_BOOL (rt_dismember));
}

static qboolean CanDrawChunksFrame (void)
{
	return s_host_initialized && (CVAR_TO_BOOL (rt_ragdoll) || CVAR_TO_BOOL (rt_dismember)) &&
	       CVAR_TO_BOOL (r_drawentities) && vulkan_globals.instance != NULL && cl.time > 0.0;
}

int QR_Physics_StaticChunksNeedsSubmit (void)
{
	if (!CanUseStaticChunks ())
		return (s_static_chunk_covered_count > 0u) ? 1 : 0;

	uint32_t promoted = 0u;
	uint32_t pending = 0u;
	uint64_t mut_gen = 0u;
	QR_PhysicsCore_GetFrozenStaticState (&promoted, &pending, &mut_gen);
	if (mut_gen != s_static_chunk_covered_mut_gen || promoted != s_static_chunk_covered_count)
		return 1;
	const uint32_t dyn = QR_PhysicsCore_GetDynamicChunkCount ();
	return (pending > 0u && (dyn == 0u || pending >= 24u)) ? 1 : 0;
}

void QR_Physics_StaticChunksPrepare (void)
{
	if (!CanUseStaticChunks ())
	{
		QR_PhysicsCore_ResetFrozenStaticPromotion ();
		uint64_t mut_gen = 0u;
		QR_PhysicsCore_GetFrozenStaticState (NULL, NULL, &mut_gen);
		s_static_chunk_covered_count = 0u;
		s_static_chunk_covered_mut_gen = mut_gen;
		return;
	}

	QR_PhysicsCore_PromoteFrozenChunksToStatic ();
	const uint32_t frozen = QR_PhysicsCore_GetFrozenChunkCount ();
	for (uint32_t i = 0u; i < frozen; i++)
	{
		qr_chunk_render_t cr;
		if (QR_PhysicsCore_GetFrozenChunkRender (i, &cr) && cr.promoted_to_static && cr.cluster <= 0 &&
		    cl.worldmodel != NULL)
		{
			vec3_t pos = {cr.curr_pos_qu[0], cr.curr_pos_qu[1], cr.curr_pos_qu[2]};
			QR_PhysicsCore_SetFrozenChunkCluster (i, RT_ResolvePointCluster (pos));
		}
	}
	uint32_t promoted = 0u;
	uint64_t mut_gen = 0u;
	QR_PhysicsCore_GetFrozenStaticState (&promoted, NULL, &mut_gen);
	s_static_chunk_covered_count = promoted;
	s_static_chunk_covered_mut_gen = mut_gen;
}

void QR_Physics_StaticChunksUpload (void)
{
	if (!CanDrawChunksFrame () || !CanUseStaticChunks ())
		return;

	const uint32_t frozen = QR_PhysicsCore_GetFrozenChunkCount ();
	for (uint32_t i = 0u; i < frozen; i++)
	{
		qr_chunk_render_t cr;
		if (!QR_PhysicsCore_GetFrozenChunkRender (i, &cr) || !cr.active || !cr.promoted_to_static)
			continue;
		const uint64_t base_id = 0x5343484B00000000ULL | (((uint64_t)cr.slot_id & 0xFFFFFFULL) << 8);
		UploadSingleChunkRender (&cr, QR_GEOMETRY_TYPE_STATIC, base_id);
	}
}

void QR_Physics_UploadChunks (void)
{
	if (!CanDrawChunksFrame ())
		return;

	const uint32_t dyn = QR_PhysicsCore_GetDynamicChunkCount ();
	const uint32_t frozen = QR_PhysicsCore_GetFrozenChunkCount ();
	uint32_t       static_promoted = 0u;
	QR_PhysicsCore_GetFrozenStaticState (&static_promoted, NULL, NULL);
	if (dyn == 0u && frozen <= static_promoted)
		return;

	qrUploadLanePush (vulkan_globals.instance, QR_UPLOAD_LANE_ALIAS);
	if (dyn > 0u)
	{
		for (uint32_t slot = 0u; slot < QR_MAX_ACTIVE_CHUNKS; slot++)
		{
			qr_chunk_render_t cr;
			if (QR_PhysicsCore_GetChunkRender (slot, &cr) && cr.active)
			{
				const uint64_t base_id = 0x43484E4B00000000ULL | ((uint64_t)slot << 8);
				UploadSingleChunkRender (&cr, QR_GEOMETRY_TYPE_DYNAMIC, base_id);
			}
		}
	}
	for (uint32_t i = 0u; i < frozen; i++)
	{
		qr_chunk_render_t cr;
		if (QR_PhysicsCore_GetFrozenChunkRender (i, &cr) && cr.active && !cr.promoted_to_static)
		{
			const uint64_t base_id = 0x5343484B00000000ULL | (((uint64_t)cr.slot_id & 0xFFFFFFULL) << 8);
			UploadSingleChunkRender (&cr, QR_GEOMETRY_TYPE_DYNAMIC, base_id);
		}
	}
	qrUploadLanePop (vulkan_globals.instance);
}
