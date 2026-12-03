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

#ifndef QR_PHYSICS_H
#define QR_PHYSICS_H

#include "qr_rig.h"
#include "qr_mesh_cut.h"
#include "qr_spatial_adapter.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QR_PHYSICS_METERS_PER_QU QR_QUAKE_UNIT_IN_METERS
#define QR_PHYSICS_QU_PER_METER  (1.0f / QR_QUAKE_UNIT_IN_METERS)
#define QR_MAX_ACTIVE_RAGDOLLS   64
#define QR_MAX_ACTIVE_CHUNKS     96

typedef struct qr_mesh_desc_s
{
	const float    *vertices_xyz; /* packed xyz floats in Quake units */
	uint32_t        num_vertices;
	const uint32_t *indices;
	uint32_t        num_indices;
} qr_mesh_desc_t;

typedef struct qr_kinematic_sync_s
{
	uint64_t       brush_key;
	qr_mesh_desc_t mesh; /* only used when brush_key is not yet registered */
	float          origin_qu[3];
	float          angles_deg[3]; /* Quake angles: pitch, yaw, roll (already brush-sign adjusted!) */
} qr_kinematic_sync_t;

typedef struct qr_ragdoll_impulse_s
{
	int   has_impulse;
	int   is_explosion;
	float hit_pos_qu[3];
	float hit_dir[3];
	float damage;
} qr_ragdoll_impulse_t;

typedef struct qr_ragdoll_spawn_desc_s
{
	int                  entnum;
	const void          *model_key;
	qr_rig_t            *rig;
	float                total_mass_kg;
	int                  pose1;
	int                  pose2;
	float                blend;
	int                  prev_pose1;
	int                  prev_pose2;
	float                prev_blend;
	float                pose_dt;
	float                curr_entity_mat12[12];
	float                prev_entity_mat12[12];
	float                entity_dt;
	const QrVertex         *template_verts; /* model pose vertices for texCoord/packedColor */
	uint32_t                num_template_verts;
	float                   impulse_scale;
	qr_ragdoll_impulse_t    impulse;
	const qr_cut_surf_in_t *surfaces;
	uint32_t                num_surfaces;
	int                     skinnum;
	float                   meat_uv_box[4];
	int                     sever_closest_limb;
} qr_ragdoll_spawn_desc_t;

typedef struct qr_chunk_surf_render_s
{
	const QrVertex *vertices;
	uint32_t        num_vertices;
	const uint32_t *indices;
	uint32_t        num_indices;
} qr_chunk_surf_render_t;

typedef struct qr_chunk_render_s
{
	int                           active;
	uint32_t                      slot_id;
	const void                   *model_key;
	int                           skinnum;
	QrTransform                   transform;
	float                         prev_pos_qu[3];
	float                         curr_pos_qu[3];
	double                        age_sec;
	int                           sleeping;
	int                           cluster;
	uint32_t                      num_surfaces;
	const qr_chunk_surf_render_t *surfaces;
	qr_chunk_surf_render_t        meat_cap;
	int                           is_weapon_prop;
} qr_chunk_render_t;

typedef struct qr_ragdoll_render_s
{
	int            active;
	const void    *model_key;
	const QrVertex *vertices;
	uint32_t       num_vertices;
	QrTransform    transform;
	float          pelvis_world_qu[3];
	int            cluster;
	int            sleeping;
	int            is_severed;
	uint64_t       skin_eval_count;
} qr_ragdoll_render_t;

typedef struct qr_physics_stats_s
{
	uint32_t active_ragdolls;
	uint32_t awake_ragdolls;
	uint32_t sleeping_ragdolls;
	uint32_t kinematic_brushes;
	uint32_t active_chunks;
	uint32_t sleeping_chunks;
} qr_physics_stats_t;

typedef struct qr_ragdoll_crush_s
{
	int   entnum;
	float pos_qu[3];
} qr_ragdoll_crush_t;

/* Low-level Jolt physics core (engine-global free) */
void QR_PhysicsCore_Init (void);
void QR_PhysicsCore_Shutdown (void);
void QR_PhysicsCore_SetWorldMesh (const qr_mesh_desc_t *world_mesh);
void QR_PhysicsCore_ClearDynamic (void);
void QR_PhysicsCore_SyncKinematicBrushes (const qr_kinematic_sync_t *brushes, uint32_t count, float dt);
void QR_PhysicsCore_Step (float dt);
void QR_PhysicsCore_GetStats (qr_physics_stats_t *out_stats);

int  QR_PhysicsCore_SpawnRagdoll (const qr_ragdoll_spawn_desc_t *desc);
void QR_PhysicsCore_RetireRagdoll (int entnum);
void QR_PhysicsCore_SetRagdollLiquid (int entnum, int in_liquid);
void QR_PhysicsCore_SetRagdollCluster (int entnum, int cluster);
void QR_PhysicsCore_UpdateRagdollsSkinning (int max_active_limit);
int  QR_PhysicsCore_GetRagdollRender (int entnum, const void *model_key, qr_ragdoll_render_t *out_render);
int  QR_PhysicsCore_GetRagdollPartWorldPos (int entnum, uint32_t part_idx, float out_pos_qu[3]);
int  QR_PhysicsCore_GetSeveredRagdollSurface (int entnum, const void *model_key, uint32_t surf_idx,
                                              qr_chunk_surf_render_t *out_surf);
int  QR_PhysicsCore_GetSeveredRagdollCap (int entnum, const void *model_key, qr_chunk_surf_render_t *out_cap);
void QR_PhysicsCore_WakeRagdollsInBox (const float mins_qu[3], const float maxs_qu[3]);
int  QR_PhysicsCore_PopCrushedRagdoll (qr_ragdoll_crush_t *out_crush);

/* Phase 2 dismembered 3D chunk core API */
int  QR_PhysicsCore_SpawnDismemberedChunks (const qr_ragdoll_spawn_desc_t *desc);
void QR_PhysicsCore_SetDismemberEnabled (int enabled);
void QR_PhysicsCore_UpdateChunks (float dt, int max_chunks);
int  QR_PhysicsCore_GetChunkRender (uint32_t slot_idx, qr_chunk_render_t *out_render);
void QR_PhysicsCore_SetChunkEnv (uint32_t slot_idx, int in_liquid, int cluster);
int  QR_PhysicsCore_ApplyExplosion (const float pos_qu[3], float radius_qu, float damage, int allow_dismember,
                                    int *out_retired_ents, int max_retired);

/* Test / body helper hooks for physics_world_tests */
uint32_t QR_PhysicsCore_CreateTestBoxBody (const float center_qu[3], const float half_extents_qu[3], float mass_kg);
int      QR_PhysicsCore_GetTestBodyState (uint32_t body_id, float out_pos_qu[3], int *out_is_active);
void     QR_PhysicsCore_DestroyTestBody (uint32_t body_id);

/* Host integration (Quake/qr_physics_host.c & sv_gibs.c / cl_tent.c) */
void     QR_Physics_Init (void);
void     QR_Physics_Shutdown (void);
void     QR_Physics_OnNewMap (void);
void     QR_Physics_ClearRagdolls (void);
void     QR_Physics_OnClientRelink (void);
void     QR_Physics_RecordServerKill (int entnum, const qr_ragdoll_impulse_t *impulse);
void     QR_Physics_CancelServerKill (int entnum);
void     QR_Physics_RecordExplosion (const float pos_qu[3], float radius_qu);
int      QR_Ragdoll_GetRenderState (int entnum, const void *model_key, const QrVertex **out_verts,
                                    QrTransform *out_transform, int *out_cluster);
int      QR_Ragdoll_GetWorldOrigin (int entnum, const void *model_key, float out_pos_qu[3]);
int      QR_Ragdoll_IsCorpseHidden (int entnum, const void *model_key);
int      QR_Ragdoll_IsSevered (int entnum, const void *model_key);
int      QR_Ragdoll_GetSeveredSurface (int entnum, const void *model_key, uint32_t surf_idx, const QrVertex **out_v,
                                       uint32_t *out_nv, const uint32_t **out_idx, uint32_t *out_ni);
int      QR_Ragdoll_GetSeveredCap (int entnum, const void *model_key, const QrVertex **out_v, uint32_t *out_nv,
                                   const uint32_t **out_idx, uint32_t *out_ni);
int      QR_Physics_IsDismemberEnabled (void);
void     QR_Physics_RecordServerDismember (int entnum, const void *model_key, int frame, int skinnum,
                                           const float origin_qu[3], const float angles_deg[3],
                                           const qr_ragdoll_impulse_t *impulse);
struct gltexture_s *QR_Physics_GetMeatTexture (void);
void     QR_Physics_UploadChunks (void);

#ifdef __cplusplus
}
#endif

#endif // QR_PHYSICS_H
