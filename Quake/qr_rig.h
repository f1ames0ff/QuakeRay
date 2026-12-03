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

#ifndef QR_RIG_H
#define QR_RIG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QR_RIG_MAGIC        0x47495251u /* 'QRIG' */
#define QR_RIG_VERSION      2u
#define QR_MAX_RIG_BONES    128u
#define QR_MAX_RIG_PARTS    48u
#define QR_RIG_MAX_WEIGHTS  4u

typedef enum qr_bone_tag_e
{
	QR_BONE_HELPER = 0,
	QR_BONE_ROOT = 1,
	QR_BONE_SPINE = 2,
	QR_BONE_HEAD = 3,
	QR_BONE_ARM_L = 4,
	QR_BONE_ARM_R = 5,
	QR_BONE_LEG_L = 6,
	QR_BONE_LEG_R = 7,
	QR_BONE_TAIL = 8
} qr_bone_tag_t;

typedef struct qr_bone_s
{
	char     name[32];
	int16_t  parent;
	int16_t  phys_part;
	int16_t  follow_bone;
	uint8_t  semantic_tag;
	uint8_t  reserved0;
	float    bind_pos[3];
	float    bind_quat[4]; /* x, y, z, w */
	float    inv_bind_mat[12];
	float    follow_rel_mat[12];
} qr_bone_t;

typedef struct qr_phys_part_s
{
	uint8_t  bone_index;
	uint8_t  severable;
	int16_t  parent_part;
	float    half_height; /* Quake units */
	float    radius;      /* Quake units */
	float    shape_offset[3];
	float    shape_quat[4];
	float    mass_fraction;
	float    pivot_model[3];
	float    twist_axis_model[3];
	float    plane_axis_model[3];
	float    parent_twist_axis_model[3];
	float    parent_plane_axis_model[3];
	float    normal_half_cone_rad;
	float    plane_half_cone_rad;
	float    twist_min_rad;
	float    twist_max_rad;
	float    max_friction_torque;
	float    cut_plane_pos_bone[3];
	float    cut_plane_normal_bone[3];
	uint64_t subtree_part_mask;
} qr_phys_part_t;

typedef struct qr_vert_skin_s
{
	uint8_t bone_idx[QR_RIG_MAX_WEIGHTS];
	float   weight[QR_RIG_MAX_WEIGHTS];
	float   bind_pos[3];
	float   bind_normal[3];
} qr_vert_skin_t;

typedef struct qr_pose_bone_s
{
	float pos[3];
	float quat[4]; /* x, y, z, w */
} qr_pose_bone_t;

typedef struct qr_md5_joint_in_s
{
	const char *name;
	int         parent;
	const float *bind_mat12; /* row-major 3x4 model-space transform */
} qr_md5_joint_in_t;

typedef struct qr_md5_weight_in_s
{
	uint32_t joint;
	float    bias;
} qr_md5_weight_in_t;

typedef struct qr_md5_vert_in_s
{
	uint32_t first_weight;
	uint32_t num_weights;
	float    bind_pos[3];
} qr_md5_vert_in_t;

typedef struct qr_md5_surf_in_s
{
	uint32_t                first_vert;
	uint32_t                num_verts;
	uint32_t                num_indices;
	const uint32_t         *local_indices; /* surface-local vertex indices */
	const qr_md5_vert_in_t *verts;
	uint32_t                num_weights;
	const qr_md5_weight_in_t *weights;
} qr_md5_surf_in_t;

typedef struct qr_md5_build_desc_s
{
	uint32_t                  num_joints;
	const qr_md5_joint_in_t  *joints;
	uint32_t                  num_surfaces;
	const qr_md5_surf_in_t   *surfaces;
	uint32_t                  num_vbo_verts;
	uint32_t                  num_poses;
	const float              *pose_mats12; /* num_poses * num_joints * 12 */
	const char *const        *pose_names;  /* optional [num_poses] */
} qr_md5_build_desc_t;

typedef struct qr_rig_s
{
	uint64_t        mesh_topology_hash;
	uint32_t        num_bones;
	uint32_t        num_parts;
	uint32_t        num_vbo_verts;
	uint32_t        num_poses;
	qr_bone_t      *bones;
	qr_phys_part_t *parts;
	qr_vert_skin_t *vert_skins;
	qr_pose_bone_t *anim_poses;    /* [num_poses * num_bones] */
	uint8_t        *pose_is_death; /* [num_poses] */
	void           *physics_cache;
	void          (*free_physics_cache)(void *);
} qr_rig_t;

typedef struct qr_rig_surf_slice_s
{
	uint32_t        first_vert;
	uint32_t        num_verts;
	uint32_t        num_indices;
	const uint32_t *local_indices;
} qr_rig_surf_slice_t;

void QR_Rig_Mat34FromPosQuat (const float pos[3], const float quat[4], float out_mat12[12]);
void QR_Rig_PosQuatFromMat34 (const float mat12[12], float out_pos[3], float out_quat[4]);
void QR_Rig_Mat34InvertRigid (const float in_mat12[12], float out_mat12[12]);
void QR_Rig_Mat34Mul (const float a[12], const float b[12], float out[12]);
void QR_Rig_QuatMul (const float a[4], const float b[4], float out[4]);
void QR_Rig_QuatRotateVec (const float q[4], const float v[3], float out[3]);

uint64_t QR_Rig_ComputeTopologyHash (uint32_t num_vbo_verts, uint32_t num_surfaces,
                                     const qr_rig_surf_slice_t *surfaces);
int QR_Rig_IsDeathFrameName (const char *name);

qr_rig_t *QR_Rig_BuildFromMD5 (const qr_md5_build_desc_t *desc);
void      QR_Rig_Free (qr_rig_t *rig);

int       QR_Rig_Serialize (const qr_rig_t *rig, uint8_t **out_buf, size_t *out_size);
void      QR_Rig_FreeBuffer (void *buf);
qr_rig_t *QR_Rig_Deserialize (const uint8_t *buf, size_t size, uint64_t expected_topology_hash,
                              uint32_t expected_vbo_verts);

#ifdef __cplusplus
}
#endif

#endif // QR_RIG_H
