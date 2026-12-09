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

#include <qray/physics.h>
#include "qr_spatial_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QR_PHYSICS_METERS_PER_QU QR_QUAKE_UNIT_IN_METERS
#define QR_PHYSICS_QU_PER_METER  (1.0f / QR_QUAKE_UNIT_IN_METERS)

struct gltexture_s;

/* Host integration (Quake/qr_physics_host.c & sv_gibs.c / cl_tent.c) */
void     QR_Physics_Init (void);
void     QR_Physics_Shutdown (void);
void     QR_Physics_OnNewMap (void);
void     QR_Physics_ClearRagdolls (void);
void     QR_Physics_PreReloadModels (void);
void     QR_Physics_PostReloadModels (void);
void     QR_Physics_OnClientRelink (void);
void     QR_Physics_RecordServerKill (int entnum, const qr_ragdoll_impulse_t *impulse);
void     QR_Physics_AccumulatePendingKillImpulse (int entnum, float damage, const float hit_pos_qu[3],
                                                  const float hit_dir[3], int is_explosion, int is_direct_hit);
void     QR_Physics_CancelServerKill (int entnum);
void     QR_Physics_RecordExplosion (const float pos_qu[3], float radius_qu);
void     QR_Physics_RecordServerExplosionHint (const float pos_qu[3], float damage, int weapon_class, int has_quad);
typedef struct qr_physics_direct_ray_desc_s
{
	float    start_qu[3];
	float    end_qu[3];
	float    radius_qu;
	int      ignore_entnum;
	int      weapon_class;
	float    damage;
	int      has_quad;
	uint32_t cut_seed;
	int      suppress_auto_nail_pin;
} qr_physics_direct_ray_desc_t;

typedef struct qr_physics_direct_ray_out_s
{
	int   hit_entnum;
	float hit_pos_qu[3];
	int   severed;
	int   retired_count;
} qr_physics_direct_ray_out_t;

void     QR_Physics_RecordDirectHitRay (const float start_qu[3], const float end_qu[3], int weapon_class, float damage,
                                        int has_quad, uint32_t cut_seed);
int      QR_Physics_RecordDirectHitRayEx (const qr_physics_direct_ray_desc_t *desc, qr_physics_direct_ray_out_t *out);
void     QR_Physics_ReloadDismemberPresets (void);
float   *QR_Physics_BuildModelRefPositions (const void *model_key, int ref_frame, uint32_t *out_num_verts);
void     QR_Physics_FreeModelRefPositions (float *buf);
int      QR_Ragdoll_GetRenderState (int entnum, const void *model_key, const QrVertex **out_verts,
                                    QrTransform *out_transform, int *out_cluster);
int      QR_Ragdoll_GetWorldOrigin (int entnum, const void *model_key, float out_pos_qu[3]);
int      QR_Ragdoll_IsCorpseHidden (int entnum, const void *model_key);
int      QR_Ragdoll_IsSevered (int entnum, const void *model_key);
uint32_t QR_Ragdoll_GetSeverGen (int entnum, const void *model_key);
uint32_t QR_Ragdoll_GetSeveredSurfaceCount (int entnum, const void *model_key);
int      QR_Ragdoll_GetSeveredSurface (int entnum, const void *model_key, uint32_t surf_idx, const QrVertex **out_v,
                                       uint32_t *out_nv, const uint32_t **out_idx, uint32_t *out_ni);
int      QR_Ragdoll_GetSeveredCap (int entnum, const void *model_key, const QrVertex **out_v, uint32_t *out_nv,
                                   const uint32_t **out_idx, uint32_t *out_ni);
int      QR_Physics_IsRagdollEnabled (void);
int      QR_Physics_IsDismemberEnabled (void);
int      QR_Physics_RecordServerDismember (int entnum, const void *model_key, int frame, int skinnum,
                                           const float origin_qu[3], const float angles_deg[3],
                                           const qr_ragdoll_impulse_t *impulse);
int      QR_Physics_RecordServerWeaponDrop (int entnum, const void *model_key, int frame, int skinnum,
                                            const float origin_qu[3], const float angles_deg[3],
                                            const qr_ragdoll_impulse_t *impulse);
struct gltexture_s *QR_Physics_GetMeatTexture (void);
void     QR_Physics_UploadChunks (void);
int      QR_Physics_StaticChunksNeedsSubmit (void);
void     QR_Physics_StaticChunksPrepare (void);
void     QR_Physics_StaticChunksUpload (void);

#ifdef __cplusplus
}
#endif

#endif // QR_PHYSICS_H
