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

#include "qr_rig.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const float kRigPi = 3.14159265358979323846f;

static float ClampF (float x, float lo, float hi)
{
	if (x < lo)
		return lo;
	return (x > hi) ? hi : x;
}

static void Vec3Copy (const float src[3], float dst[3])
{
	dst[0] = src[0];
	dst[1] = src[1];
	dst[2] = src[2];
}

static void Vec3Sub (const float a[3], const float b[3], float out[3])
{
	out[0] = a[0] - b[0];
	out[1] = a[1] - b[1];
	out[2] = a[2] - b[2];
}

static float Vec3Dot (const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void Vec3Cross (const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static float Vec3LenSq (const float v[3])
{
	return Vec3Dot (v, v);
}

static float Vec3Normalize (const float in[3], float out[3], const float fallback[3])
{
	const float len_sq = Vec3LenSq (in);
	if (len_sq <= 1e-12f)
	{
		Vec3Copy (fallback, out);
		return 0.0f;
	}
	const float len = sqrtf (len_sq);
	out[0] = in[0] / len;
	out[1] = in[1] / len;
	out[2] = in[2] / len;
	return len;
}

static void QuatNormalize (float q[4])
{
	const float n2 = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
	if (n2 <= 1e-12f)
	{
		q[0] = q[1] = q[2] = 0.0f;
		q[3] = 1.0f;
		return;
	}
	const float inv = 1.0f / sqrtf (n2);
	q[0] *= inv;
	q[1] *= inv;
	q[2] *= inv;
	q[3] *= inv;
}

static void QuatConj (const float q[4], float out[4])
{
	out[0] = -q[0];
	out[1] = -q[1];
	out[2] = -q[2];
	out[3] = q[3];
}

void QR_Rig_QuatMul (const float a[4], const float b[4], float out[4])
{
	const float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
	const float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
	const float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
	const float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];

	out[0] = x;
	out[1] = y;
	out[2] = z;
	out[3] = w;
}

void QR_Rig_QuatRotateVec (const float q[4], const float v[3], float out[3])
{
	const float u[3] = {q[0], q[1], q[2]};
	const float s = q[3];
	const float dot_uv = Vec3Dot (u, v);
	const float dot_uu = Vec3Dot (u, u);
	float       c[3];

	Vec3Cross (u, v, c);
	out[0] = 2.0f * dot_uv * u[0] + (s * s - dot_uu) * v[0] + 2.0f * s * c[0];
	out[1] = 2.0f * dot_uv * u[1] + (s * s - dot_uu) * v[1] + 2.0f * s * c[1];
	out[2] = 2.0f * dot_uv * u[2] + (s * s - dot_uu) * v[2] + 2.0f * s * c[2];
}

void QR_Rig_Mat34FromPosQuat (const float pos[3], const float quat[4], float out_mat12[12])
{
	float q[4] = {quat[0], quat[1], quat[2], quat[3]};
	QuatNormalize (q);

	const float x2 = q[0] + q[0];
	const float y2 = q[1] + q[1];
	const float z2 = q[2] + q[2];
	const float xx = q[0] * x2;
	const float xy = q[0] * y2;
	const float xz = q[0] * z2;
	const float yy = q[1] * y2;
	const float yz = q[1] * z2;
	const float zz = q[2] * z2;
	const float xw = q[3] * x2;
	const float yw = q[3] * y2;
	const float zw = q[3] * z2;

	out_mat12[0] = 1.0f - (yy + zz);
	out_mat12[1] = xy - zw;
	out_mat12[2] = xz + yw;
	out_mat12[3] = pos[0];

	out_mat12[4] = xy + zw;
	out_mat12[5] = 1.0f - (xx + zz);
	out_mat12[6] = yz - xw;
	out_mat12[7] = pos[1];

	out_mat12[8] = xz - yw;
	out_mat12[9] = yz + xw;
	out_mat12[10] = 1.0f - (xx + yy);
	out_mat12[11] = pos[2];
}

static void OrthonormalizeMat34Cols (const float m[12], float c0[3], float c1[3], float c2[3])
{
	static const float kX[3] = {1.0f, 0.0f, 0.0f};
	static const float kY[3] = {0.0f, 1.0f, 0.0f};
	const float        r0[3] = {m[0], m[4], m[8]};
	const float        r1[3] = {m[1], m[5], m[9]};
	float              d;

	Vec3Normalize (r0, c0, kX);
	d = Vec3Dot (c0, r1);
	c1[0] = r1[0] - d * c0[0];
	c1[1] = r1[1] - d * c0[1];
	c1[2] = r1[2] - d * c0[2];
	if (Vec3Normalize (c1, c1, kY) <= 1e-6f)
	{
		const float ortho[3] = {(fabsf (c0[0]) < 0.9f) ? 1.0f : 0.0f, (fabsf (c0[0]) < 0.9f) ? 0.0f : 1.0f, 0.0f};
		Vec3Cross (c0, ortho, c1);
		Vec3Normalize (c1, c1, kY);
	}
	Vec3Cross (c0, c1, c2);
}

void QR_Rig_PosQuatFromMat34 (const float mat12[12], float out_pos[3], float out_quat[4])
{
	float c0[3], c1[3], c2[3];
	OrthonormalizeMat34Cols (mat12, c0, c1, c2);

	const float m00 = c0[0], m01 = c1[0], m02 = c2[0];
	const float m10 = c0[1], m11 = c1[1], m12 = c2[1];
	const float m20 = c0[2], m21 = c1[2], m22 = c2[2];
	const float trace = m00 + m11 + m22;

	out_pos[0] = mat12[3];
	out_pos[1] = mat12[7];
	out_pos[2] = mat12[11];

	if (trace > 0.0f)
	{
		const float s = 2.0f * sqrtf (trace + 1.0f);
		out_quat[0] = (m21 - m12) / s;
		out_quat[1] = (m02 - m20) / s;
		out_quat[2] = (m10 - m01) / s;
		out_quat[3] = 0.25f * s;
	}
	else if (m00 > m11 && m00 > m22)
	{
		const float s = 2.0f * sqrtf (1.0f + m00 - m11 - m22);
		out_quat[0] = 0.25f * s;
		out_quat[1] = (m01 + m10) / s;
		out_quat[2] = (m02 + m20) / s;
		out_quat[3] = (m21 - m12) / s;
	}
	else if (m11 > m22)
	{
		const float s = 2.0f * sqrtf (1.0f + m11 - m00 - m22);
		out_quat[0] = (m01 + m10) / s;
		out_quat[1] = 0.25f * s;
		out_quat[2] = (m12 + m21) / s;
		out_quat[3] = (m02 - m20) / s;
	}
	else
	{
		const float s = 2.0f * sqrtf (1.0f + m22 - m00 - m11);
		out_quat[0] = (m02 + m20) / s;
		out_quat[1] = (m12 + m21) / s;
		out_quat[2] = 0.25f * s;
		out_quat[3] = (m10 - m01) / s;
	}
	QuatNormalize (out_quat);
}

void QR_Rig_Mat34InvertRigid (const float in_mat12[12], float out_mat12[12])
{
	float pos[3], q[4], inv_q[4];
	float rot_pos[3];

	QR_Rig_PosQuatFromMat34 (in_mat12, pos, q);
	QuatConj (q, inv_q);
	QR_Rig_QuatRotateVec (inv_q, pos, rot_pos);
	rot_pos[0] = -rot_pos[0];
	rot_pos[1] = -rot_pos[1];
	rot_pos[2] = -rot_pos[2];
	QR_Rig_Mat34FromPosQuat (rot_pos, inv_q, out_mat12);
}

void QR_Rig_Mat34Mul (const float a[12], const float b[12], float out[12])
{
	float tmp[12];

	for (int r = 0; r < 3; r++)
	{
		const int rb = r * 4;
		tmp[rb + 0] = a[rb + 0] * b[0] + a[rb + 1] * b[4] + a[rb + 2] * b[8];
		tmp[rb + 1] = a[rb + 0] * b[1] + a[rb + 1] * b[5] + a[rb + 2] * b[9];
		tmp[rb + 2] = a[rb + 0] * b[2] + a[rb + 1] * b[6] + a[rb + 2] * b[10];
		tmp[rb + 3] = a[rb + 0] * b[3] + a[rb + 1] * b[7] + a[rb + 2] * b[11] + a[rb + 3];
	}
	for (int i = 0; i < 12; i++)
		out[i] = tmp[i];
}

static void TransformPointMat34 (const float m[12], const float p[3], float out[3])
{
	out[0] = m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3];
	out[1] = m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7];
	out[2] = m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11];
}

static void QuatFromTwoUnitVecs (const float from[3], const float to[3], float out_q[4])
{
	const float dot = Vec3Dot (from, to);

	if (dot < -0.9999f)
	{
		float axis[3];
		const float fallback_a[3] = {1.0f, 0.0f, 0.0f};
		const float fallback_b[3] = {0.0f, 0.0f, 1.0f};
		Vec3Cross (from, (fabsf (from[0]) < 0.8f) ? fallback_a : fallback_b, axis);
		Vec3Normalize (axis, axis, fallback_b);
		out_q[0] = axis[0];
		out_q[1] = axis[1];
		out_q[2] = axis[2];
		out_q[3] = 0.0f;
		return;
	}

	Vec3Cross (from, to, out_q);
	out_q[3] = 1.0f + dot;
	QuatNormalize (out_q);
}

static void BuildOrthoAxis (const float dir[3], float out_ortho[3])
{
	const float cand_x[3] = {1.0f, 0.0f, 0.0f};
	const float cand_z[3] = {0.0f, 0.0f, 1.0f};
	const float *ref = (fabsf (dir[0]) < 0.8f) ? cand_x : cand_z;
	float proj[3];

	Vec3Cross (dir, ref, proj);
	Vec3Normalize (proj, out_ortho, cand_x);
}

static uint64_t FnvMixU32 (uint64_t h, uint32_t v)
{
	h ^= (uint64_t)v;
	return h * 1099511628211ull;
}

uint64_t QR_Rig_ComputeTopologyHash (uint32_t num_vbo_verts, uint32_t num_surfaces,
                                     const qr_rig_surf_slice_t *surfaces)
{
	uint64_t h = 14695981039346656037ull;

	h = FnvMixU32 (h, num_vbo_verts);
	h = FnvMixU32 (h, num_surfaces);
	if (!surfaces)
		return h;

	for (uint32_t s = 0; s < num_surfaces; s++)
	{
		const qr_rig_surf_slice_t *sl = &surfaces[s];
		h = FnvMixU32 (h, sl->first_vert);
		h = FnvMixU32 (h, sl->num_verts);
		h = FnvMixU32 (h, sl->num_indices);
		if (!sl->local_indices)
			continue;
		for (uint32_t k = 0; k < sl->num_indices; k++)
			h = FnvMixU32 (h, sl->local_indices[k]);
	}
	return h;
}

static int StrContainsCI (const char *hay, const char *needle)
{
	size_t nlen;

	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen (needle);
	for (; *hay != '\0'; hay++)
	{
		size_t k = 0;
		while (k < nlen && tolower ((unsigned char)hay[k]) == tolower ((unsigned char)needle[k]))
			k++;
		if (k == nlen)
			return 1;
	}
	return 0;
}

int QR_Rig_IsDeathFrameName (const char *name)
{
	if (!name || !name[0])
		return 0;
	if (StrContainsCI (name, "pain"))
		return 0;
	if (StrContainsCI (name, "death") || StrContainsCI (name, "decap") || StrContainsCI (name, "die") ||
	    StrContainsCI (name, "dth") || StrContainsCI (name, "wrthdt") || StrContainsCI (name, "s_wtdt") ||
	    StrContainsCI (name, "scdead") || StrContainsCI (name, "dead"))
		return 1;
	return 0;
}

static uint8_t DetectSideToken (const char *name)
{
	if (StrContainsCI (name, "_l") || StrContainsCI (name, ".l") || StrContainsCI (name, "left") ||
	    StrContainsCI (name, "l_") || StrContainsCI (name, "arm_l") || StrContainsCI (name, "leg_l"))
		return 1;
	if (StrContainsCI (name, "_r") || StrContainsCI (name, ".r") || StrContainsCI (name, "right") ||
	    StrContainsCI (name, "r_") || StrContainsCI (name, "arm_r") || StrContainsCI (name, "leg_r"))
		return 2;
	return 0;
}

static uint8_t ClassifyBoneNameTag (const char *name)
{
	typedef struct
	{
		const char *keyword;
		uint8_t     tag;
	} bone_kw_rule_t;

	static const bone_kw_rule_t kRules[] = {
		{"head", QR_BONE_HEAD},     {"skull", QR_BONE_HEAD}, {"neck", QR_BONE_HEAD},    {"jaw", QR_BONE_HEAD},
		{"tail", QR_BONE_TAIL},     {"arm", QR_BONE_ARM_L},  {"shoulder", QR_BONE_ARM_L}, {"clav", QR_BONE_ARM_L},
		{"hand", QR_BONE_ARM_L},    {"wrist", QR_BONE_ARM_L}, {"elbow", QR_BONE_ARM_L}, {"leg", QR_BONE_LEG_L},
		{"thigh", QR_BONE_LEG_L},   {"calf", QR_BONE_LEG_L}, {"shin", QR_BONE_LEG_L},   {"knee", QR_BONE_LEG_L},
		{"foot", QR_BONE_LEG_L},    {"ankle", QR_BONE_LEG_L}, {"toe", QR_BONE_LEG_L},   {"pelvis", QR_BONE_ROOT},
		{"hip", QR_BONE_ROOT},      {"root", QR_BONE_ROOT},  {"spine", QR_BONE_SPINE},  {"chest", QR_BONE_SPINE},
		{"torso", QR_BONE_SPINE},   {"waist", QR_BONE_SPINE}, {"back", QR_BONE_SPINE},  {"abdom", QR_BONE_SPINE},
	};
	const uint8_t side = DetectSideToken (name);

	for (size_t i = 0; i < sizeof (kRules) / sizeof (kRules[0]); i++)
	{
		if (!StrContainsCI (name, kRules[i].keyword))
			continue;
		const uint8_t tag = kRules[i].tag;
		if (tag == QR_BONE_ARM_L && side == 2u)
			return QR_BONE_ARM_R;
		if (tag == QR_BONE_LEG_L && side == 2u)
			return QR_BONE_LEG_R;
		return tag;
	}
	return QR_BONE_SPINE;
}

typedef struct
{
	uint32_t vert_count;
	float   *w_sum;
	uint32_t *w_vert_count;
	float   *w_min;
	float   *w_max;
} md5_joint_stats_t;

static void InsertTop4Weight (qr_vert_skin_t *vs, uint8_t bone, float bias)
{
	int   k;
	int   insert_pos = -1;
	float min_w = bias;

	for (k = 0; k < (int)QR_RIG_MAX_WEIGHTS; k++)
	{
		if (vs->weight[k] > 0.0f && vs->bone_idx[k] == bone)
		{
			vs->weight[k] += bias;
			return;
		}
		if (vs->weight[k] == 0.0f && insert_pos < 0)
			insert_pos = k;
	}
	if (insert_pos >= 0)
	{
		vs->bone_idx[insert_pos] = bone;
		vs->weight[insert_pos] = bias;
		return;
	}
	for (k = 0; k < (int)QR_RIG_MAX_WEIGHTS; k++)
	{
		if (vs->weight[k] < min_w)
		{
			min_w = vs->weight[k];
			insert_pos = k;
		}
	}
	if (insert_pos >= 0)
	{
		vs->bone_idx[insert_pos] = bone;
		vs->weight[insert_pos] = bias;
	}
}

static void NormalizeVertSkin (qr_vert_skin_t *vs, md5_joint_stats_t *st)
{
	float sum = 0.0f;

	for (int k = 0; k < (int)QR_RIG_MAX_WEIGHTS; k++)
		sum += vs->weight[k];

	if (sum <= 1e-6f)
	{
		vs->bone_idx[0] = 0;
		vs->weight[0] = 1.0f;
		for (int k = 1; k < (int)QR_RIG_MAX_WEIGHTS; k++)
			vs->weight[k] = 0.0f;
		return;
	}

	const float inv = 1.0f / sum;
	for (int k = 0; k < (int)QR_RIG_MAX_WEIGHTS; k++)
	{
		vs->weight[k] *= inv;
		if (vs->weight[k] <= 0.0f)
			continue;

		const uint32_t b = vs->bone_idx[k];
		st->w_sum[b] += vs->weight[k];
		if (vs->weight[k] < 0.20f)
			continue;

		st->w_vert_count[b]++;
		for (int a = 0; a < 3; a++)
		{
			const size_t idx = (size_t)b * 3u + (size_t)a;
			if (vs->bind_pos[a] < st->w_min[idx])
				st->w_min[idx] = vs->bind_pos[a];
			if (vs->bind_pos[a] > st->w_max[idx])
				st->w_max[idx] = vs->bind_pos[a];
		}
	}
}

static int FillMd5VertexSkins (const qr_md5_build_desc_t *desc, qr_vert_skin_t *skins, md5_joint_stats_t *st)
{
	for (uint32_t j = 0; j < desc->num_joints; j++)
	{
		for (int a = 0; a < 3; a++)
		{
			st->w_min[(size_t)j * 3u + (size_t)a] = 1e30f;
			st->w_max[(size_t)j * 3u + (size_t)a] = -1e30f;
		}
	}

	for (uint32_t s = 0; s < desc->num_surfaces; s++)
	{
		const qr_md5_surf_in_t *surf = &desc->surfaces[s];
		if (surf->first_vert + surf->num_verts > desc->num_vbo_verts)
			return 0;

		for (uint32_t v = 0; v < surf->num_verts; v++)
		{
			const qr_md5_vert_in_t *vin = &surf->verts[v];
			qr_vert_skin_t         *vs = &skins[surf->first_vert + v];
			Vec3Copy (vin->bind_pos, vs->bind_pos);

			if (vin->first_weight + vin->num_weights > surf->num_weights)
				return 0;

			for (uint32_t w = 0; w < vin->num_weights; w++)
			{
				const qr_md5_weight_in_t *mw = &surf->weights[vin->first_weight + w];
				if (mw->joint < desc->num_joints && mw->bias > 0.0f)
					InsertTop4Weight (vs, (uint8_t)mw->joint, mw->bias);
			}
			NormalizeVertSkin (vs, st);
		}
	}
	return 1;
}

static uint32_t QuantCellHash (const float p[3], uint32_t mask)
{
	const int32_t  qx = (int32_t)llroundf (p[0] * 100.0f);
	const int32_t  qy = (int32_t)llroundf (p[1] * 100.0f);
	const int32_t  qz = (int32_t)llroundf (p[2] * 100.0f);
	const uint32_t hx = (uint32_t)qx * 73856093u;
	const uint32_t hy = (uint32_t)qy * 19349663u;
	const uint32_t hz = (uint32_t)qz * 83492791u;
	return (hx ^ hy ^ hz) & mask;
}

static void AccumulateSurfaceFaceNormals (uint32_t num_verts, const qr_md5_surf_in_t *surfaces,
                                          uint32_t num_surfaces, const qr_vert_skin_t *skins, float *accum)
{
	for (uint32_t s = 0; s < num_surfaces; s++)
	{
		const qr_md5_surf_in_t *surf = &surfaces[s];
		for (uint32_t i = 0; i + 2 < surf->num_indices; i += 3)
		{
			const uint32_t i0 = surf->first_vert + surf->local_indices[i + 0];
			const uint32_t i1 = surf->first_vert + surf->local_indices[i + 1];
			const uint32_t i2 = surf->first_vert + surf->local_indices[i + 2];
			float          e1[3], e2[3], n[3];

			if (i0 >= num_verts || i1 >= num_verts || i2 >= num_verts)
				continue;

			Vec3Sub (skins[i1].bind_pos, skins[i0].bind_pos, e1);
			Vec3Sub (skins[i2].bind_pos, skins[i0].bind_pos, e2);
			Vec3Cross (e1, e2, n);
			for (int a = 0; a < 3; a++)
			{
				accum[i0 * 3u + (uint32_t)a] += n[a];
				accum[i1 * 3u + (uint32_t)a] += n[a];
				accum[i2 * 3u + (uint32_t)a] += n[a];
			}
		}
	}
}

static int ComputeSeamWeldedNormals (const qr_md5_build_desc_t *desc, qr_vert_skin_t *skins)
{
	static const float kUp[3] = {0.0f, 0.0f, 1.0f};
	const uint32_t     n = desc->num_vbo_verts;
	uint32_t           pow2 = 64u;
	float             *accum;
	int32_t           *head;
	int32_t           *next;

	while (pow2 < n * 2u)
		pow2 *= 2u;

	accum = (float *)calloc ((size_t)n * 3u, sizeof (float));
	head = (int32_t *)malloc ((size_t)pow2 * sizeof (int32_t));
	next = (int32_t *)malloc ((size_t)n * sizeof (int32_t));
	if (!accum || !head || !next)
	{
		free (accum);
		free (head);
		free (next);
		return 0;
	}

	AccumulateSurfaceFaceNormals (n, desc->surfaces, desc->num_surfaces, skins, accum);
	for (uint32_t i = 0; i < pow2; i++)
		head[i] = -1;

	for (uint32_t i = 0; i < n; i++)
	{
		const uint32_t b = QuantCellHash (skins[i].bind_pos, pow2 - 1u);
		next[i] = head[b];
		head[b] = (int32_t)i;
	}

	for (uint32_t i = 0; i < n; i++)
	{
		const uint32_t b = QuantCellHash (skins[i].bind_pos, pow2 - 1u);
		float          sum[3] = {0.0f, 0.0f, 0.0f};

		for (int32_t cur = head[b]; cur >= 0; cur = next[cur])
		{
			float diff[3];
			Vec3Sub (skins[cur].bind_pos, skins[i].bind_pos, diff);
			if (Vec3LenSq (diff) <= 1e-4f)
			{
				sum[0] += accum[(uint32_t)cur * 3u + 0u];
				sum[1] += accum[(uint32_t)cur * 3u + 1u];
				sum[2] += accum[(uint32_t)cur * 3u + 2u];
			}
		}
		Vec3Normalize (sum, skins[i].bind_normal, kUp);
	}

	free (accum);
	free (head);
	free (next);
	return 1;
}

static float ComputeJointSpan (const md5_joint_stats_t *st, uint32_t j)
{
	if (st->w_vert_count[j] < 2u)
		return 0.0f;

	float ext[3];
	for (int a = 0; a < 3; a++)
	{
		const size_t idx = (size_t)j * 3u + (size_t)a;
		ext[a] = st->w_max[idx] - st->w_min[idx];
	}
	return sqrtf (Vec3LenSq (ext));
}

static int IsExcludedRagdollBoneName (const char *name)
{
	static const char *const kExcluded[] = {
		"gun",     "chainsaw", "sword",  "weapon",  "flame",  "backpack",
		"skirt",   "stomach",  "chunk",  "finger",  "claw",   "toe_",
		"_toe",    "hoof",     "jaw",    "ear_",    "_ear",   "footik",
		"_ik",     "ik_",      "target", "heel",    "hand",   "wrist",
		"foot",    "ankle",    "headside", "face_",
	};

	if (!name || !name[0])
		return 0;
	for (size_t i = 0; i < sizeof (kExcluded) / sizeof (kExcluded[0]); i++)
	{
		if (StrContainsCI (name, kExcluded[i]))
			return 1;
	}
	return 0;
}

static int IsClavicleBoneName (const char *name)
{
	if (!name || !name[0])
		return 0;
	return StrContainsCI (name, "shoulder") || StrContainsCI (name, "clav") || StrContainsCI (name, "collar");
}

static void PruneExcessPhysicalJoints (uint32_t num_j, uint32_t best_j, const float scores[QR_MAX_RIG_BONES],
                                       uint8_t out_keep[QR_MAX_RIG_BONES], uint32_t *io_kept)
{
	while (*io_kept > 32u)
	{
		int   drop_j = -1;
		float low = 1e30f;

		for (uint32_t j = 0; j < num_j; j++)
		{
			if (!out_keep[j] || j == best_j)
				continue;
			if (scores[j] < low)
			{
				low = scores[j];
				drop_j = (int)j;
			}
		}
		if (drop_j < 0)
			break;
		out_keep[drop_j] = 0u;
		(*io_kept)--;
	}
}

static uint32_t EvaluateEligibleJoints (const qr_md5_build_desc_t *desc, const md5_joint_stats_t *st,
                                      uint8_t eligible[QR_MAX_RIG_BONES], float scores[QR_MAX_RIG_BONES])
{
	const uint32_t num_j = desc->num_joints;
	uint32_t       best_j = 0u;
	float          best_score = -1.0f;

	for (uint32_t j = 0; j < num_j; j++)
	{
		const float span = ComputeJointSpan (st, j);
		const int   excl = IsExcludedRagdollBoneName (desc->joints[j].name);
		scores[j] = excl ? -1.0f : (st->w_sum[j] * (span > 1.0f ? span : 1.0f));
		if (!excl && st->w_sum[j] >= 1.5f && st->w_vert_count[j] >= 3u && span >= 2.5f)
			eligible[j] = 1u;
		if (scores[j] > best_score)
		{
			best_score = scores[j];
			best_j = j;
		}
	}
	return best_j;
}

static uint32_t FilterCollapsedClavicles (const qr_md5_build_desc_t *desc, const uint8_t eligible[QR_MAX_RIG_BONES],
                                          uint8_t out_keep[QR_MAX_RIG_BONES])
{
	const uint32_t num_j = desc->num_joints;
	uint8_t        has_child[QR_MAX_RIG_BONES];
	uint32_t       kept = 0u;

	for (uint32_t j = 0; j < QR_MAX_RIG_BONES; j++)
		has_child[j] = 0u;

	for (int j = (int)num_j - 1; j >= 0; j--)
	{
		const int par = desc->joints[j].parent;
		if (par >= 0 && (uint32_t)par < num_j && (eligible[j] || has_child[j]))
			has_child[par] = 1u;
	}
	for (uint32_t j = 0; j < num_j; j++)
	{
		const int collapse_clav = IsClavicleBoneName (desc->joints[j].name) && has_child[j];
		if (eligible[j] && !collapse_clav)
		{
			out_keep[j] = 1u;
			kept++;
		}
	}
	return kept;
}

static int SelectPhysicalJoints (const qr_md5_build_desc_t *desc, const md5_joint_stats_t *st,
                                 uint8_t out_keep[QR_MAX_RIG_BONES])
{
	float    scores[QR_MAX_RIG_BONES];
	uint8_t  eligible[QR_MAX_RIG_BONES];
	uint32_t best_j;
	uint32_t kept;

	for (uint32_t j = 0; j < QR_MAX_RIG_BONES; j++)
	{
		out_keep[j] = 0u;
		eligible[j] = 0u;
	}

	best_j = EvaluateEligibleJoints (desc, st, eligible, scores);
	kept = FilterCollapsedClavicles (desc, eligible, out_keep);
	if (kept == 0u)
	{
		out_keep[best_j] = 1u;
		kept = 1u;
	}
	PruneExcessPhysicalJoints (desc->num_joints, best_j, scores, out_keep, &kept);
	return (int)kept;
}

static void InitBoneFromJoint (qr_bone_t *bone, const qr_md5_joint_in_t *src, int parent_part_idx)
{
	*bone = (qr_bone_t){0};
	if (src->name)
	{
		size_t n = strlen (src->name);
		if (n >= sizeof (bone->name))
			n = sizeof (bone->name) - 1u;
		for (size_t i = 0; i < n; i++)
			bone->name[i] = src->name[i];
	}
	bone->parent = (int16_t)src->parent;
	bone->phys_part = (int16_t)parent_part_idx;
	bone->follow_bone = -1;
	bone->semantic_tag = ClassifyBoneNameTag (bone->name);

	QR_Rig_PosQuatFromMat34 (src->bind_mat12, bone->bind_pos, bone->bind_quat);
	QR_Rig_Mat34InvertRigid (src->bind_mat12, bone->inv_bind_mat);
}

static int FindNearestPhysicalBone (const qr_rig_t *rig, const float mat12[12], int fallback_bone)
{
	const float target[3] = {mat12[3], mat12[7], mat12[11]};
	int         best_b = fallback_bone;
	float       best_d2 = 1e30f;

	for (uint32_t b = 0; b < rig->num_bones; b++)
	{
		float d[3];
		if (rig->bones[b].phys_part < 0)
			continue;
		Vec3Sub (rig->bones[b].bind_pos, target, d);
		const float d2 = Vec3LenSq (d);
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best_b = (int)b;
		}
	}
	return best_b;
}

static int FindDescendantPhysicalBone (const qr_rig_t *rig, uint32_t root_b)
{
	uint8_t is_desc[QR_MAX_RIG_BONES];

	for (uint32_t j = 0; j < rig->num_bones; j++)
		is_desc[j] = 0u;
	is_desc[root_b] = 1u;

	for (uint32_t b = root_b + 1u; b < rig->num_bones; b++)
	{
		const int16_t par = rig->bones[b].parent;
		if (par >= 0 && (uint32_t)par < b && is_desc[par])
		{
			if (rig->bones[b].phys_part >= 0)
				return (int)b;
			is_desc[b] = 1u;
		}
	}
	return -1;
}

static void SetupFollowHierarchy (qr_rig_t *rig, const qr_md5_joint_in_t *joints)
{
	int root_phys_bone = 0;

	for (uint32_t b = 0; b < rig->num_bones; b++)
	{
		if (rig->bones[b].phys_part >= 0)
		{
			root_phys_bone = (int)b;
			break;
		}
	}

	for (uint32_t b = 0; b < rig->num_bones; b++)
	{
		qr_bone_t *bone = &rig->bones[b];
		int        cur = bone->parent;

		if (bone->phys_part >= 0)
		{
			bone->follow_bone = (int16_t)b;
			continue;
		}

		while (cur >= 0 && rig->bones[cur].phys_part < 0)
			cur = rig->bones[cur].parent;

		if (cur < 0)
			cur = FindDescendantPhysicalBone (rig, b);
		if (cur < 0)
			cur = FindNearestPhysicalBone (rig, joints[b].bind_mat12, root_phys_bone);

		bone->follow_bone = (int16_t)cur;
		QR_Rig_Mat34Mul (rig->bones[bone->follow_bone].inv_bind_mat, joints[b].bind_mat12, bone->follow_rel_mat);
	}
}

static float VertDominanceForPartBone (const qr_rig_t *rig, uint8_t b, const qr_vert_skin_t *vs)
{
	float dom = 0.0f;

	for (int k = 0; k < (int)QR_RIG_MAX_WEIGHTS; k++)
	{
		const uint8_t bi = vs->bone_idx[k];
		if (vs->weight[k] > 0.0f && (bi == b || rig->bones[bi].follow_bone == (int16_t)b))
			dom += vs->weight[k];
	}
	return dom;
}

static void FindCapsuleSegmentEnd (const qr_rig_t *rig, uint32_t p, const qr_vert_skin_t *skins,
                                   uint32_t num_verts, float out_end_local[3])
{
	const uint8_t b = rig->parts[p].bone_index;
	float         sum_dir[3] = {0.0f, 0.0f, 0.0f};
	uint32_t      child_count = 0u;

	for (uint32_t c = 0; c < rig->num_parts; c++)
	{
		if (c != p && rig->parts[c].parent_part == (int16_t)p)
		{
			float rel[3];
			TransformPointMat34 (rig->bones[b].inv_bind_mat, rig->bones[rig->parts[c].bone_index].bind_pos, rel);
			sum_dir[0] += rel[0];
			sum_dir[1] += rel[1];
			sum_dir[2] += rel[2];
			child_count++;
		}
	}

	if (child_count > 0u)
	{
		out_end_local[0] = sum_dir[0] / (float)child_count;
		out_end_local[1] = sum_dir[1] / (float)child_count;
		out_end_local[2] = sum_dir[2] / (float)child_count;
		if (Vec3LenSq (out_end_local) >= 4.0f)
			return;
	}

	float max_proj_pos[3] = {0.0f, 0.0f, 6.0f};
	float max_d2 = 0.0f;

	for (uint32_t v = 0; v < num_verts; v++)
	{
		if (VertDominanceForPartBone (rig, b, &skins[v]) < 0.25f)
			continue;

		float loc[3];
		TransformPointMat34 (rig->bones[b].inv_bind_mat, skins[v].bind_pos, loc);
		const float d2 = Vec3LenSq (loc);
		if (d2 > max_d2)
		{
			max_d2 = d2;
			Vec3Copy (loc, max_proj_pos);
		}
	}
	Vec3Copy (max_proj_pos, out_end_local);
}

static int CmpFloatAsc (const void *a, const void *b)
{
	const float fa = *(const float *)a;
	const float fb = *(const float *)b;
	return (fa > fb) - (fa < fb);
}

static float ComputePercentilePerpRadius (const qr_rig_t *rig, uint8_t b, const float seg_dir[3],
                                        const qr_vert_skin_t *skins, uint32_t num_verts)
{
	float    dists[512];
	uint32_t count = 0u;
	uint32_t step = (num_verts > 512u) ? (num_verts / 512u) : 1u;

	for (uint32_t v = 0; v < num_verts && count < 512u; v += step)
	{
		if (VertDominanceForPartBone (rig, b, &skins[v]) < 0.25f)
			continue;

		float loc[3];
		TransformPointMat34 (rig->bones[b].inv_bind_mat, skins[v].bind_pos, loc);
		const float along = Vec3Dot (loc, seg_dir);
		const float perp[3] = {
			loc[0] - along * seg_dir[0],
			loc[1] - along * seg_dir[1],
			loc[2] - along * seg_dir[2],
		};
		dists[count++] = sqrtf (Vec3LenSq (perp));
	}

	if (count < 3u)
		return 3.5f;

	qsort (dists, count, sizeof (float), CmpFloatAsc);
	return dists[(count * 80u) / 100u];
}

static void FitPartCapsule (qr_rig_t *rig, uint32_t p, const qr_vert_skin_t *skins, uint32_t num_verts)
{
	static const float kPlusY[3] = {0.0f, 1.0f, 0.0f};
	static const float kPlusZ[3] = {0.0f, 0.0f, 1.0f};
	qr_phys_part_t    *part = &rig->parts[p];
	const qr_bone_t   *bone = &rig->bones[part->bone_index];
	float              end_local[3];
	float              seg_dir[3];
	float              seg_len;
	float              perp_r;

	FindCapsuleSegmentEnd (rig, p, skins, num_verts, end_local);
	seg_len = Vec3Normalize (end_local, seg_dir, kPlusZ);
	if (seg_len < 2.0f)
		seg_len = 2.0f;

	perp_r = ComputePercentilePerpRadius (rig, part->bone_index, seg_dir, skins, num_verts);
	part->radius = ClampF (perp_r * 0.85f, 1.5f, 16.0f);
	part->half_height = ClampF (0.5f * seg_len - 0.35f * part->radius, 0.25f, 0.65f * seg_len);
	part->shape_offset[0] = 0.5f * seg_len * seg_dir[0];
	part->shape_offset[1] = 0.5f * seg_len * seg_dir[1];
	part->shape_offset[2] = 0.5f * seg_len * seg_dir[2];

	QuatFromTwoUnitVecs (kPlusY, seg_dir, part->shape_quat);

	Vec3Copy (bone->bind_pos, part->pivot_model);
	QR_Rig_QuatRotateVec (bone->bind_quat, seg_dir, part->twist_axis_model);
	Vec3Normalize (part->twist_axis_model, part->twist_axis_model, kPlusZ);
	BuildOrthoAxis (part->twist_axis_model, part->plane_axis_model);
	Vec3Copy (part->twist_axis_model, part->parent_twist_axis_model);
	Vec3Copy (part->plane_axis_model, part->parent_plane_axis_model);

	Vec3Copy (seg_dir, part->cut_plane_normal_bone);
	part->cut_plane_pos_bone[0] = 0.10f * seg_len * seg_dir[0];
	part->cut_plane_pos_bone[1] = 0.10f * seg_len * seg_dir[1];
	part->cut_plane_pos_bone[2] = 0.10f * seg_len * seg_dir[2];
}

typedef enum
{
	QR_JROLE_SPINE = 0,
	QR_JROLE_NECK,
	QR_JROLE_SHOULDER,
	QR_JROLE_HINGE,
	QR_JROLE_HIP,
	QR_JROLE_TAIL
} qr_joint_role_t;

static qr_joint_role_t ClassifyJointRole (const char *name)
{
	typedef struct
	{
		const char     *keyword;
		qr_joint_role_t role;
	} role_rule_t;

	static const role_rule_t kRules[] = {
		{"lower_arm", QR_JROLE_HINGE}, {"lowerarm", QR_JROLE_HINGE},  {"forearm", QR_JROLE_HINGE},
		{"elbow", QR_JROLE_HINGE},     {"lower_leg", QR_JROLE_HINGE}, {"lowerleg", QR_JROLE_HINGE},
		{"calf", QR_JROLE_HINGE},      {"shin", QR_JROLE_HINGE},      {"knee", QR_JROLE_HINGE},
		{"frontmid", QR_JROLE_HINGE},  {"rearmid", QR_JROLE_HINGE},   {"leg_2", QR_JROLE_HINGE},
		{"upper_arm", QR_JROLE_SHOULDER}, {"upperarm", QR_JROLE_SHOULDER}, {"fronthigh", QR_JROLE_SHOULDER},
		{"arm", QR_JROLE_SHOULDER},    {"upper_leg", QR_JROLE_HIP},   {"upperleg", QR_JROLE_HIP},
		{"thigh", QR_JROLE_HIP},       {"rearhigh", QR_JROLE_HIP},    {"leg_1", QR_JROLE_HIP},
		{"leg", QR_JROLE_HIP},         {"neck", QR_JROLE_NECK},       {"head", QR_JROLE_NECK},
		{"skull", QR_JROLE_NECK},      {"face", QR_JROLE_NECK},       {"tail", QR_JROLE_TAIL},
		{"tentacle", QR_JROLE_TAIL},
	};

	for (size_t i = 0; i < sizeof (kRules) / sizeof (kRules[0]); i++)
	{
		if (StrContainsCI (name, kRules[i].keyword))
			return kRules[i].role;
	}
	return QR_JROLE_SPINE;
}

static void ApplyRoleJointParams (qr_phys_part_t *part, qr_joint_role_t role)
{
	typedef struct
	{
		float normal_deg;
		float plane_deg;
		float twist_deg;
		float friction_nm;
	} role_limits_t;

	static const role_limits_t kLimits[] = {
		{13.0f, 11.0f, 7.0f, 22.0f},  /* QR_JROLE_SPINE */
		{20.0f, 16.0f, 15.0f, 5.5f},  /* QR_JROLE_NECK */
		{32.0f, 24.0f, 12.0f, 6.5f},  /* QR_JROLE_SHOULDER */
		{28.0f, 6.0f, 5.0f, 4.5f},    /* QR_JROLE_HINGE */
		{28.0f, 16.0f, 10.0f, 10.5f}, /* QR_JROLE_HIP */
		{18.0f, 18.0f, 8.0f, 3.5f},   /* QR_JROLE_TAIL */
	};
	const float deg = kRigPi / 180.0f;
	const role_limits_t *lim = &kLimits[(size_t)role];

	part->normal_half_cone_rad = lim->normal_deg * deg;
	part->plane_half_cone_rad = lim->plane_deg * deg;
	part->twist_min_rad = -lim->twist_deg * deg;
	part->twist_max_rad = lim->twist_deg * deg;
	part->max_friction_torque = lim->friction_nm;
}

static void ComputeMeanRelDelta (const qr_rig_t *rig, const qr_phys_part_t *part, float out_delta_local[4])
{
	const uint8_t b = part->bone_index;
	const uint8_t pb = rig->parts[part->parent_part].bone_index;
	float         q_pb_conj[4], q_bind_rel[4], q_bind_rel_conj[4];
	float         sum_q[4] = {0.0f, 0.0f, 0.0f, 0.0f};

	QuatConj (rig->bones[pb].bind_quat, q_pb_conj);
	QR_Rig_QuatMul (q_pb_conj, rig->bones[b].bind_quat, q_bind_rel);
	QuatConj (q_bind_rel, q_bind_rel_conj);

	for (uint32_t f = 0; f < rig->num_poses; f++)
	{
		const qr_pose_bone_t *pb_pose = &rig->anim_poses[(size_t)f * rig->num_bones + pb];
		const qr_pose_bone_t *b_pose = &rig->anim_poses[(size_t)f * rig->num_bones + b];
		float                 q_p_conj[4], q_cur_rel[4];
		float                 sign = 1.0f;

		QuatConj (pb_pose->quat, q_p_conj);
		QR_Rig_QuatMul (q_p_conj, b_pose->quat, q_cur_rel);
		if (q_cur_rel[0] * q_bind_rel[0] + q_cur_rel[1] * q_bind_rel[1] +
		        q_cur_rel[2] * q_bind_rel[2] + q_cur_rel[3] * q_bind_rel[3] <
		    0.0f)
			sign = -1.0f;
		for (int c = 0; c < 4; c++)
			sum_q[c] += sign * q_cur_rel[c];
	}

	QuatNormalize (sum_q);
	QR_Rig_QuatMul (q_bind_rel_conj, sum_q, out_delta_local);
	if (out_delta_local[3] < 0.0f)
	{
		for (int c = 0; c < 4; c++)
			out_delta_local[c] = -out_delta_local[c];
	}
}

static void OrthogonalizeAgainst (const float axis[3], const float raw[3], float out_ortho[3])
{
	const float d = Vec3Dot (raw, axis);
	const float perp[3] = {raw[0] - d * axis[0], raw[1] - d * axis[1], raw[2] - d * axis[2]};

	if (Vec3LenSq (perp) > 1e-6f)
		Vec3Normalize (perp, out_ortho, perp);
	else
		BuildOrthoAxis (axis, out_ortho);
}

static void ApplyClampedBiasToAxes (qr_phys_part_t *part, const qr_bone_t *bone, const float q_delta_local[4],
                                    qr_joint_role_t role)
{
	static const float kFallbackAxis[3] = {0.0f, 1.0f, 0.0f};
	const float        w = ClampF (q_delta_local[3], -1.0f, 1.0f);
	const float        raw_angle = 2.0f * acosf (fabsf (w));
	const float        max_bias = ((role == QR_JROLE_HINGE) ? 18.0f : 8.0f) * (kRigPi / 180.0f);

	if (raw_angle <= 1e-4f)
		return;

	float axis_local[3], axis_model[3];
	Vec3Normalize (q_delta_local, axis_local, kFallbackAxis);
	QR_Rig_QuatRotateVec (bone->bind_quat, axis_local, axis_model);
	Vec3Normalize (axis_model, axis_model, kFallbackAxis);

	if (role == QR_JROLE_HINGE)
		OrthogonalizeAgainst (part->twist_axis_model, axis_model, part->plane_axis_model);

	const float clamped = ClampF (raw_angle, 0.0f, max_bias);
	const float half = 0.5f * clamped;
	const float s = sinf (half);
	const float q_bias[4] = {axis_model[0] * s, axis_model[1] * s, axis_model[2] * s, cosf (half)};

	QR_Rig_QuatRotateVec (q_bias, part->twist_axis_model, part->parent_twist_axis_model);
	Vec3Normalize (part->parent_twist_axis_model, part->parent_twist_axis_model, part->twist_axis_model);
	QR_Rig_QuatRotateVec (q_bias, part->plane_axis_model, part->parent_plane_axis_model);
	OrthogonalizeAgainst (part->parent_twist_axis_model, part->parent_plane_axis_model, part->parent_plane_axis_model);
}

static void EstimatePartLimitsFromPoses (qr_rig_t *rig, uint32_t p)
{
	qr_phys_part_t       *part = &rig->parts[p];
	const qr_bone_t      *bone = &rig->bones[part->bone_index];
	const qr_joint_role_t role = ClassifyJointRole (bone->name);
	float                 q_delta_local[4];

	ApplyRoleJointParams (part, role);
	if (part->parent_part < 0)
	{
		part->max_friction_torque = 0.0f;
		return;
	}

	ComputeMeanRelDelta (rig, part, q_delta_local);
	ApplyClampedBiasToAxes (part, bone, q_delta_local, role);
}

static uint8_t IsPartSeverableLimb (const qr_rig_t *rig, const qr_phys_part_t *part)
{
	if (part->parent_part < 0)
		return 0u;
	const uint8_t tag = rig->bones[part->bone_index].semantic_tag;
	const uint8_t ptag = rig->bones[rig->parts[part->parent_part].bone_index].semantic_tag;
	const int     is_limb = (tag >= QR_BONE_HEAD && tag <= QR_BONE_TAIL);
	const int     parent_torso = (ptag == QR_BONE_ROOT || ptag == QR_BONE_SPINE);
	return (is_limb && parent_torso) ? 1u : 0u;
}

static void PropagatePartSubtreeMasks (qr_rig_t *rig, float inv_sum_mass)
{
	for (uint32_t p = 0; p < rig->num_parts; p++)
	{
		rig->parts[p].mass_fraction *= inv_sum_mass;
		rig->parts[p].subtree_part_mask = (p < 64u) ? (1ull << p) : 0ull;
	}

	for (int p = (int)rig->num_parts - 1; p >= 0; p--)
	{
		const int16_t par = rig->parts[p].parent_part;
		if (par >= 0 && (uint32_t)par < rig->num_parts)
			rig->parts[par].subtree_part_mask |= rig->parts[p].subtree_part_mask;
	}
}

static void AssignPartMassesAndSubtrees (qr_rig_t *rig, const md5_joint_stats_t *st)
{
	float sum_mass = 0.0f;

	for (uint32_t p = 0; p < rig->num_parts; p++)
	{
		qr_phys_part_t  *part = &rig->parts[p];
		const qr_bone_t *bone = &rig->bones[part->bone_index];
		const float      w = st->w_sum[part->bone_index];
		const float      vol = part->radius * part->radius * (part->half_height * 2.0f + part->radius);
		float            m = (vol > 0.1f ? sqrtf (vol) : 1.0f) + 0.05f * w;

		if (part->parent_part < 0 || bone->semantic_tag == QR_BONE_ROOT || bone->semantic_tag == QR_BONE_SPINE)
			m *= 1.6f;

		part->mass_fraction = m;
		if (part->parent_part < 0)
			part->max_friction_torque = 0.0f;
		part->severable = IsPartSeverableLimb (rig, part);
		sum_mass += m;
	}

	PropagatePartSubtreeMasks (rig, (sum_mass > 1e-6f) ? (1.0f / sum_mass) : 1.0f);
}

static void PopulatePoseArray (qr_rig_t *rig, const qr_md5_build_desc_t *desc)
{
	for (uint32_t f = 0; f < desc->num_poses; f++)
	{
		for (uint32_t b = 0; b < desc->num_joints; b++)
		{
			qr_pose_bone_t *dst = &rig->anim_poses[(size_t)f * rig->num_bones + b];
			const float    *mat = (desc->pose_mats12 != NULL)
			                          ? (desc->pose_mats12 + ((size_t)f * desc->num_joints + b) * 12u)
			                          : desc->joints[b].bind_mat12;
			QR_Rig_PosQuatFromMat34 (mat, dst->pos, dst->quat);
		}
		if (desc->pose_names && desc->pose_names[f])
			rig->pose_is_death[f] = (uint8_t)QR_Rig_IsDeathFrameName (desc->pose_names[f]);
	}
}

static void FreeMd5JointStats (md5_joint_stats_t *st)
{
	free (st->w_sum);
	free (st->w_vert_count);
	free (st->w_min);
	free (st->w_max);
}

static int AllocMd5BuildBuffers (const qr_md5_build_desc_t *desc, md5_joint_stats_t *st, qr_rig_t **out_rig)
{
	qr_rig_t *rig = (qr_rig_t *)calloc (1, sizeof (qr_rig_t));

	st->vert_count = desc->num_vbo_verts;
	st->w_sum = (float *)calloc (desc->num_joints, sizeof (float));
	st->w_vert_count = (uint32_t *)calloc (desc->num_joints, sizeof (uint32_t));
	st->w_min = (float *)calloc ((size_t)desc->num_joints * 3u, sizeof (float));
	st->w_max = (float *)calloc ((size_t)desc->num_joints * 3u, sizeof (float));
	*out_rig = rig;
	if (!rig || !st->w_sum || !st->w_vert_count || !st->w_min || !st->w_max)
		return 0;

	rig->num_bones = desc->num_joints;
	rig->num_vbo_verts = desc->num_vbo_verts;
	rig->num_poses = desc->num_poses;
	rig->bones = (qr_bone_t *)calloc (rig->num_bones, sizeof (qr_bone_t));
	rig->vert_skins = (qr_vert_skin_t *)calloc (rig->num_vbo_verts, sizeof (qr_vert_skin_t));
	rig->anim_poses = (qr_pose_bone_t *)calloc ((size_t)rig->num_poses * rig->num_bones, sizeof (qr_pose_bone_t));
	rig->pose_is_death = (uint8_t *)calloc (rig->num_poses, sizeof (uint8_t));
	return (rig->bones && rig->vert_skins && rig->anim_poses && rig->pose_is_death) ? 1 : 0;
}

static uint64_t ComputeMd5TopologyHash (const qr_md5_build_desc_t *desc)
{
	qr_rig_surf_slice_t slices[256];

	for (uint32_t s = 0; s < desc->num_surfaces; s++)
	{
		slices[s].first_vert = desc->surfaces[s].first_vert;
		slices[s].num_verts = desc->surfaces[s].num_verts;
		slices[s].num_indices = desc->surfaces[s].num_indices;
		slices[s].local_indices = desc->surfaces[s].local_indices;
	}
	return QR_Rig_ComputeTopologyHash (desc->num_vbo_verts, desc->num_surfaces, slices);
}

static void PopulateRigBonesAndParts (qr_rig_t *rig, const qr_md5_build_desc_t *desc, const uint8_t keep[QR_MAX_RIG_BONES])
{
	uint32_t p_idx = 0u;

	for (uint32_t b = 0; b < desc->num_joints; b++)
	{
		const int part_id = keep[b] ? (int)p_idx++ : -1;
		InitBoneFromJoint (&rig->bones[b], &desc->joints[b], part_id);
		if (part_id >= 0)
		{
			int anc = desc->joints[b].parent;
			while (anc >= 0 && rig->bones[anc].phys_part < 0)
				anc = desc->joints[anc].parent;
			rig->parts[part_id].bone_index = (uint8_t)b;
			rig->parts[part_id].parent_part =
				(anc >= 0) ? rig->bones[anc].phys_part : ((part_id > 0) ? 0 : -1);
		}
	}
	if (rig->num_parts > 0u)
		rig->bones[rig->parts[0].bone_index].semantic_tag = QR_BONE_ROOT;
}

qr_rig_t *QR_Rig_BuildFromMD5 (const qr_md5_build_desc_t *desc)
{
	uint8_t           keep[QR_MAX_RIG_BONES];
	md5_joint_stats_t st = {0};
	qr_rig_t         *rig = NULL;

	if (!desc || desc->num_joints == 0 || desc->num_joints > QR_MAX_RIG_BONES ||
	    desc->num_surfaces == 0 || desc->num_surfaces > 256 || desc->num_vbo_verts == 0 || desc->num_poses == 0)
		return NULL;

	if (!AllocMd5BuildBuffers (desc, &st, &rig) ||
	    !FillMd5VertexSkins (desc, rig->vert_skins, &st) ||
	    !ComputeSeamWeldedNormals (desc, rig->vert_skins))
	{
		FreeMd5JointStats (&st);
		QR_Rig_Free (rig);
		return NULL;
	}

	rig->mesh_topology_hash = ComputeMd5TopologyHash (desc);
	rig->num_parts = (uint32_t)SelectPhysicalJoints (desc, &st, keep);
	rig->parts = (qr_phys_part_t *)calloc (rig->num_parts, sizeof (qr_phys_part_t));
	if (!rig->parts)
	{
		FreeMd5JointStats (&st);
		QR_Rig_Free (rig);
		return NULL;
	}

	PopulateRigBonesAndParts (rig, desc, keep);
	SetupFollowHierarchy (rig, desc->joints);
	PopulatePoseArray (rig, desc);

	for (uint32_t p = 0; p < rig->num_parts; p++)
	{
		FitPartCapsule (rig, p, rig->vert_skins, rig->num_vbo_verts);
		EstimatePartLimitsFromPoses (rig, p);
	}
	AssignPartMassesAndSubtrees (rig, &st);

	FreeMd5JointStats (&st);
	return rig;
}

void QR_Rig_Free (qr_rig_t *rig)
{
	if (!rig)
		return;
	if (rig->physics_cache && rig->free_physics_cache)
		rig->free_physics_cache (rig->physics_cache);
	free (rig->bones);
	free (rig->parts);
	free (rig->vert_skins);
	free (rig->anim_poses);
	free (rig->pose_is_death);
	free (rig);
}

static void WriteBytes (uint8_t *dst, size_t *off, const void *src, size_t len)
{
	const uint8_t *s = (const uint8_t *)src;
	uint8_t       *d = dst + *off;
	for (size_t i = 0; i < len; i++)
		d[i] = s[i];
	*off += len;
}

static int ReadBytes (const uint8_t *src, size_t total, size_t *off, void *dst, size_t len)
{
	if (len > total - *off)
		return 0;
	const uint8_t *s = src + *off;
	uint8_t       *d = (uint8_t *)dst;
	for (size_t i = 0; i < len; i++)
		d[i] = s[i];
	*off += len;
	return 1;
}

int QR_Rig_Serialize (const qr_rig_t *rig, uint8_t **out_buf, size_t *out_size)
{
	uint32_t magic = QR_RIG_MAGIC;
	uint32_t version = QR_RIG_VERSION;
	size_t   total;
	size_t   off = 0u;
	uint8_t *buf;

	if (!rig || !out_buf || !out_size)
		return 0;

	total = 32u +
	        (size_t)rig->num_bones * sizeof (qr_bone_t) +
	        (size_t)rig->num_parts * sizeof (qr_phys_part_t) +
	        (size_t)rig->num_vbo_verts * sizeof (qr_vert_skin_t) +
	        (size_t)rig->num_poses * rig->num_bones * sizeof (qr_pose_bone_t) +
	        (size_t)rig->num_poses * sizeof (uint8_t);

	buf = (uint8_t *)malloc (total);
	if (!buf)
		return 0;

	WriteBytes (buf, &off, &magic, sizeof (magic));
	WriteBytes (buf, &off, &version, sizeof (version));
	WriteBytes (buf, &off, &rig->mesh_topology_hash, sizeof (rig->mesh_topology_hash));
	WriteBytes (buf, &off, &rig->num_bones, sizeof (rig->num_bones));
	WriteBytes (buf, &off, &rig->num_parts, sizeof (rig->num_parts));
	WriteBytes (buf, &off, &rig->num_vbo_verts, sizeof (rig->num_vbo_verts));
	WriteBytes (buf, &off, &rig->num_poses, sizeof (rig->num_poses));
	WriteBytes (buf, &off, rig->bones, (size_t)rig->num_bones * sizeof (qr_bone_t));
	WriteBytes (buf, &off, rig->parts, (size_t)rig->num_parts * sizeof (qr_phys_part_t));
	WriteBytes (buf, &off, rig->vert_skins, (size_t)rig->num_vbo_verts * sizeof (qr_vert_skin_t));
	WriteBytes (buf, &off, rig->anim_poses, (size_t)rig->num_poses * rig->num_bones * sizeof (qr_pose_bone_t));
	WriteBytes (buf, &off, rig->pose_is_death, (size_t)rig->num_poses * sizeof (uint8_t));

	*out_buf = buf;
	*out_size = off;
	return 1;
}

void QR_Rig_FreeBuffer (void *buf)
{
	free (buf);
}

static int ReadQrigHeader (const uint8_t *buf, size_t size, size_t *off, uint64_t *out_topo, uint32_t dims[4])
{
	uint32_t magic = 0u, version = 0u;

	if (!buf || size < 32u)
		return 0;
	if (!ReadBytes (buf, size, off, &magic, 4u) || !ReadBytes (buf, size, off, &version, 4u) ||
	    !ReadBytes (buf, size, off, out_topo, 8u) || !ReadBytes (buf, size, off, &dims[0], 4u))
		return 0;
	if (!ReadBytes (buf, size, off, &dims[1], 4u) || !ReadBytes (buf, size, off, &dims[2], 4u) ||
	    !ReadBytes (buf, size, off, &dims[3], 4u))
		return 0;
	return (magic == QR_RIG_MAGIC && version == QR_RIG_VERSION) ? 1 : 0;
}

static int ValidateQrigDimensions (uint64_t topo, const uint32_t dims[4], uint64_t expected_hash, uint32_t expected_verts)
{
	if (expected_hash != 0ull && topo != expected_hash)
		return 0;
	if (expected_verts != 0u && dims[2] != expected_verts)
		return 0;
	return (dims[0] > 0u && dims[0] <= QR_MAX_RIG_BONES && dims[1] > 0u && dims[1] <= QR_MAX_RIG_PARTS &&
	        dims[2] > 0u && dims[3] > 0u)
	           ? 1
	           : 0;
}

static int ReadQrigPayload (const uint8_t *buf, size_t size, size_t *off, qr_rig_t *rig)
{
	const size_t n_poses_bones = (size_t)rig->num_poses * rig->num_bones;

	rig->bones = (qr_bone_t *)calloc (rig->num_bones, sizeof (qr_bone_t));
	rig->parts = (qr_phys_part_t *)calloc (rig->num_parts, sizeof (qr_phys_part_t));
	rig->vert_skins = (qr_vert_skin_t *)calloc (rig->num_vbo_verts, sizeof (qr_vert_skin_t));
	rig->anim_poses = (qr_pose_bone_t *)calloc (n_poses_bones, sizeof (qr_pose_bone_t));
	rig->pose_is_death = (uint8_t *)calloc (rig->num_poses, sizeof (uint8_t));
	if (!rig->bones || !rig->parts || !rig->vert_skins || !rig->anim_poses || !rig->pose_is_death)
		return 0;

	if (!ReadBytes (buf, size, off, rig->bones, (size_t)rig->num_bones * sizeof (qr_bone_t)) ||
	    !ReadBytes (buf, size, off, rig->parts, (size_t)rig->num_parts * sizeof (qr_phys_part_t)) ||
	    !ReadBytes (buf, size, off, rig->vert_skins, (size_t)rig->num_vbo_verts * sizeof (qr_vert_skin_t)))
		return 0;
	return (ReadBytes (buf, size, off, rig->anim_poses, n_poses_bones * sizeof (qr_pose_bone_t)) &&
	        ReadBytes (buf, size, off, rig->pose_is_death, (size_t)rig->num_poses * sizeof (uint8_t)))
	           ? 1
	           : 0;
}

qr_rig_t *QR_Rig_Deserialize (const uint8_t *buf, size_t size, uint64_t expected_topology_hash,
                              uint32_t expected_vbo_verts)
{
	uint64_t  topo = 0ull;
	uint32_t  dims[4] = {0u, 0u, 0u, 0u};
	size_t    off = 0u;
	qr_rig_t *rig = NULL;

	if (!ReadQrigHeader (buf, size, &off, &topo, dims) ||
	    !ValidateQrigDimensions (topo, dims, expected_topology_hash, expected_vbo_verts))
		return NULL;

	rig = (qr_rig_t *)calloc (1, sizeof (qr_rig_t));
	if (!rig)
		return NULL;

	rig->mesh_topology_hash = topo;
	rig->num_bones = dims[0];
	rig->num_parts = dims[1];
	rig->num_vbo_verts = dims[2];
	rig->num_poses = dims[3];

	if (!ReadQrigPayload (buf, size, &off, rig))
	{
		QR_Rig_Free (rig);
		return NULL;
	}
	return rig;
}
