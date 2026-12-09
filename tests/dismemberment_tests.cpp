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

#include <qray/dismember_preset.h>
#include <qray/mesh_cut.h>
#include "qr_monster_rules.h"
#include "qr_physics.h"
#include <qray/rig.h>

extern "C" {
#include "qr_qcvm_guard.h"

struct qcvm_s
{
	int id;
};

static qcvm_t *g_mock_active_vm = nullptr;
static bool    g_mock_illegal_switch = false;
static int     g_mock_switch_calls = 0;

static void MockSwitchQcvm (qcvm_t *nvm)
{
	g_mock_switch_calls++;
	if (g_mock_active_vm != nullptr && nvm != nullptr)
		g_mock_illegal_switch = true;
	g_mock_active_vm = nvm;
}
}

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unordered_map>
#include <vector>

namespace
{

int g_failures = 0;

void Check (bool condition, const char *message)
{
	if (!condition)
	{
		std::cerr << "FAIL: " << message << "\n";
		g_failures++;
	}
}

struct BoxMeshSpec
{
	float    minp[3];
	float    maxp[3];
	uint32_t bone;
};

struct HumanoidFixture
{
	qr_rig_t                *rig = nullptr;
	std::vector<QrVertex>    tpl_verts;
	std::vector<uint32_t>    indices;
	qr_cut_surf_in_t         surf_slice {};
	std::vector<uint32_t>    arm_r_indices;
};

void AppendTriBox (const BoxMeshSpec &b, std::vector<qr_md5_vert_in_t> &verts,
                   std::vector<qr_md5_weight_in_t> &weights, std::vector<uint32_t> &indices)
{
	const float p[8][3] = {
		{b.minp[0], b.minp[1], b.minp[2]}, {b.maxp[0], b.minp[1], b.minp[2]},
		{b.maxp[0], b.maxp[1], b.minp[2]}, {b.minp[0], b.maxp[1], b.minp[2]},
		{b.minp[0], b.minp[1], b.maxp[2]}, {b.maxp[0], b.minp[1], b.maxp[2]},
		{b.maxp[0], b.maxp[1], b.maxp[2]}, {b.minp[0], b.maxp[1], b.maxp[2]},
	};
	const uint32_t base = static_cast<uint32_t> (verts.size ());
	for (const auto &pt : p)
	{
		qr_md5_vert_in_t v {};
		v.first_weight = static_cast<uint32_t> (weights.size ());
		v.num_weights = 1u;
		v.bind_pos[0] = pt[0];
		v.bind_pos[1] = pt[1];
		v.bind_pos[2] = pt[2];
		verts.push_back (v);
		weights.push_back ({b.bone, 1.0f});
	}
	const uint32_t f[12][3] = {
		{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7},
		{0, 1, 5}, {0, 5, 4}, {3, 7, 6}, {3, 6, 2},
		{0, 4, 7}, {0, 7, 3}, {1, 2, 6}, {1, 6, 5},
	};
	for (const auto &tri : f)
	{
		indices.push_back (base + tri[0]);
		indices.push_back (base + tri[1]);
		indices.push_back (base + tri[2]);
	}
}

void AppendOctagonalPrism (uint32_t bone, float start_p[3], float axis[3], float len, float r,
                           std::vector<qr_md5_vert_in_t> &verts, std::vector<qr_md5_weight_in_t> &weights,
                           std::vector<uint32_t> &indices)
{
	float u[3] {}, v[3] {};
	if (std::fabs (axis[2]) < 0.9f)
	{
		u[0] = -axis[1];
		u[1] = axis[0];
	}
	else
	{
		u[0] = 1.0f;
	}
	const float ul = std::sqrt (u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
	for (int k = 0; k < 3; k++)
		u[k] /= ul;
	v[0] = axis[1] * u[2] - axis[2] * u[1];
	v[1] = axis[2] * u[0] - axis[0] * u[2];
	v[2] = axis[0] * u[1] - axis[1] * u[0];

	constexpr int  kSides = 8;
	const uint32_t b0 = static_cast<uint32_t> (verts.size ());
	for (int ring = 0; ring < 2; ring++)
	{
		const float d = (ring == 0) ? -2.0f : len;
		for (int i = 0; i < kSides; i++)
		{
			const float ang = static_cast<float> (i) * (6.2831853f / static_cast<float> (kSides));
			const float c = std::cos (ang) * r;
			const float s = std::sin (ang) * r;
			qr_md5_vert_in_t mv {};
			mv.first_weight = static_cast<uint32_t> (weights.size ());
			mv.num_weights = 1u;
			for (int k = 0; k < 3; k++)
				mv.bind_pos[k] = start_p[k] + axis[k] * d + u[k] * c + v[k] * s;
			verts.push_back (mv);
			weights.push_back ({bone, 1.0f});
		}
	}
	for (int i = 0; i < kSides; i++)
	{
		const uint32_t i0 = b0 + static_cast<uint32_t> (i);
		const uint32_t i1 = b0 + static_cast<uint32_t> ((i + 1) % kSides);
		const uint32_t j0 = i0 + kSides;
		const uint32_t j1 = i1 + kSides;
		indices.push_back (i0);
		indices.push_back (i1);
		indices.push_back (j1);
		indices.push_back (i0);
		indices.push_back (j1);
		indices.push_back (j0);
	}
	for (int i = 1; i + 1 < kSides; i++)
	{
		indices.push_back (b0);
		indices.push_back (b0 + static_cast<uint32_t> (i + 1));
		indices.push_back (b0 + static_cast<uint32_t> (i));
		indices.push_back (b0 + kSides);
		indices.push_back (b0 + kSides + static_cast<uint32_t> (i));
		indices.push_back (b0 + kSides + static_cast<uint32_t> (i + 1));
	}
}

void BuildHumanoidFixture (HumanoidFixture &fx)
{
	static const char *const kNames[7] = {"pelvis", "torso", "head", "arm_l", "arm_r", "leg_l", "leg_r"};
	static const int         kParents[7] = {-1, 0, 1, 1, 1, 0, 0};
	static const float       kPos[7][3] = {
		{0.0f, 0.0f, 24.0f},  {0.0f, 0.0f, 36.0f},  {0.0f, 0.0f, 48.0f},
		{0.0f, 8.0f, 42.0f},  {0.0f, -8.0f, 42.0f}, {0.0f, 5.0f, 22.0f},
		{0.0f, -5.0f, 22.0f},
	};
	const float        q_id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	float              bmats[7 * 12] {};
	qr_md5_joint_in_t  joints[7] {};
	for (int j = 0; j < 7; j++)
	{
		QR_Rig_Mat34FromPosQuat (kPos[j], q_id, bmats + j * 12);
		joints[j] = {kNames[j], kParents[j], bmats + j * 12};
	}

	std::vector<qr_md5_vert_in_t>   verts;
	std::vector<qr_md5_weight_in_t> weights;
	AppendTriBox ({{-5.0f, -6.0f, 21.0f}, {5.0f, 6.0f, 34.0f}, 0u}, verts, weights, fx.indices);
	AppendTriBox ({{-5.0f, -7.0f, 33.0f}, {5.0f, 7.0f, 46.0f}, 1u}, verts, weights, fx.indices);

	float head_p[3] = {0.0f, 0.0f, 48.0f}, head_a[3] = {0.0f, 0.0f, 1.0f};
	float arml_p[3] = {0.0f, 8.0f, 42.0f}, arml_a[3] = {0.0f, 1.0f, 0.0f};
	float armr_p[3] = {0.0f, -8.0f, 42.0f}, armr_a[3] = {0.0f, -1.0f, 0.0f};
	float legl_p[3] = {0.0f, 5.0f, 22.0f}, legl_a[3] = {0.0f, 0.0f, -1.0f};
	float legr_p[3] = {0.0f, -5.0f, 22.0f}, legr_a[3] = {0.0f, 0.0f, -1.0f};

	AppendOctagonalPrism (2u, head_p, head_a, 14.0f, 4.5f, verts, weights, fx.indices);
	AppendOctagonalPrism (3u, arml_p, arml_a, 18.0f, 3.2f, verts, weights, fx.indices);
	AppendOctagonalPrism (4u, armr_p, armr_a, 18.0f, 3.2f, verts, weights, fx.indices);
	/* Overlap wing attached to arm_r crossing y = +12 to test subtree_part_mask isolation */
	AppendTriBox ({{-2.0f, 10.0f, 39.0f}, {2.0f, 16.0f, 41.0f}, 4u}, verts, weights, fx.indices);
	AppendOctagonalPrism (5u, legl_p, legl_a, 20.0f, 4.0f, verts, weights, fx.indices);
	AppendOctagonalPrism (6u, legr_p, legr_a, 20.0f, 4.0f, verts, weights, fx.indices);

	float       pmats[2 * 7 * 12] {};
	const float q_bend[4] = {0.173648f, 0.0f, 0.0f, 0.984808f};
	for (int j = 0; j < 7; j++)
	{
		QR_Rig_Mat34FromPosQuat (kPos[j], q_id, pmats + j * 12);
		QR_Rig_Mat34FromPosQuat (kPos[j], (j >= 2) ? q_bend : q_id, pmats + 7 * 12 + j * 12);
	}

	const char *pnames[2] = {"stand1", "death1"};
	const uint32_t nv = static_cast<uint32_t> (verts.size ());
	qr_md5_surf_in_t surf = {0u, nv, static_cast<uint32_t> (fx.indices.size ()), fx.indices.data (),
	                         verts.data (), static_cast<uint32_t> (weights.size ()), weights.data ()};
	qr_md5_build_desc_t desc = {7u, joints, 1u, &surf, nv, 2u, pmats, pnames};
	fx.rig = QR_Rig_BuildFromMD5 (&desc);
	fx.tpl_verts.resize (nv);
	for (uint32_t v = 0u; v < nv; v++)
	{
		QrVertex qv {};
		qv.position[0] = verts[v].bind_pos[0];
		qv.position[1] = verts[v].bind_pos[1];
		qv.position[2] = verts[v].bind_pos[2];
		qv.normal[2] = 1.0f;
		qv.texCoord[0] = 0.25f;
		qv.texCoord[1] = 0.50f;
		qv.packedColor = 0xFFFFFFFFu;
		fx.tpl_verts[v] = qv;
	}
	fx.surf_slice = {0u, nv, static_cast<uint32_t> (fx.indices.size ()), fx.indices.data ()};
}

int FindPartByBoneName (const qr_rig_t *rig, const char *name)
{
	for (uint32_t p = 0u; p < rig->num_parts; p++)
	{
		if (std::strcmp (rig->bones[rig->parts[p].bone_index].name, name) == 0)
			return static_cast<int> (p);
	}
	return -1;
}

void VerifyCapGeometry (const qr_cut_surface_t &cap, const float expected_n[3], const char *label)
{
	Check (cap.num_indices >= 18u, (std::string (label) + " ear-clipped >= 6 tris for octagon").c_str ());
	Check (cap.num_verts >= 6u, (std::string (label) + " has verts").c_str ());

	double sum_x = 0.0, sum_y = 0.0, sum_z = 0.0;
	for (uint32_t v = 0u; v < cap.num_verts; v++)
	{
		const float *n = cap.verts[v].skin.bind_normal;
		const float  d = n[0] * expected_n[0] + n[1] * expected_n[1] + n[2] * expected_n[2];
		Check (d > 0.999f, (std::string (label) + " cap normal aligned").c_str ());
		sum_x += cap.verts[v].skin.bind_pos[0];
		sum_y += cap.verts[v].skin.bind_pos[1];
		sum_z += cap.verts[v].skin.bind_pos[2];
	}
	const float cx = static_cast<float> (sum_x / cap.num_verts);
	const float cy = static_cast<float> (sum_y / cap.num_verts);
	const float cz = static_cast<float> (sum_z / cap.num_verts);
	bool        has_center_fan_vert = false;
	for (uint32_t v = 0u; v < cap.num_verts; v++)
	{
		const float dx = cap.verts[v].skin.bind_pos[0] - cx;
		const float dy = cap.verts[v].skin.bind_pos[1] - cy;
		const float dz = cap.verts[v].skin.bind_pos[2] - cz;
		if (dx * dx + dy * dy + dz * dz < 0.05f)
			has_center_fan_vert = true;
	}
	Check (!has_center_fan_vert, (std::string (label) + " uses ear-clipping without center fan vertex").c_str ());

	for (uint32_t i = 0u; i + 2u < cap.num_indices; i += 3u)
	{
		const float *a = cap.verts[cap.indices[i + 0u]].skin.bind_pos;
		const float *b = cap.verts[cap.indices[i + 1u]].skin.bind_pos;
		const float *c = cap.verts[cap.indices[i + 2u]].skin.bind_pos;
		const float  e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
		const float  e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
		const float  cr[3] = {
			e1[1] * e2[2] - e1[2] * e2[1],
			e1[2] * e2[0] - e1[0] * e2[2],
			e1[0] * e2[1] - e1[1] * e2[0],
		};
		const float signed_area2 = cr[0] * expected_n[0] + cr[1] * expected_n[1] + cr[2] * expected_n[2];
		Check (signed_area2 > 1e-4f, (std::string (label) + " cap tri positive CCW area").c_str ());
	}
}

void SetupFlatFloorWorld (float half_extent_qu = 4096.0f)
{
	const float verts[4 * 3] = {
		-half_extent_qu, -half_extent_qu, 0.0f, half_extent_qu, -half_extent_qu, 0.0f,
		 half_extent_qu,  half_extent_qu, 0.0f,-half_extent_qu,  half_extent_qu, 0.0f,
	};
	const uint32_t idx[6] = {0, 1, 2, 0, 2, 3};
	const qr_mesh_desc_t mesh = {verts, 4u, idx, 6u};
	QR_PhysicsCore_SetWorldMesh (&mesh);
}

void BuildIdentityMat12AtZ (float z_qu, float out_m[12])
{
	const float pos[3] = {0.0f, 0.0f, z_qu};
	const float q[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	QR_Rig_Mat34FromPosQuat (pos, q, out_m);
}

void ComputeModelCutNormal (const qr_rig_t *rig, int part_idx, float out_n[3])
{
	const qr_phys_part_t &pt = rig->parts[part_idx];
	const qr_bone_t      &bn = rig->bones[pt.bone_index];
	QR_Rig_QuatRotateVec (bn.bind_quat, pt.cut_plane_normal_bone, out_n);
	const float l = std::sqrt (out_n[0] * out_n[0] + out_n[1] * out_n[1] + out_n[2] * out_n[2]);
	if (l > 1e-6f)
	{
		out_n[0] /= l;
		out_n[1] /= l;
		out_n[2] /= l;
	}
}

void TestPlaneCutAndEarClipping (const HumanoidFixture &fx)
{
	const int arm_l = FindPartByBoneName (fx.rig, "arm_l");
	Check (arm_l > 0 && fx.rig->parts[arm_l].severable == 1, "arm_l is severable");

	qr_cut_mesh_in_t cin {fx.rig, fx.tpl_verts.data (), static_cast<uint32_t> (fx.tpl_verts.size ()),
	                      &fx.surf_slice, 1u, {0.18f, 0.22f, 0.42f, 0.78f}};
	qr_cut_piece_t   body {}, limb {};
	Check (QR_MeshCut_SeverLimb (&cin, arm_l, &body, &limb) == 1, "QR_MeshCut_SeverLimb succeeded");

	float cut_n[3] {};
	ComputeModelCutNormal (fx.rig, arm_l, cut_n);
	Check (cut_n[1] > 0.90f, "arm_l cut normal points along +Y");
	const float neg_n[3] = {-cut_n[0], -cut_n[1], -cut_n[2]};
	VerifyCapGeometry (body.meat_cap, cut_n, "body stump cap");
	VerifyCapGeometry (limb.meat_cap, neg_n, "severed limb cap");

	/* Ensure arm_r overlap wing (bone 4, y=+15) stayed on body and did NOT leak into arm_l limb */
	bool wing_on_body = false;
	for (uint32_t v = 0u; v < body.surfaces[0].num_verts; v++)
	{
		if (body.surfaces[0].verts[v].skin.bone_idx[0] == 4u &&
		    body.surfaces[0].verts[v].skin.bind_pos[1] > 14.0f)
			wing_on_body = true;
	}
	bool wing_leaked = false;
	for (uint32_t v = 0u; v < limb.surfaces[0].num_verts; v++)
	{
		if (limb.surfaces[0].verts[v].skin.bone_idx[0] == 4u)
			wing_leaked = true;
	}
	Check (wing_on_body && !wing_leaked, "subtree_part_mask kept overlapping arm_r wing on torso");

	QR_MeshCut_FreePiece (&body);
	QR_MeshCut_FreePiece (&limb);
}

void FillHumanoidDismemberDesc (const HumanoidFixture &fx, int entnum, float x_qu, float y_qu, float z_qu,
                                qr_ragdoll_spawn_desc_t &desc)
{
	desc = {};
	desc.entnum = entnum;
	desc.model_key = &fx;
	desc.rig = fx.rig;
	desc.total_mass_kg = 65.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (z_qu, desc.curr_entity_mat12);
	desc.curr_entity_mat12[3] = x_qu;
	desc.curr_entity_mat12[7] = y_qu;
	BuildIdentityMat12AtZ (z_qu, desc.prev_entity_mat12);
	desc.prev_entity_mat12[3] = x_qu;
	desc.prev_entity_mat12[7] = y_qu;
	desc.template_verts = fx.tpl_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fx.tpl_verts.size ());
	desc.impulse_scale = 1.0f;
	desc.impulse = {1, 1, {x_qu, y_qu, 24.0f}, {0.0f, 0.0f, 1.0f}, 110.0f};
	desc.surfaces = &fx.surf_slice;
	desc.num_surfaces = 1u;
	desc.meat_uv_box[0] = 0.18f;
	desc.meat_uv_box[1] = 0.22f;
	desc.meat_uv_box[2] = 0.42f;
	desc.meat_uv_box[3] = 0.78f;
}

void TestSmallMediumFullDismemberment (const HumanoidFixture &fx)
{
	SetupFlatFloorWorld ();
	qr_ragdoll_spawn_desc_t desc {};
	FillHumanoidDismemberDesc (fx, 10, 0.0f, 0.0f, 2.0f, desc);

	const int spawned = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	Check (spawned >= 4, "Small/Medium dismemberment spawns >= 4 3D chunks");

	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}

	qr_physics_stats_t stats {};
	QR_PhysicsCore_GetStats (&stats);
	const uint32_t frozen_count = QR_PhysicsCore_GetFrozenChunkCount ();
	Check (stats.dynamic_chunks == 0u, "Settled 3D chunks release dynamic Jolt slots");
	Check (frozen_count == static_cast<uint32_t> (spawned), "All settled 3D chunks promote to permanent frozen storage");
	Check (stats.active_chunks >= 4u, "3D chunks remain accounted for after settling");
	Check (stats.sleeping_chunks >= 1u, "3D chunks settle to sleep on floor");

	for (uint32_t i = 0u; i < frozen_count; i++)
	{
		qr_chunk_render_t cr {};
		Check (QR_PhysicsCore_GetFrozenChunkRender (i, &cr) == 1 &&
		           std::isfinite (cr.curr_pos_qu[2]) && cr.curr_pos_qu[2] > -20.0f,
		       "Settled frozen chunk stayed above floor");
	}
	QR_PhysicsCore_ClearDynamic ();
}

void TestClearRagdollsOnlyPreservesChunks (const HumanoidFixture &fx)
{
	SetupFlatFloorWorld ();
	qr_ragdoll_spawn_desc_t desc {};
	FillHumanoidDismemberDesc (fx, 30, 0.0f, 0.0f, 2.0f, desc);

	Check (QR_PhysicsCore_SpawnRagdoll (&desc) != 0, "Ragdoll spawned for ragdoll-only clear test");
	const int spawned = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	Check (spawned >= 4, "Chunks spawned for ragdoll-only clear test");

	qr_physics_stats_t stats {};
	QR_PhysicsCore_GetStats (&stats);
	Check (stats.active_ragdolls > 0u, "Ragdoll is active before ragdoll-only clear");
	Check (stats.active_chunks >= 4u, "Chunks are active before ragdoll-only clear");

	QR_PhysicsCore_ClearRagdollsOnly ();
	QR_PhysicsCore_GetStats (&stats);
	Check (stats.active_ragdolls == 0u, "ClearRagdollsOnly retires ragdolls");
	Check (stats.active_chunks >= 4u, "ClearRagdollsOnly preserves 3D chunks");

	for (int f = 0; f < 30; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	QR_PhysicsCore_GetStats (&stats);
	Check (stats.active_chunks >= 4u, "Preserved chunks keep simulating after ragdoll-only clear");

	QR_PhysicsCore_ClearDynamic ();
}

void VerifyFrozenChunksBlastImmunity (uint32_t frozen_before)
{
	std::vector<std::array<float, 3>> saved_pos (frozen_before);
	for (uint32_t i = 0u; i < frozen_before; i++)
	{
		qr_chunk_render_t cr {};
		Check (QR_PhysicsCore_GetFrozenChunkRender (i, &cr) == 1, "Frozen chunk render accessible");
		saved_pos[i] = {cr.curr_pos_qu[0], cr.curr_pos_qu[1], cr.curr_pos_qu[2]};
	}

	for (int f = 0; f < 7200; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	qr_physics_stats_t stats {};
	QR_PhysicsCore_GetStats (&stats);
	Check (stats.dynamic_chunks == 0u && QR_PhysicsCore_GetFrozenChunkCount () == frozen_before,
	       "Frozen chunks persist past 120 seconds with 0 dynamic chunks");

	const float blast_pos[3] = {
		frozen_before > 0u ? saved_pos[0][0] : 0.0f,
		frozen_before > 0u ? saved_pos[0][1] : 0.0f,
		8.0f,
	};
	int retired[8] {};
	QR_PhysicsCore_ApplyExplosion (blast_pos, 250.0f, 200.0f, 1, retired, 8);
	for (int f = 0; f < 60; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	QR_PhysicsCore_GetStats (&stats);
	Check (stats.dynamic_chunks == 0u && QR_PhysicsCore_GetFrozenChunkCount () == frozen_before,
	       "Explosion near frozen chunks creates no dynamic chunks and removes none");

	bool same_pose = true;
	for (uint32_t i = 0u; i < frozen_before; i++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetFrozenChunkRender (i, &cr) != 1 ||
		    std::fabs (cr.curr_pos_qu[0] - saved_pos[i][0]) > 1e-4f ||
		    std::fabs (cr.curr_pos_qu[1] - saved_pos[i][1]) > 1e-4f ||
		    std::fabs (cr.curr_pos_qu[2] - saved_pos[i][2]) > 1e-4f)
		{
			same_pose = false;
			break;
		}
	}
	Check (same_pose, "Frozen chunk positions remain identical after nearby blast");
}

void VerifyOverflowChunkFreezing (const HumanoidFixture &fx, uint32_t frozen_before)
{
	uint32_t expected_total = frozen_before;
	for (int wave = 0; wave < 25; wave++)
	{
		const int                col = wave % 5;
		const int                row = wave / 5;
		const float              x_qu = static_cast<float> (col - 2) * 96.0f;
		const float              y_qu = static_cast<float> (row - 2) * 96.0f;
		qr_ragdoll_spawn_desc_t  wave_desc {};
		FillHumanoidDismemberDesc (fx, 100 + wave, x_qu, y_qu, 2.0f, wave_desc);
		const int n = QR_PhysicsCore_SpawnDismemberedChunks (&wave_desc);
		if (n > 0)
			expected_total += static_cast<uint32_t> (n);
	}
	Check (expected_total > QR_MAX_ACTIVE_CHUNKS, "Spawned more than QR_MAX_ACTIVE_CHUNKS total pieces");
	const uint32_t dyn_after_overflow = QR_PhysicsCore_GetDynamicChunkCount ();
	const uint32_t froz_after_overflow = QR_PhysicsCore_GetFrozenChunkCount ();
	Check (dyn_after_overflow <= QR_MAX_ACTIVE_CHUNKS && (dyn_after_overflow + froz_after_overflow) == expected_total,
	       "Overflowing QR_MAX_ACTIVE_CHUNKS freezes oldest chunks without losing any");

	for (int f = 0; f < 480; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	const uint32_t dyn_end = QR_PhysicsCore_GetDynamicChunkCount ();
	const uint32_t froz_end = QR_PhysicsCore_GetFrozenChunkCount ();
	Check (dyn_end == 0u && froz_end == expected_total,
	       "All overflow chunks settle permanently without expiration");

	bool all_above_floor = (froz_end == expected_total);
	for (uint32_t i = 0u; i < froz_end; i++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetFrozenChunkRender (i, &cr) != 1 ||
		    !std::isfinite (cr.curr_pos_qu[2]) || cr.curr_pos_qu[2] <= -20.0f)
		{
			all_above_floor = false;
			break;
		}
	}
	Check (all_above_floor, "Every overflow frozen chunk rests on the floor above z=-20");
}

void TestFrozenChunksPermanentAndBlastImmune (const HumanoidFixture &fx)
{
	SetupFlatFloorWorld (4096.0f);
	qr_ragdoll_spawn_desc_t desc {};
	FillHumanoidDismemberDesc (fx, 20, 0.0f, 0.0f, 2.0f, desc);

	const int spawned = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	Check (spawned >= 4, "Permanent-chunk test spawns >= 4 3D chunks");

	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}

	qr_physics_stats_t stats {};
	QR_PhysicsCore_GetStats (&stats);
	const uint32_t frozen_before = QR_PhysicsCore_GetFrozenChunkCount ();
	Check (stats.dynamic_chunks == 0u && frozen_before == static_cast<uint32_t> (spawned),
	       "Initial chunks freeze after settling on floor");

	VerifyFrozenChunksBlastImmunity (frozen_before);
	VerifyOverflowChunkFreezing (fx, frozen_before);
	QR_PhysicsCore_ClearDynamic ();
}

void TestLargeMonsterClosestLimbSever (const HumanoidFixture &fx)
{
	SetupFlatFloorWorld ();
	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 20;
	desc.model_key = &fx;
	desc.rig = fx.rig;
	desc.total_mass_kg = 150.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (2.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (2.0f, desc.prev_entity_mat12);
	desc.template_verts = fx.tpl_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fx.tpl_verts.size ());
	desc.impulse_scale = 1.0f;
	desc.surfaces = &fx.surf_slice;
	desc.num_surfaces = 1u;
	desc.meat_uv_box[0] = 0.18f;
	desc.meat_uv_box[1] = 0.22f;
	desc.meat_uv_box[2] = 0.42f;
	desc.meat_uv_box[3] = 0.78f;
	desc.sever_closest_limb = 1;

	/* Run A: blast near left arm (y = +16, z = 44) */
	desc.impulse = {1, 1, {0.0f, 16.0f, 44.0f}, {0.0f, -1.0f, 0.0f}, 120.0f};
	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1, "Large severed ragdoll spawned near arm_l");
	qr_physics_stats_t st {};
	QR_PhysicsCore_GetStats (&st);
	Check (st.active_chunks == 1u && st.active_ragdolls == 1u,
	       "Large blast yields exact 1 3D chunk + 1 injured ragdoll");

	qr_ragdoll_render_t    rr {};
	qr_chunk_surf_render_t cap {};
	qr_chunk_render_t      cr_left {};
	Check (QR_PhysicsCore_GetRagdollRender (20, &fx, &rr) == 1 && rr.is_severed == 1 &&
	           rr.vertices == nullptr && rr.num_vertices == 0u,
	       "Injured Large ragdoll marks is_severed with null full-mesh vertex pointer");
	Check (QR_PhysicsCore_GetSeveredRagdollCap (20, &fx, &cap) == 1 && cap.num_indices >= 3u,
	       "Injured Large ragdoll exposes flat meat cap");
	Check (QR_PhysicsCore_GetChunkRender (0u, &cr_left) == 1 && cr_left.curr_pos_qu[1] > 4.0f,
	       "Blast near left arm severs +Y left arm chunk");

	/* Run B: blast near right leg (y = -5, z = 12) */
	QR_PhysicsCore_ClearDynamic ();
	desc.impulse = {1, 1, {0.0f, -6.0f, 12.0f}, {0.0f, 1.0f, 0.0f}, 120.0f};
	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1, "Large severed ragdoll spawned near leg_r");
	qr_chunk_render_t cr_rleg {};
	Check (QR_PhysicsCore_GetChunkRender (0u, &cr_rleg) == 1 && cr_rleg.curr_pos_qu[2] < 28.0f &&
	       cr_rleg.curr_pos_qu[1] < 0.0f,
	       "Blast near right leg severs -Y lower leg_r chunk");
	QR_PhysicsCore_ClearDynamic ();
}

void TestBossExclusionsAndBakedQrigCutPlanes ()
{
	QR_MonsterRules_InitDefaults ();
	Check (QR_Monster_IsExcludedBoss ("progs/boss.mdl", "monster_boss", 0) == 1, "Chthon excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/oldone.mdl", "monster_oldone", 0) == 1, "Shub excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/armabody.mdl", "monster_armagon", 0) == 1, "Armagon excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/dragon.mdl", "monster_dragon", 0) == 1, "Dragon excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/lavaman.mdl", "monster_lava_man", 0) == 1, "Lavaman excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/s_wrath.mdl", "monster_super_wrath", 0) == 1, "Super Wrath excluded");

#ifdef QR_SOURCE_DIR
	const std::filesystem::path rigs_dir = std::filesystem::path (QR_SOURCE_DIR) / "gfx" / "rigs";
	if (std::filesystem::is_directory (rigs_dir))
	{
		int checked = 0;
		for (const auto &entry : std::filesystem::directory_iterator (rigs_dir))
		{
			const std::string fn = entry.path ().filename ().string ();
			if (fn.rfind ("ogre_", 0) == 0 || fn.rfind ("soldier_", 0) == 0)
			{
				std::ifstream f (entry.path (), std::ios::binary | std::ios::ate);
				const auto    sz = f.tellg ();
				f.seekg (0);
				std::vector<uint8_t> bytes (static_cast<size_t> (sz));
				f.read (reinterpret_cast<char *> (bytes.data ()), sz);
				qr_rig_t *rig = QR_Rig_Deserialize (bytes.data (), bytes.size (), 0ull, 0u);
				Check (rig != nullptr, ("Load baked rig " + fn).c_str ());
				if (rig)
				{
					int sev = 0;
					for (uint32_t p = 0u; p < rig->num_parts; p++)
					{
						if (rig->parts[p].severable && rig->parts[p].subtree_part_mask != 0ull)
							sev++;
					}
					Check (sev >= 2, ("Baked rig has severable parts: " + fn).c_str ());
					QR_Rig_Free (rig);
				}
				checked++;
			}
		}
		Check (checked >= 2, "Validated baked ogre & soldier cut metadata");
	}
#endif
	QR_MonsterRules_Shutdown ();
}

void TestQcvmGuardTransitions ()
{
	qcvm_t sv_vm {1};
	qcvm_t cl_vm {2};

	g_mock_active_vm = nullptr;
	g_mock_illegal_switch = false;
	g_mock_switch_calls = 0;
	qcvm_t *prev = QR_QCVM_PushTarget (g_mock_active_vm, &sv_vm, MockSwitchQcvm);
	Check (g_mock_active_vm == &sv_vm && !g_mock_illegal_switch, "QCVM guard null -> sv");
	QR_QCVM_PopTarget (prev, &sv_vm, MockSwitchQcvm);
	Check (g_mock_active_vm == nullptr && !g_mock_illegal_switch, "QCVM guard sv -> null");

	g_mock_active_vm = &sv_vm;
	g_mock_switch_calls = 0;
	prev = QR_QCVM_PushTarget (g_mock_active_vm, &sv_vm, MockSwitchQcvm);
	Check (g_mock_active_vm == &sv_vm && g_mock_switch_calls == 0 && !g_mock_illegal_switch,
	       "QCVM guard skips re-entrant sv -> sv switch");
	QR_QCVM_PopTarget (prev, &sv_vm, MockSwitchQcvm);
	Check (g_mock_active_vm == &sv_vm && g_mock_switch_calls == 0 && !g_mock_illegal_switch,
	       "QCVM guard preserves re-entrant sv on pop");

	g_mock_active_vm = &cl_vm;
	prev = QR_QCVM_PushTarget (g_mock_active_vm, &sv_vm, MockSwitchQcvm);
	Check (g_mock_active_vm == &sv_vm && !g_mock_illegal_switch, "QCVM guard cl -> null -> sv");
	QR_QCVM_PopTarget (prev, &sv_vm, MockSwitchQcvm);
	Check (g_mock_active_vm == &cl_vm && !g_mock_illegal_switch, "QCVM guard restores cl through null");
	g_mock_active_vm = nullptr;
}

struct OpenRingSpec
{
	uint32_t bone0;
	uint32_t bone1;
	float    z0;
	float    z1;
	float    r;
};

void AppendOpenOctagonRing (const OpenRingSpec &sp, std::vector<qr_md5_vert_in_t> &verts,
                           std::vector<qr_md5_weight_in_t> &weights, std::vector<uint32_t> &indices)
{
	constexpr int  kSides = 8;
	const uint32_t b0 = static_cast<uint32_t> (verts.size ());
	for (int ring = 0; ring < 2; ring++)
	{
		const float    z = (ring == 0) ? sp.z0 : sp.z1;
		const uint32_t bn = (ring == 0) ? sp.bone0 : sp.bone1;
		for (int i = 0; i < kSides; i++)
		{
			const float      ang = static_cast<float> (i) * (6.2831853f / static_cast<float> (kSides));
			qr_md5_vert_in_t mv {};
			mv.first_weight = static_cast<uint32_t> (weights.size ());
			mv.num_weights = 1u;
			mv.bind_pos[0] = std::cos (ang) * sp.r;
			mv.bind_pos[1] = std::sin (ang) * sp.r;
			mv.bind_pos[2] = z;
			verts.push_back (mv);
			weights.push_back ({bn, 1.0f});
		}
	}
	for (int i = 0; i < kSides; i++)
	{
		const uint32_t i0 = b0 + static_cast<uint32_t> (i);
		const uint32_t i1 = b0 + static_cast<uint32_t> ((i + 1) % kSides);
		const uint32_t j0 = i0 + kSides;
		const uint32_t j1 = i1 + kSides;
		indices.push_back (i0);
		indices.push_back (i1);
		indices.push_back (j1);
		indices.push_back (i0);
		indices.push_back (j1);
		indices.push_back (j0);
	}
}

void BuildOpenShellNeckFixture (bool straddle, std::vector<qr_md5_vert_in_t> &verts,
                                std::vector<qr_md5_weight_in_t> &weights, std::vector<uint32_t> &indices,
                                qr_rig_t *&out_rig, std::vector<QrVertex> &out_tpl)
{
	static const char *const kNames[4] = {"pelvis", "torso", "neck", "head"};
	static const int         kParents[4] = {-1, 0, 1, 2};
	static const float       kPos[4][3] = {
		{0.0f, 0.0f, 24.0f}, {0.0f, 0.0f, 36.0f}, {0.0f, 0.0f, 47.0f}, {0.0f, 0.0f, 54.0f},
	};
	const float       q_id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	float             bmats[4 * 12] {};
	qr_md5_joint_in_t joints[4] {};
	for (int j = 0; j < 4; j++)
	{
		QR_Rig_Mat34FromPosQuat (kPos[j], q_id, bmats + j * 12);
		joints[j] = {kNames[j], kParents[j], bmats + j * 12};
	}

	AppendTriBox ({{-5.0f, -6.0f, 20.0f}, {5.0f, 6.0f, 36.0f}, 0u}, verts, weights, indices);
	if (straddle)
	{
		/* Curved collar weighted to torso overlapping z=[45..50] meeting neck/head z=[50..58] */
		AppendOpenOctagonRing ({1u, 1u, 36.0f, 48.0f, 5.0f}, verts, weights, indices);
		AppendOpenOctagonRing ({1u, 2u, 48.0f, 52.0f, 4.4f}, verts, weights, indices);
		AppendOpenOctagonRing ({2u, 3u, 52.0f, 59.0f, 4.2f}, verts, weights, indices);
	}
	else
	{
		/* Separate open-top torso collar [36..49] and separate open-bottom head [49.5..59] */
		AppendOpenOctagonRing ({1u, 1u, 36.0f, 49.0f, 4.8f}, verts, weights, indices);
		AppendOpenOctagonRing ({2u, 3u, 49.5f, 59.0f, 4.3f}, verts, weights, indices);
	}

	const char    *pnames[2] = {"stand1", "death1"};
	float          pmats[2 * 4 * 12] {};
	std::memcpy (pmats, bmats, sizeof (bmats));
	std::memcpy (pmats + 4 * 12, bmats, sizeof (bmats));
	const uint32_t nv = static_cast<uint32_t> (verts.size ());
	qr_md5_surf_in_t surf = {0u, nv, static_cast<uint32_t> (indices.size ()), indices.data (),
	                         verts.data (), static_cast<uint32_t> (weights.size ()), weights.data ()};
	qr_md5_build_desc_t desc = {4u, joints, 1u, &surf, nv, 2u, pmats, pnames};
	out_rig = QR_Rig_BuildFromMD5 (&desc);
	out_tpl.assign (nv, QrVertex {});
}

void TestOpenCollarAndCurvedNeckSeamCaps ()
{
	for (int mode = 0; mode < 2; mode++)
	{
		std::vector<qr_md5_vert_in_t>   verts;
		std::vector<qr_md5_weight_in_t> weights;
		std::vector<uint32_t>           indices;
		std::vector<QrVertex>           tpl;
		qr_rig_t                       *rig = nullptr;
		BuildOpenShellNeckFixture (mode == 0, verts, weights, indices, rig, tpl);
		Check (rig != nullptr, "Open-shell neck fixture built");
		if (!rig)
			continue;

		const int neck_p = FindPartByBoneName (rig, "neck");
		Check (neck_p > 0, "Neck part found");
		if (neck_p > 0)
		{
			qr_cut_surf_in_t sin {0u, static_cast<uint32_t> (verts.size ()),
			                      static_cast<uint32_t> (indices.size ()), indices.data ()};
			qr_cut_mesh_in_t cin {rig, tpl.data (), static_cast<uint32_t> (tpl.size ()), &sin, 1u,
			                      {0.14f, 0.25f, 0.36f, 0.75f}};
			qr_cut_piece_t   body {}, head {};
			Check (QR_MeshCut_SeverLimb (&cin, neck_p, &body, &head) == 1, "Neck cut succeeded");
			Check (body.meat_cap.num_indices >= 9u, "Torso collar opening sealed with meat cap");
			Check (head.meat_cap.num_indices >= 9u, "Severed head base opening sealed with meat cap");
			QR_MeshCut_FreePiece (&body);
			QR_MeshCut_FreePiece (&head);
		}
		QR_Rig_Free (rig);
	}
}

void BuildWeaponFixture (std::vector<qr_md5_vert_in_t> &verts, std::vector<qr_md5_weight_in_t> &weights,
                         std::vector<uint32_t> &indices, qr_rig_t *&out_rig, std::vector<QrVertex> &out_tpl)
{
	static const char *const kNames[5] = {"pelvis", "torso", "Gun", "Chainsaw", "flame"};
	static const int         kParents[5] = {-1, 0, 0, 0, 1};
	static const float       kBindPos[5][3] = {
		{0.0f, 0.0f, 24.0f}, {0.0f, 0.0f, 38.0f}, {30.0f, 30.0f, 30.0f}, {-30.0f, -30.0f, 30.0f}, {0.0f, 0.0f, 36.0f},
	};
	static const float kDeathPos[5][3] = {
		{0.0f, 0.0f, 24.0f}, {0.0f, 0.0f, 38.0f}, {4.0f, -8.0f, 38.0f}, {-4.0f, 8.0f, 38.0f}, {0.0f, 0.0f, 36.0f},
	};
	const float       q_id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	float             bmats[5 * 12] {};
	float             pmats[2 * 5 * 12] {};
	qr_md5_joint_in_t joints[5] {};
	for (int j = 0; j < 5; j++)
	{
		QR_Rig_Mat34FromPosQuat (kBindPos[j], q_id, bmats + j * 12);
		QR_Rig_Mat34FromPosQuat (kBindPos[j], q_id, pmats + j * 12);
		QR_Rig_Mat34FromPosQuat (kDeathPos[j], q_id, pmats + 5 * 12 + j * 12);
		joints[j] = {kNames[j], kParents[j], bmats + j * 12};
	}

	AppendTriBox ({{-5.0f, -6.0f, 20.0f}, {5.0f, 6.0f, 34.0f}, 0u}, verts, weights, indices);
	AppendTriBox ({{-5.0f, -7.0f, 33.0f}, {5.0f, 7.0f, 46.0f}, 1u}, verts, weights, indices);
	AppendTriBox ({{28.0f, 28.0f, 28.0f}, {32.0f, 34.0f, 32.0f}, 2u}, verts, weights, indices);
	AppendTriBox ({{-34.0f, -32.0f, 28.0f}, {-26.0f, -28.0f, 32.0f}, 3u}, verts, weights, indices);
	AppendTriBox ({{-1.0f, -1.0f, 35.0f}, {1.0f, 1.0f, 37.0f}, 4u}, verts, weights, indices);

	const char    *pnames[2] = {"stand1", "death1"};
	const uint32_t nv = static_cast<uint32_t> (verts.size ());
	qr_md5_surf_in_t surf = {0u, nv, static_cast<uint32_t> (indices.size ()), indices.data (),
	                         verts.data (), static_cast<uint32_t> (weights.size ()), weights.data ()};
	qr_md5_build_desc_t desc = {5u, joints, 1u, &surf, nv, 2u, pmats, pnames};
	out_rig = QR_Rig_BuildFromMD5 (&desc);
	out_tpl.assign (nv, QrVertex {});
}

void TestDetachedWeaponAndMuzzleFlashExtraction ()
{
	SetupFlatFloorWorld ();
	std::vector<qr_md5_vert_in_t>   verts;
	std::vector<qr_md5_weight_in_t> weights;
	std::vector<uint32_t>           indices;
	std::vector<QrVertex>           tpl;
	qr_rig_t                       *rig = nullptr;
	BuildWeaponFixture (verts, weights, indices, rig, tpl);
	Check (rig != nullptr, "Weapon fixture rig built");
	if (!rig)
		return;

	qr_cut_surf_in_t sin {0u, static_cast<uint32_t> (verts.size ()), static_cast<uint32_t> (indices.size ()),
	                      indices.data ()};
	qr_cut_mesh_in_t cin {rig, tpl.data (), static_cast<uint32_t> (tpl.size ()), &sin, 1u,
	                      {0.14f, 0.25f, 0.36f, 0.75f}};
	qr_cut_piece_t   body {};
	qr_cut_piece_t   weaps[4] {};
	int              mod = 0;
	Check (QR_MeshCut_BuildInitialPiece (&cin, &body) == 1, "Initial weapon fixture piece built");
	const int wc = QR_MeshCut_ExtractDetachedWeapons (rig, &body, weaps, 4u, &mod);
	Check (wc == 2 && mod == 1, "Extracted exact 2 held weapons and modified body");
	Check (body.surfaces[0].num_indices == 72u, "Stripped Gun, Chainsaw, and flame leaving 2 body boxes (24 tris)");
	for (int i = 0; i < wc; i++)
		Check (weaps[i].meat_cap.num_indices == 0u, "Extracted weapon piece has 0 meat cap indices");
	QR_MeshCut_FreePiece (&body);
	QR_MeshCut_FreePieces (weaps, static_cast<uint32_t> (wc));

	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 30;
	desc.model_key = rig;
	desc.rig = rig;
	desc.total_mass_kg = 95.0f;
	desc.pose1 = 1;
	desc.pose2 = 1;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (2.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (2.0f, desc.prev_entity_mat12);
	desc.template_verts = tpl.data ();
	desc.num_template_verts = static_cast<uint32_t> (tpl.size ());
	desc.impulse_scale = 1.0f;
	desc.impulse = {1, 0, {0.0f, 0.0f, 34.0f}, {1.0f, 0.0f, 0.0f}, 30.0f};
	desc.surfaces = &sin;
	desc.num_surfaces = 1u;

	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1, "Ragdoll spawned with weapon extraction");
	qr_physics_stats_t stats {};
	QR_PhysicsCore_GetStats (&stats);
	Check (stats.active_ragdolls == 1u && stats.active_chunks == 2u,
	       "Spawning weapon-wielding ragdoll spawns 2 dropped weapon chunks");
	qr_ragdoll_render_t rr {};
	Check (QR_PhysicsCore_GetRagdollRender (30, rig, &rr) == 1 && rr.is_severed == 1 && rr.vertices != nullptr,
	       "Weapon-stripped intact ragdoll keeps full vertices for pinned nails while drawing severed body");
	for (uint32_t s = 0u; s < 2u; s++)
	{
		qr_chunk_render_t cr {};
		Check (QR_PhysicsCore_GetChunkRender (s, &cr) == 1 && cr.is_weapon_prop == 1 && cr.meat_cap.num_indices == 0u,
		       "Dropped chunk flagged as is_weapon_prop without meat cap");
		Check (std::fabs (cr.curr_pos_qu[0]) < 12.0f && std::fabs (cr.curr_pos_qu[1]) < 16.0f,
		       "Dropped weapon spawned at animated death hand pose instead of bind-pose park");
	}
	QR_PhysicsCore_ClearDynamic ();
	QR_Rig_Free (rig);
}

void VerifyLimblessRemnantsBlastImmune (uint32_t frozen_n)
{
	std::vector<std::array<float, 3>> saved_pos (frozen_n);
	for (uint32_t i = 0u; i < frozen_n; i++)
	{
		qr_chunk_render_t cr {};
		Check (QR_PhysicsCore_GetFrozenChunkRender (i, &cr) == 1, "Frozen remnant chunk render accessible");
		saved_pos[i] = {cr.curr_pos_qu[0], cr.curr_pos_qu[1], cr.curr_pos_qu[2]};
	}

	int       retired[8] {};
	const int r_after = QR_PhysicsCore_ApplyExplosion (saved_pos.back ().data (), 250.0f, 200.0f, 1, retired, 8);
	for (int f = 0; f < 60; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	bool immobile = (r_after == 0 && QR_PhysicsCore_GetFrozenChunkCount () == frozen_n);
	for (uint32_t i = 0u; i < frozen_n && immobile; i++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetFrozenChunkRender (i, &cr) != 1 ||
		    std::fabs (cr.curr_pos_qu[0] - saved_pos[i][0]) > 1e-4f ||
		    std::fabs (cr.curr_pos_qu[1] - saved_pos[i][1]) > 1e-4f ||
		    std::fabs (cr.curr_pos_qu[2] - saved_pos[i][2]) > 1e-4f)
			immobile = false;
	}
	Check (immobile, "Frozen limbless torso and chunks cannot be moved by subsequent 200-dmg blasts");
}

void TestPostDeathExplosionNoDismember (const HumanoidFixture &fx)
{
	SetupFlatFloorWorld ();
	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 40;
	desc.model_key = &fx;
	desc.rig = fx.rig;
	desc.total_mass_kg = 65.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (2.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (2.0f, desc.prev_entity_mat12);
	desc.template_verts = fx.tpl_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fx.tpl_verts.size ());
	desc.impulse_scale = 1.0f;
	desc.surfaces = &fx.surf_slice;
	desc.num_surfaces = 1u;

	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1, "Spawned ragdoll for blast-immunity & progressive test");
	for (int f = 0; f < 30; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	QR_PhysicsCore_UpdateRagdollsSkinning (64);

	int                retired[8] {};
	const float        blast_pos[3] = {10.0f, 0.0f, 8.0f};
	const int          r_no = QR_PhysicsCore_ApplyExplosion (blast_pos, 200.0f, 120.0f, 0, retired, 8);
	qr_physics_stats_t st {};
	QR_PhysicsCore_GetStats (&st);
	Check (r_no == 0 && st.active_ragdolls == 1u && st.active_chunks == 0u,
	       "Explosion with allow_dismember=0 does not dismember fallen ragdoll");

	const int           r_partial = QR_PhysicsCore_ApplyExplosion (blast_pos, 200.0f, 70.0f, 1, retired, 8);
	qr_ragdoll_render_t rr {};
	QR_PhysicsCore_GetStats (&st);
	Check (r_partial == 0 && st.active_ragdolls == 1u && st.active_chunks >= 3u && st.active_chunks < 5u,
	       "Moderate post-death blast severs partial limbs while keeping active ragdoll");
	Check (QR_PhysicsCore_GetRagdollRender (40, &fx, &rr) == 1 && rr.is_severed == 1,
	       "Moderate post-death blast marks partial ragdoll as severed");

	for (int f = 0; f < 15; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	QR_PhysicsCore_GetRagdollRender (40, &fx, &rr);
	const float blast2[3] = {rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2]};
	const int   r_final = QR_PhysicsCore_ApplyExplosion (blast2, 200.0f, 140.0f, 1, retired, 8);
	QR_PhysicsCore_GetStats (&st);
	Check (r_final == 1 && retired[0] == 40 && st.active_ragdolls == 0u && st.active_chunks >= 6u,
	       "Second post-death blast severs remaining limbs and retires ragdoll into limbless torso chunk");

	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	QR_PhysicsCore_GetStats (&st);
	const uint32_t frozen_n = QR_PhysicsCore_GetFrozenChunkCount ();
	Check (st.dynamic_chunks == 0u && frozen_n >= 6u,
	       "Limbless torso and all severed limb chunks settle and freeze into static geometry");

	VerifyLimblessRemnantsBlastImmune (frozen_n);
	QR_PhysicsCore_ClearDynamic ();
}

void RunNoGibBlastCase (const HumanoidFixture &fx)
{
	SetupFlatFloorWorld ();
	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 801;
	desc.model_key = &fx;
	desc.rig = fx.rig;
	desc.total_mass_kg = 40.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (4.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (4.0f, desc.prev_entity_mat12);
	desc.template_verts = fx.tpl_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fx.tpl_verts.size ());
	desc.impulse_scale = 1.0f;
	desc.surfaces = &fx.surf_slice;
	desc.num_surfaces = 1u;
	desc.disable_post_death_dismember = 1;

	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1, "Spawned nogib ragdoll");
	for (int f = 0; f < 30; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	const float        blast_pos[3] = {5.0f, 0.0f, 8.0f};
	int                retired[4] {};
	const int          r = QR_PhysicsCore_ApplyExplosion (blast_pos, 200.0f, 140.0f, 1, retired, 4);
	qr_physics_stats_t st {};
	QR_PhysicsCore_GetStats (&st);
	Check (r == 0 && st.active_ragdolls == 1u && st.active_chunks == 0u,
	       "No-gib ragdoll is knocked back by blasts without losing limbs");
	QR_PhysicsCore_ClearDynamic ();
}

struct TestDirectHitQuery
{
	const float *pelvis_qu;
	int          wpn;
	float        dmg;
	uint32_t     seed;
};

struct TestDirectHitResult
{
	int   hit;
	int   severed;
	int   retired_cnt;
	int   retired[4];
	float hit_qu[3];
};

TestDirectHitResult RunPelvisVerticalHitRay (const TestDirectHitQuery &q)
{
	TestDirectHitResult             res {};
	const qr_physics_hit_ray_desc_t rdesc {
		{q.pelvis_qu[0], q.pelvis_qu[1], q.pelvis_qu[2] + 96.0f},
		{q.pelvis_qu[0], q.pelvis_qu[1], q.pelvis_qu[2] - 48.0f},
		0.0f,
		q.dmg,
		-1,
		q.wpn,
		0,
		q.seed,
		1,
	};
	qr_physics_hit_ray_out_t rout {nullptr, res.retired, &res.retired_cnt, res.hit_qu, &res.severed, 4};
	res.hit = QR_PhysicsCore_ApplyHitRay (&rdesc, &rout);
	return res;
}

void VerifyMd5RaySeverStages (const HumanoidFixture &fx, qr_ragdoll_render_t &rr)
{
	qr_physics_stats_t        st {};
	const TestDirectHitResult hit_light =
	    RunPelvisVerticalHitRay ({rr.pelvis_world_qu, QR_WEAPON_SHOTGUN, 16.0f, 11u});
	QR_PhysicsCore_GetStats (&st);
	Check (hit_light.hit == 1 && hit_light.severed == 0 && hit_light.retired_cnt == 0 && st.active_chunks == 0u,
	       "Light shotgun ray hits fallen ragdoll and nudges without severing");

	for (int f = 0; f < 10; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	QR_PhysicsCore_GetRagdollRender (802, &fx, &rr);
	const TestDirectHitResult hit_ssg =
	    RunPelvisVerticalHitRay ({rr.pelvis_world_qu, QR_WEAPON_SUPER_SHOTGUN, 56.0f, 22u});
	QR_PhysicsCore_GetStats (&st);
	Check (hit_ssg.hit == 1 && hit_ssg.severed == 1 && hit_ssg.retired_cnt == 0,
	       "Direct Super Shotgun ray severs without retiring partial ragdoll");
	Check (st.active_ragdolls == 1u && st.active_chunks >= 2u,
	       "Direct Super Shotgun ray spawns >= 2 limb chunks while keeping MD5 ragdoll active");

	for (int f = 0; f < 20; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	QR_PhysicsCore_GetRagdollRender (802, &fx, &rr);
	const TestDirectHitResult hit_lg =
	    RunPelvisVerticalHitRay ({rr.pelvis_world_qu, QR_WEAPON_LIGHTNING, 30.0f, 33u});
	QR_PhysicsCore_GetStats (&st);
	Check (hit_lg.hit == 1 && hit_lg.severed == 1 && hit_lg.retired_cnt == 1,
	       "Direct Lightning ray severs remaining limbs cleanly");
	Check (hit_lg.retired[0] == 802 && st.active_ragdolls == 0u,
	       "Direct Lightning ray retires limbless torso");
}

void RunMd5ProgressiveRayCase (const HumanoidFixture &fx)
{
	SetupFlatFloorWorld ();
	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 802;
	desc.model_key = &fx;
	desc.rig = fx.rig;
	desc.total_mass_kg = 70.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (4.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (4.0f, desc.prev_entity_mat12);
	desc.template_verts = fx.tpl_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fx.tpl_verts.size ());
	desc.impulse_scale = 1.0f;
	desc.surfaces = &fx.surf_slice;
	desc.num_surfaces = 1u;
	desc.tier_hint = 1;

	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1, "Spawned MD5 humanoid ragdoll for ray-hit test");
	for (int f = 0; f < 45; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	QR_PhysicsCore_UpdateRagdollsSkinning (64);

	qr_ragdoll_render_t rr {};
	Check (QR_PhysicsCore_GetRagdollRender (802, &fx, &rr) == 1, "Ragdoll render readable before distant blast");
	const float far_blast[3] = {rr.pelvis_world_qu[0] + 135.0f, rr.pelvis_world_qu[1], rr.pelvis_world_qu[2]};
	int         retired[4] {};
	QR_PhysicsCore_ApplyExplosion (far_blast, 200.0f, 80.0f, 1, retired, 4);
	qr_physics_stats_t st {};
	QR_PhysicsCore_GetStats (&st);
	Check (st.active_ragdolls == 1u && st.active_chunks == 0u,
	       "Distant weak blast (eff_dmg < 40) only pushes ragdoll without severing");

	for (int f = 0; f < 20; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	QR_PhysicsCore_GetRagdollRender (802, &fx, &rr);

	VerifyMd5RaySeverStages (fx, rr);

	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	QR_PhysicsCore_GetStats (&st);
	Check (st.dynamic_chunks == 0u && QR_PhysicsCore_GetFrozenChunkCount () >= 6u,
	       "Limbless torso from ray dismemberment settles into static frozen chunks");
	QR_PhysicsCore_ClearDynamic ();
}

int RunLargeRagdollRocketBlast (const HumanoidFixture &fx, int has_quad, int &out_sever_cnt, int out_retired[4])
{
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	qr_ragdoll_render_t rr {};
	QR_PhysicsCore_GetRagdollRender (803, &fx, &rr);
	float                             sever_pos[4][3] {};
	const qr_physics_explosion_desc_t edesc {
		{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2]},
		200.0f,
		120.0f,
		QR_WEAPON_ROCKET,
		has_quad,
		1,
	};
	qr_physics_explosion_out_t eout {out_retired, sever_pos, &out_sever_cnt, 4, 4};
	return QR_PhysicsCore_ApplyExplosionEx (&edesc, &eout);
}

void RunLargeProgressiveBlastCase (const HumanoidFixture &fx)
{
	SetupFlatFloorWorld ();
	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 803;
	desc.model_key = &fx;
	desc.rig = fx.rig;
	desc.total_mass_kg = 180.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (4.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (4.0f, desc.prev_entity_mat12);
	desc.template_verts = fx.tpl_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fx.tpl_verts.size ());
	desc.impulse_scale = 1.0f;
	desc.surfaces = &fx.surf_slice;
	desc.num_surfaces = 1u;
	desc.tier_hint = 2;

	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1, "Spawned Large ragdoll for progressive 1/2 severing");
	for (int f = 0; f < 30; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	int                retired[4] {}, sever_cnt = 0;
	qr_physics_stats_t st {};
	RunLargeRagdollRocketBlast (fx, 0, sever_cnt, retired);
	QR_PhysicsCore_GetStats (&st);
	Check (st.active_ragdolls == 1u && st.active_chunks == 1u && sever_cnt == 1,
	       "Large ragdoll normal post-death blast severs 1 limb");

	for (int f = 0; f < 15; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	RunLargeRagdollRocketBlast (fx, 1, sever_cnt, retired);
	QR_PhysicsCore_GetStats (&st);
	Check (st.active_ragdolls == 1u && st.active_chunks == 3u && sever_cnt == 1,
	       "Large ragdoll Quad post-death blast severs 2 limbs");

	for (int f = 0; f < 15; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	const int r_end = RunLargeRagdollRocketBlast (fx, 1, sever_cnt, retired);
	QR_PhysicsCore_GetStats (&st);
	Check (r_end == 1 && retired[0] == 803 && st.active_ragdolls == 0u && st.active_chunks == 6u,
	       "Large ragdoll final blast severs remaining limbs and spawns limbless torso chunk");
	QR_PhysicsCore_ClearDynamic ();
}

qr_rig_t *BuildBlendedShoulderRig (std::vector<QrVertex> &out_tpl, std::vector<uint32_t> &out_indices)
{
	static const char *const kNames[4] = {"pelvis", "spine", "arm_l", "arm_r"};
	static const int         kParents[4] = {-1, 0, 1, 1};
	static const float       kPos[4][3] = {
		{0.0f, 0.0f, 24.0f}, {0.0f, 0.0f, 36.0f}, {0.0f, 10.0f, 40.0f}, {0.0f, -10.0f, 40.0f},
	};
	const float       q_id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	float             bmats[4 * 12] {}, pmats[2 * 4 * 12] {};
	qr_md5_joint_in_t joints[4] {};
	for (int j = 0; j < 4; j++)
	{
		QR_Rig_Mat34FromPosQuat (kPos[j], q_id, bmats + j * 12);
		QR_Rig_Mat34FromPosQuat (kPos[j], q_id, pmats + j * 12);
		QR_Rig_Mat34FromPosQuat (kPos[j], q_id, pmats + 4 * 12 + j * 12);
		joints[j] = {kNames[j], kParents[j], bmats + j * 12};
	}
	std::vector<qr_md5_vert_in_t>   verts;
	std::vector<qr_md5_weight_in_t> weights;
	AppendTriBox ({{-5.0f, -6.0f, 20.0f}, {5.0f, 6.0f, 34.0f}, 0u}, verts, weights, out_indices);
	AppendTriBox ({{-5.0f, -7.0f, 33.0f}, {5.0f, 7.0f, 46.0f}, 1u}, verts, weights, out_indices);
	float al_p[3] = {0.0f, 10.0f, 40.0f}, al_a[3] = {0.0f, 1.0f, 0.0f};
	float ar_p[3] = {0.0f, -10.0f, 40.0f}, ar_a[3] = {0.0f, -1.0f, 0.0f};
	AppendOctagonalPrism (2u, al_p, al_a, 18.0f, 3.5f, verts, weights, out_indices);
	AppendOctagonalPrism (3u, ar_p, ar_a, 18.0f, 3.5f, verts, weights, out_indices);
	for (size_t v = 8u; v < 16u && v < verts.size (); v++)
	{
		verts[v].first_weight = static_cast<uint32_t> (weights.size ());
		verts[v].num_weights = 2u;
		weights.push_back ({1u, 0.5f});
		weights.push_back ({2u, 0.5f});
	}
	const uint32_t      nv = static_cast<uint32_t> (verts.size ());
	const char         *pnames[2] = {"stand1", "death1"};
	qr_md5_surf_in_t    surf = {0u, nv, static_cast<uint32_t> (out_indices.size ()), out_indices.data (),
                                 verts.data (), static_cast<uint32_t> (weights.size ()), weights.data ()};
	qr_md5_build_desc_t rdesc = {4u, joints, 1u, &surf, nv, 2u, pmats, pnames};
	qr_rig_t           *rig = QR_Rig_BuildFromMD5 (&rdesc);
	out_tpl.assign (nv, QrVertex {});
	for (uint32_t v = 0u; v < nv; v++)
	{
		for (int k = 0; k < 3; k++)
			out_tpl[v].position[k] = verts[v].bind_pos[k];
		out_tpl[v].normal[2] = 1.0f;
		out_tpl[v].packedColor = 0xFFFFFFFFu;
	}
	return rig;
}

void RunBlendedShoulderMd5StumpCase ()
{
	SetupFlatFloorWorld ();
	std::vector<QrVertex> tpl;
	std::vector<uint32_t> indices;
	qr_rig_t             *rig = BuildBlendedShoulderRig (tpl, indices);
	if (!rig)
		return;

	const uint32_t          nv = static_cast<uint32_t> (tpl.size ());
	const qr_cut_surf_in_t  sin {0u, nv, static_cast<uint32_t> (indices.size ()), indices.data ()};
	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 805;
	desc.model_key = rig;
	desc.rig = rig;
	desc.total_mass_kg = 65.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (28.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (28.0f, desc.prev_entity_mat12);
	desc.template_verts = tpl.data ();
	desc.num_template_verts = nv;
	desc.impulse_scale = 1.0f;
	desc.impulse = {1, 1, {0.0f, 12.0f, 68.0f}, {0.0f, -1.0f, 0.0f}, 60.0f};
	desc.surfaces = &sin;
	desc.num_surfaces = 1u;
	desc.sever_closest_limb = 1;

	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1, "Spawned blended-shoulder MD5 ragdoll");
	for (int f = 0; f < 45; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	qr_ragdoll_render_t    rr {};
	qr_chunk_surf_render_t sev_s {};
	Check (QR_PhysicsCore_GetRagdollRender (805, rig, &rr) == 1 && rr.is_severed == 1 &&
	           QR_PhysicsCore_GetSeveredRagdollSurface (805, rig, 0u, &sev_s) == 1 && sev_s.num_vertices > 0u,
	       "Blended-shoulder partial MD5 ragdoll exposes valid severed surface");
	float max_dist = 0.0f;
	bool  finite_ok = true;
	for (uint32_t v = 0u; v < sev_s.num_vertices; v++)
	{
		const float *p = sev_s.vertices[v].position;
		if (!std::isfinite (p[0]) || !std::isfinite (p[1]) || !std::isfinite (p[2]))
			finite_ok = false;
		const float d = std::sqrt (p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
		if (d > max_dist)
			max_dist = d;
	}
	Check (finite_ok && max_dist < 48.0f,
	       "Blended-shoulder MD5 stump vertices stay finite and bounded without collapsing/stretching");
	QR_PhysicsCore_ClearDynamic ();
	QR_Rig_Free (rig);
}

void TestPostDeathProgressiveDismemberAndRayHits (const HumanoidFixture &fx)
{
	RunNoGibBlastCase (fx);
	RunMd5ProgressiveRayCase (fx);
	RunLargeProgressiveBlastCase (fx);
	RunBlendedShoulderMd5StumpCase ();
}

qr_rig_t *BuildClassicKnightFixture (std::vector<uint32_t> &indices, std::vector<QrVertex> &out_tpl)
{
	static const char *const kNames[9] = {
		"hip", "spine", "head", "upper_arm_L", "upper_arm_R", "upper_leg_L", "upper_leg_R", "sword", "flame"};
	static const int   kParents[9] = {-1, 0, 1, 1, 1, 0, 0, 4, 1};
	static const float kPos[9][3] = {
		{0.0f, 0.0f, 24.0f},  {0.0f, 0.0f, 34.0f},   {0.0f, 0.0f, 46.0f},
		{0.0f, 7.0f, 42.0f},  {0.0f, -7.0f, 42.0f},  {0.0f, 4.0f, 21.0f},
		{0.0f, -4.0f, 21.0f}, {6.0f, -22.0f, 42.0f}, {0.0f, 0.0f, 38.0f},
	};
	const float       q_id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	float             bmats[9 * 12] {}, pmats[2 * 9 * 12] {};
	qr_md5_joint_in_t joints[9] {};
	for (int j = 0; j < 9; j++)
	{
		QR_Rig_Mat34FromPosQuat (kPos[j], q_id, bmats + j * 12);
		QR_Rig_Mat34FromPosQuat (kPos[j], q_id, pmats + j * 12);
		QR_Rig_Mat34FromPosQuat (kPos[j], q_id, pmats + 9 * 12 + j * 12);
		joints[j] = {kNames[j], kParents[j], bmats + j * 12};
	}

	std::vector<qr_md5_vert_in_t>   verts;
	std::vector<qr_md5_weight_in_t> weights;
	AppendTriBox ({{-4.0f, -5.0f, 21.0f}, {4.0f, 5.0f, 34.0f}, 0u}, verts, weights, indices);
	AppendTriBox ({{-4.0f, -6.0f, 33.0f}, {4.0f, 6.0f, 46.0f}, 1u}, verts, weights, indices);
	float hp[3] = {0.0f, 0.0f, 46.0f}, ha[3] = {0.0f, 0.0f, 1.0f};
	float al[3] = {0.0f, 7.0f, 42.0f}, ala[3] = {0.0f, 1.0f, 0.0f};
	float ar[3] = {0.0f, -7.0f, 42.0f}, ara[3] = {0.0f, -1.0f, 0.0f};
	float ll[3] = {0.0f, 4.0f, 21.0f}, la[3] = {0.0f, 0.0f, -1.0f};
	float lr[3] = {0.0f, -4.0f, 21.0f};
	AppendOctagonalPrism (2u, hp, ha, 10.0f, 3.8f, verts, weights, indices);
	AppendOctagonalPrism (3u, al, ala, 15.0f, 2.8f, verts, weights, indices);
	const uint32_t arm_r_v0 = static_cast<uint32_t> (verts.size ());
	AppendOctagonalPrism (4u, ar, ara, 15.0f, 2.8f, verts, weights, indices);
	AppendOctagonalPrism (5u, ll, la, 18.0f, 3.2f, verts, weights, indices);
	AppendOctagonalPrism (6u, lr, la, 18.0f, 3.2f, verts, weights, indices);
	const uint32_t sword_v0 = static_cast<uint32_t> (verts.size ());
	AppendTriBox ({{-1.0f, -23.0f, 40.5f}, {18.0f, -21.0f, 43.0f}, 7u}, verts, weights, indices);
	indices.push_back (arm_r_v0 + 8u);
	indices.push_back (sword_v0 + 0u);
	indices.push_back (sword_v0 + 1u);
	AppendTriBox ({{-1.0f, -1.0f, 37.0f}, {1.0f, 1.0f, 39.0f}, 8u}, verts, weights, indices);

	const char      *pnames[2] = {"stand1", "death1"};
	const uint32_t   nv = static_cast<uint32_t> (verts.size ());
	qr_md5_surf_in_t surf = {0u, nv, static_cast<uint32_t> (indices.size ()), indices.data (),
	                         verts.data (), static_cast<uint32_t> (weights.size ()), weights.data ()};
	qr_md5_build_desc_t desc = {9u, joints, 1u, &surf, nv, 2u, pmats, pnames};
	out_tpl.assign (nv, QrVertex {});
	return QR_Rig_BuildFromMD5 (&desc);
}

void TestClassicLowPolyKnightDismemberment ()
{
	std::vector<uint32_t> indices;
	std::vector<QrVertex> tpl;
	qr_rig_t             *rig = BuildClassicKnightFixture (indices, tpl);
	Check (rig != nullptr, "Classic Knight fixture rig built");
	if (!rig)
		return;

	Check (rig->bones[6].semantic_tag == QR_BONE_LEG_R && rig->bones[5].semantic_tag == QR_BONE_LEG_L,
	       "upper_leg_R/L classified to distinct right/left leg tags");
	qr_cut_surf_in_t sin {0u, static_cast<uint32_t> (tpl.size ()),
	                      static_cast<uint32_t> (indices.size ()), indices.data ()};
	qr_cut_mesh_in_t cin {rig, tpl.data (), static_cast<uint32_t> (tpl.size ()), &sin, 1u,
	                      {0.18f, 0.22f, 0.42f, 0.78f}};
	qr_cut_piece_t   body {}, weaps[4] {}, pieces[12] {};
	int              mod = 0;
	Check (QR_MeshCut_BuildInitialPiece (&cin, &body) == 1, "Knight initial piece built");
	const int wc = QR_MeshCut_ExtractDetachedWeapons (rig, &body, weaps, 4u, &mod);
	Check (wc == 1 && mod == 1 && weaps[0].meat_cap.num_indices == 0u,
	       "Wrist-welded Knight sword extracted as 1 uncapped prop");

	const int np = QR_MeshCut_DismemberPiece (rig, &body, cin.meat_uv_box, pieces, 12u);
	Check (np == 6, "Classic Knight body dismembers into 6 anatomical pieces (head, 2 arms, 2 legs, torso)");
	for (int i = 0; i < np; i++)
		Check (pieces[i].surfaces[0].num_indices >= 18u && pieces[i].meat_cap.num_indices >= 9u,
		       "Each classic Knight dismembered piece has sealed 3D geometry and meat cap");

	QR_MeshCut_FreePiece (&body);
	QR_MeshCut_FreePieces (weaps, static_cast<uint32_t> (wc));
	QR_MeshCut_FreePieces (pieces, static_cast<uint32_t> (np));
	QR_Rig_Free (rig);
}

#ifdef QR_SOURCE_DIR
struct ClassicMdlSurface
{
	uint32_t              num_verts = 0u;
	std::vector<uint32_t> indices;
};

uint32_t ReadLeU32 (const uint8_t *p)
{
	uint32_t v = 0u;
	std::memcpy (&v, p, sizeof (v));
	return v;
}

int32_t ReadLeI32 (const uint8_t *p)
{
	int32_t v = 0;
	std::memcpy (&v, p, sizeof (v));
	return v;
}

bool SkipClassicMdlSkins (const std::vector<uint8_t> &buf, int nskins, int skin_bytes, size_t &off)
{
	for (int i = 0; i < nskins; i++)
	{
		if (off + 4u > buf.size ())
			return false;
		const int st = ReadLeI32 (buf.data () + off);
		off += 4u;
		if (st == 0)
			off += static_cast<size_t> (skin_bytes);
		else
		{
			if (off + 4u > buf.size ())
				return false;
			const int g = ReadLeI32 (buf.data () + off);
			if (g < 0 || g > 1024)
				return false;
			off += 4u + static_cast<size_t> (g) * (4u + static_cast<size_t> (skin_bytes));
		}
		if (off > buf.size ())
			return false;
	}
	return true;
}

struct ClassicMdlVEnt
{
	uint32_t vi;
	int      s, t;
};

uint32_t InternClassicMdlVert (std::vector<ClassicMdlVEnt> &vbo, uint32_t vi, int s, int tc)
{
	for (uint32_t v = 0u; v < vbo.size (); v++)
	{
		if (vbo[v].vi == vi && vbo[v].s == s && vbo[v].t == tc)
			return v;
	}
	vbo.push_back ({vi, s, tc});
	return static_cast<uint32_t> (vbo.size () - 1u);
}

bool ParseClassicMdlSurface (const std::vector<uint8_t> &buf, ClassicMdlSurface &out)
{
	if (buf.size () < 84u || ReadLeU32 (buf.data ()) != 0x4F504449u || ReadLeU32 (buf.data () + 4u) != 6u)
		return false;
	const int nskins = ReadLeI32 (buf.data () + 48u), sw = ReadLeI32 (buf.data () + 52u);
	const int sh = ReadLeI32 (buf.data () + 56u), nv = ReadLeI32 (buf.data () + 60u);
	const int nt = ReadLeI32 (buf.data () + 64u);
	if (nskins <= 0 || sw <= 0 || sh <= 0 || nv <= 0 || nt <= 0)
		return false;

	size_t off = 84u;
	if (!SkipClassicMdlSkins (buf, nskins, sw * sh, off) ||
	    off + static_cast<size_t> (nv) * 12u + static_cast<size_t> (nt) * 16u > buf.size ())
		return false;

	const uint8_t              *st_ptr = buf.data () + off;
	const uint8_t              *tri_ptr = st_ptr + static_cast<size_t> (nv) * 12u;
	std::vector<ClassicMdlVEnt> vbo;
	out.indices.assign (static_cast<size_t> (nt) * 3u, 0u);
	for (int t = 0; t < nt; t++)
	{
		const int fronts = ReadLeI32 (tri_ptr + t * 16);
		for (int j = 0; j < 3; j++)
		{
			const uint32_t vi = static_cast<uint32_t> (ReadLeI32 (tri_ptr + t * 16 + 4 + j * 4));
			int            s = ReadLeI32 (st_ptr + vi * 12 + 4);
			const int      tc = ReadLeI32 (st_ptr + vi * 12 + 8);
			if (!fronts && ReadLeI32 (st_ptr + vi * 12) != 0)
				s += sw / 2;
			out.indices[static_cast<size_t> (t) * 3u + static_cast<size_t> (2 - j)] =
			    InternClassicMdlVert (vbo, vi, s, tc);
		}
	}
	out.num_verts = static_cast<uint32_t> (vbo.size ());
	return out.num_verts > 0u;
}

bool LoadClassicMdlFromPak (const std::filesystem::path &pak, const std::string &target_qpath, ClassicMdlSurface &out)
{
	std::ifstream f (pak, std::ios::binary);
	if (!f.good ())
		return false;
	uint8_t hdr[12] {};
	f.read (reinterpret_cast<char *> (hdr), 12);
	if (!f.good () || std::memcmp (hdr, "PACK", 4) != 0)
		return false;
	const uint32_t       dofs = ReadLeU32 (hdr + 4u), dlen = ReadLeU32 (hdr + 8u);
	std::vector<uint8_t> dir (dlen);
	f.seekg (dofs);
	f.read (reinterpret_cast<char *> (dir.data ()), dlen);
	for (size_t i = 0u; i + 64u <= dlen; i += 64u)
	{
		char qbuf[57] {};
		std::memcpy (qbuf, dir.data () + i, 56u);
		if (target_qpath != qbuf)
			continue;
		const uint32_t       pos = ReadLeU32 (dir.data () + i + 56u), len = ReadLeU32 (dir.data () + i + 60u);
		std::vector<uint8_t> buf (len);
		f.seekg (pos);
		f.read (reinterpret_cast<char *> (buf.data ()), len);
		return ParseClassicMdlSurface (buf, out);
	}
	return false;
}

qr_rig_t *LoadBakedQrigForClassicMdl (const std::filesystem::path &rigs_dir, const std::string &stem,
                                      const ClassicMdlSurface &surf)
{
	const qr_rig_surf_slice_t sl {0u, surf.num_verts, static_cast<uint32_t> (surf.indices.size ()),
	                              surf.indices.data ()};
	const uint64_t            hash = QR_Rig_ComputeTopologyHash (surf.num_verts, 1u, &sl);
	char                      exact_name[96] {};
	std::snprintf (exact_name, sizeof (exact_name), "%s_%016llx.qrig", stem.c_str (),
	               static_cast<unsigned long long> (hash));
	const std::filesystem::path exact_path = rigs_dir / exact_name;
	if (std::filesystem::is_regular_file (exact_path))
	{
		std::ifstream        f (exact_path, std::ios::binary | std::ios::ate);
		const std::streamoff sz = f.tellg ();
		f.seekg (0);
		std::vector<uint8_t> bytes (sz > 0 ? static_cast<size_t> (sz) : 0u);
		if (sz > 0)
			f.read (reinterpret_cast<char *> (bytes.data ()), sz);
		return QR_Rig_Deserialize (bytes.data (), bytes.size (), hash, surf.num_verts);
	}

	const std::string prefix = stem + "_";
	for (const auto &ent : std::filesystem::directory_iterator (rigs_dir))
	{
		if (ent.path ().filename ().string ().rfind (prefix, 0) != 0u)
			continue;
		std::ifstream        f (ent.path (), std::ios::binary | std::ios::ate);
		const std::streamoff sz = f.tellg ();
		f.seekg (0);
		std::vector<uint8_t> bytes (sz > 0 ? static_cast<size_t> (sz) : 0u);
		if (sz > 0)
			f.read (reinterpret_cast<char *> (bytes.data ()), sz);
		return QR_Rig_Deserialize (bytes.data (), bytes.size (), hash, surf.num_verts);
	}
	return nullptr;
}

#ifdef QR_SOURCE_DIR
struct ClassicTestPaths
{
	std::filesystem::path yaml_path;
	std::filesystem::path pak0;
	std::filesystem::path pak1;
	std::filesystem::path rigs;
};

bool ResolveClassicTestPaths (ClassicTestPaths &out)
{
	const std::filesystem::path src (QR_SOURCE_DIR);
	out.yaml_path = src / "build" / "linux-debug" / "id1" / "qray.dismember.yaml";
	out.pak0 = src / "build" / "linux-debug" / "id1" / "pak0.pak";
	out.pak1 = src / "build" / "linux-debug" / "id1" / "pak1.pak";
	out.rigs = src / "gfx" / "rigs";
	return std::filesystem::is_regular_file (out.yaml_path) && std::filesystem::is_regular_file (out.pak0) &&
	       std::filesystem::is_directory (out.rigs);
}

int LoadUserYamlPresetsForTest (const std::filesystem::path &yaml_path)
{
	std::ifstream        yf (yaml_path, std::ios::binary | std::ios::ate);
	const std::streamoff ysz = yf.tellg ();
	yf.seekg (0);
	std::string ybuf (ysz > 0 ? static_cast<size_t> (ysz) : 0u, '\0');
	if (ysz > 0)
		yf.read (ybuf.data (), ysz);
	QR_DismemberPresets_Init ();
	QR_DismemberPresets_Clear ();
	return QR_DismemberPresets_LoadYamlBuffer (ybuf.data (), ybuf.size (), 0u);
}
#endif

struct ClassicMdlSpawnMesh
{
	std::vector<QrVertex> tpl;
	std::vector<float>    ref_xyz;
	qr_cut_surf_in_t      surf_in {};
};

void BuildClassicMdlSpawnMesh (const ClassicMdlSurface &surf, const qr_rig_t *rig, ClassicMdlSpawnMesh &out)
{
	out.tpl.assign (surf.num_verts, QrVertex {});
	out.ref_xyz.assign (static_cast<size_t> (surf.num_verts) * 3u, 0.0f);
	for (uint32_t v = 0u; v < surf.num_verts; v++)
	{
		std::memcpy (out.tpl[v].position, rig->vert_skins[v].bind_pos, sizeof (out.tpl[v].position));
		std::memcpy (out.ref_xyz.data () + static_cast<size_t> (v) * 3u, rig->vert_skins[v].bind_pos,
		             3u * sizeof (float));
		out.tpl[v].normal[2] = 1.0f;
		out.tpl[v].packedColor = 0xFFFFFFFFu;
	}
	out.surf_in = {0u, surf.num_verts, static_cast<uint32_t> (surf.indices.size ()), surf.indices.data ()};
}

struct ClassicModelExpectation
{
	const char *stem;
	bool        is_large;
	int         exp_weapons;
	int         exp_pieces;
};

float ComputePieceOuterAreaTest (const qr_cut_piece_t &piece)
{
	double total = 0.0;
	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
	{
		const qr_cut_surface_t &ss = piece.surfaces[s];
		for (uint32_t i = 0u; i + 2u < ss.num_indices; i += 3u)
		{
			const uint32_t i0 = ss.indices[i], i1 = ss.indices[i + 1u], i2 = ss.indices[i + 2u];
			if (i0 >= ss.num_verts || i1 >= ss.num_verts || i2 >= ss.num_verts)
				continue;
			const float *p0 = ss.verts[i0].skin.bind_pos;
			const float *p1 = ss.verts[i1].skin.bind_pos;
			const float *p2 = ss.verts[i2].skin.bind_pos;
			const float  ax = p1[0] - p0[0], ay = p1[1] - p0[1], az = p1[2] - p0[2];
			const float  bx = p2[0] - p0[0], by = p2[1] - p0[1], bz = p2[2] - p0[2];
			const float  cx = ay * bz - az * by, cy = az * bx - ax * bz, cz = ax * by - ay * bx;
			total += 0.5 * std::sqrt (static_cast<double> (cx * cx + cy * cy + cz * cz));
		}
	}
	return static_cast<float> (total);
}

bool AssertClassicZoneGridSide (const char *stem, const char *side, const qr_cut_piece_t *pieces, int count,
                                float &out_rem_z)
{
	bool has_rem = false;
	for (int i = 0; i < count; i++)
	{
		Check (pieces[i].surfaces && pieces[i].surfaces[0].num_indices >= 9u && pieces[i].meat_cap.num_indices >= 3u,
		       (std::string (stem) + " " + side + " grid piece valid").c_str ());
		if (pieces[i].root_part == 0)
		{
			out_rem_z = pieces[i].bind_com_qu[2];
			has_rem = true;
		}
	}
	return has_rem;
}

void AssertClassicSmallMediumCut (const char *stem, const qr_rig_t *rig, const qr_cut_piece_t &body,
                                  const ClassicModelExpectation &exp)
{
	Check (rig->is_native_md5 == 0u, (std::string (stem) + " .qrig rig flagged non-MD5").c_str ());
	const float total_area = ComputePieceOuterAreaTest (body);
	qr_cut_piece_t pieces[QR_CUT_MAX_PIECES] {};
	const float    uv_box[4] = {0.14f, 0.25f, 0.36f, 0.75f};
	const int      min_exp = (std::strcmp (stem, "fish") == 0 || std::strcmp (stem, "eel2") == 0) ? 2 : 3;
	const int      np = QR_MeshCut_DismemberPieceMdlGrid (rig, &body, QR_DISMEMBER_FULL, 0x13579u, uv_box, pieces,
	                                                       QR_CUT_MAX_PIECES);
	Check (np >= min_exp && np <= 14, (std::string (stem) + " MDL 2x2x2 grid piece count").c_str ());
	for (int i = 0; i < np; i++)
	{
		Check (pieces[i].surfaces && pieces[i].surfaces[0].num_indices >= 9u,
		       (std::string (stem) + " grid piece has 3D surface geometry").c_str ());
		Check (pieces[i].meat_cap.num_indices >= 3u,
		       (std::string (stem) + " grid piece has sealed meat cap (>= 1 tri)").c_str ());
		Check (ComputePieceOuterAreaTest (pieces[i]) >= 0.042f * total_area,
		       (std::string (stem) + " grid piece filtered against tiny slivers").c_str ());
	}
	QR_MeshCut_FreePieces (pieces, static_cast<uint32_t> (np));

	qr_cut_piece_t upper[QR_CUT_MAX_PIECES] {}, lower[QR_CUT_MAX_PIECES] {};
	const int      nu = QR_MeshCut_DismemberPieceMdlGrid (rig, &body, QR_DISMEMBER_UPPER, 0x2468u, uv_box, upper,
	                                                       QR_CUT_MAX_PIECES);
	const int      nl = QR_MeshCut_DismemberPieceMdlGrid (rig, &body, QR_DISMEMBER_LOWER, 0x2468u, uv_box, lower,
	                                                       QR_CUT_MAX_PIECES);
	Check (nu >= 2 && nl >= 2, (std::string (stem) + " zonal MDL grid cuts succeed").c_str ());
	float      rem_u_z = 0.0f, rem_l_z = 0.0f;
	const bool has_u = AssertClassicZoneGridSide (stem, "upper", upper, nu, rem_u_z);
	const bool has_l = AssertClassicZoneGridSide (stem, "lower", lower, nl, rem_l_z);
	if (has_u && has_l && exp.exp_pieces >= 6)
	{
		Check (rem_l_z > rem_u_z + 4.0f,
		       (std::string (stem) + " lower-zone cut preserves upper remnant vs upper-zone cut").c_str ());
	}
	QR_MeshCut_FreePieces (upper, static_cast<uint32_t> (nu));
	QR_MeshCut_FreePieces (lower, static_cast<uint32_t> (nl));
}

void AssertClassicLargeCut (const char *stem, const qr_rig_t *rig, const qr_cut_mesh_in_t &cin,
                            const qr_cut_piece_t &body, int exp_sev)
{
	(void)cin;
	(void)exp_sev;
	const float total_area = ComputePieceOuterAreaTest (body);
	const float uv_box[4] = {0.14f, 0.25f, 0.36f, 0.75f};
	const float hits[3][3] = {
		{10.0f, 22.0f, 12.0f},
		{-8.0f, -18.0f, -14.0f},
		{40.0f, 0.0f, 32.0f},
	};
	for (int h = 0; h < 3; h++)
	{
		qr_cut_piece_t            surv {}, secs[8] {};
		uint64_t                  dmask = 0ull;
		const qr_cut_sector_req_t sreq {rig, &body, nullptr, hits[h], uv_box, 0x99u + static_cast<uint32_t> (h)};
		qr_cut_sector_out_t       sout {&surv, secs, &dmask, 8u};
		const int                 sc = QR_MeshCut_SeverMdlImpactSector (&sreq, &sout);
		Check (sc >= 1, (std::string (stem) + " large MDL impact sector severs >= 1 piece").c_str ());
		if (sc >= 1)
		{
			const float body_area = ComputePieceOuterAreaTest (surv);
			float       sec_area = 0.0f;
			for (int i = 0; i < sc; i++)
			{
				const float a = ComputePieceOuterAreaTest (secs[i]);
				sec_area += a;
				Check (secs[i].surfaces && secs[i].surfaces[0].num_indices >= 18u &&
				           secs[i].meat_cap.num_indices >= 3u && a >= 0.05f * total_area,
				       (std::string (stem) + " severed MDL sector valid and >= 5% area").c_str ());
			}
			Check (surv.surfaces && surv.surfaces[0].num_indices >= 36u && surv.meat_cap.num_indices >= 3u &&
			           body_area >= 0.45f * total_area && sec_area >= 0.09f * total_area &&
			           sec_area <= 0.50f * total_area,
			       (std::string (stem) + " large MDL surviving body & sector area in valid range").c_str ());
		}
		QR_MeshCut_FreePiece (&surv);
		QR_MeshCut_FreePieces (secs, static_cast<uint32_t> (sc > 0 ? sc : 0));
	}
}

void VerifySingleClassicId1Mdl (const std::filesystem::path &pak0, const std::filesystem::path &pak1,
                                const std::filesystem::path &rigs_dir, const ClassicModelExpectation &exp)
{
	ClassicMdlSurface surf;
	const std::string qpath = std::string ("progs/") + exp.stem + ".mdl";
	if (!LoadClassicMdlFromPak (pak0, qpath, surf) && !LoadClassicMdlFromPak (pak1, qpath, surf))
		return;

	qr_rig_t *rig = LoadBakedQrigForClassicMdl (rigs_dir, exp.stem, surf);
	Check (rig != nullptr, (std::string ("Deserialized baked rig for classic ") + exp.stem).c_str ());
	if (!rig)
		return;

	std::vector<QrVertex> tpl (surf.num_verts, QrVertex {});
	for (uint32_t v = 0u; v < surf.num_verts; v++)
		std::memcpy (tpl[v].position, rig->vert_skins[v].bind_pos, sizeof (tpl[v].position));

	qr_cut_surf_in_t sin {0u, surf.num_verts, static_cast<uint32_t> (surf.indices.size ()), surf.indices.data ()};
	qr_cut_mesh_in_t cin {rig, tpl.data (), surf.num_verts, &sin, 1u, {0.14f, 0.25f, 0.36f, 0.75f}};
	qr_cut_piece_t   body {}, weaps[8] {};
	int              mod = 0;
	Check (QR_MeshCut_BuildInitialPiece (&cin, &body) == 1, (std::string (exp.stem) + " initial piece").c_str ());
	const int wc = QR_MeshCut_ExtractDetachedWeapons (rig, &body, weaps, 8u, &mod);
	Check (wc == exp.exp_weapons, (std::string (exp.stem) + " exact detached weapon count").c_str ());
	for (int w = 0; w < wc; w++)
		Check (weaps[w].meat_cap.num_indices == 0u, (std::string (exp.stem) + " weapon uncapped").c_str ());

	if (std::strcmp (exp.stem, "shambler") == 0)
	{
		for (uint32_t p = 0u; p < rig->num_parts; p++)
		{
			if (rig->bones[rig->parts[p].bone_index].semantic_tag == QR_BONE_HEAD)
				Check (rig->parts[p].severable == 0u, "shambler head part must remain non-severable");
		}
	}

	if (exp.is_large)
		AssertClassicLargeCut (exp.stem, rig, cin, body, exp.exp_pieces);
	else
		AssertClassicSmallMediumCut (exp.stem, rig, body, exp);

	QR_MeshCut_FreePiece (&body);
	QR_MeshCut_FreePieces (weaps, static_cast<uint32_t> (wc));
	QR_Rig_Free (rig);
}
#endif

void TestAllTwelveClassicId1MdlDismemberment ()
{
#ifdef QR_SOURCE_DIR
	const std::filesystem::path src (QR_SOURCE_DIR);
	const std::filesystem::path pak0 = src / "build" / "linux-debug" / "id1" / "pak0.pak";
	const std::filesystem::path pak1 = src / "build" / "linux-debug" / "id1" / "pak1.pak";
	const std::filesystem::path rigs = src / "gfx" / "rigs";
	if (!std::filesystem::is_regular_file (pak0) || !std::filesystem::is_directory (rigs))
		return;

	static const ClassicModelExpectation kModels[12] = {
		{"soldier", false, 1, 6},  {"dog", false, 0, 7},      {"enforcer", false, 1, 6},
		{"knight", false, 1, 6},   {"demon", false, 0, 7},    {"zombie", false, 0, 6},
		{"wizard", false, 0, 5},   {"fish", false, 0, 3},     {"ogre", true, 2, 5},
		{"hknight", true, 1, 5},   {"shambler", true, 0, 4},  {"shalrath", true, 0, 6},
	};
	for (const auto &exp : kModels)
		VerifySingleClassicId1Mdl (pak0, pak1, rigs, exp);
#endif
}

std::filesystem::path FindSteamQuakeRoot ()
{
#ifdef _WIN32
	return {};
#else
	static const char *const kRelDirs[] = {
		".local/share/Steam/steamapps/common/Quake",
		".steam/steam/steamapps/common/Quake",
		".steam/root/steamapps/common/Quake",
	};
	const char *home = std::getenv ("HOME");
	if (!home || !home[0])
		return {};
	for (const char *rel : kRelDirs)
	{
		const std::filesystem::path cand = std::filesystem::path (home) / rel;
		if (std::filesystem::is_directory (cand))
			return cand;
	}
	return {};
#endif
}

void VerifyAddonPackModels (const std::filesystem::path &pak, const std::filesystem::path &rigs,
                            const ClassicModelExpectation *cases, size_t count)
{
	if (!std::filesystem::is_regular_file (pak))
		return;
	for (size_t i = 0u; i < count; i++)
		VerifySingleClassicId1Mdl (pak, pak, rigs, cases[i]);
}

void TestAddonMonsterRulesAndMdlDismemberment ()
{
	QR_MonsterRules_InitDefaults ();

	/* Hipnotic (Scourge of Armagon) classification & exclusion rules */
	Check (QR_Monster_IsExcludedBoss ("progs/grem.mdl", "monster_gremlin", 0) == 0, "Gremlin not excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/scor.mdl", "monster_scourge", 0) == 0, "Scourge not excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/ogre.mdl", "monster_ogre_marksman", 0) == 0,
	       "Ogre marksman not excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/armabody.mdl", "monster_armagon", 0) == 1, "Armagon excluded");
	Check (QR_Model_CanUseRagdoll ("progs/grem.mdl", 0) == 1, "Gremlin ragdollable");
	Check (QR_Model_CanUseRagdoll ("progs/scor.mdl", 0) == 1, "Scourge ragdollable");
	Check (QR_Model_CanUseRagdoll ("progs/spikmine.mdl", 0) == 0, "Spike mine excluded from ragdoll");
	Check (QR_Model_CanUseRagdoll ("progs/proxbomb.mdl", 0) == 0, "Prox bomb excluded from ragdoll");
	Check (QR_Model_CanUseRagdoll ("progs/player.mdl", 0) == 0, "Player/decoy excluded from ragdoll");
	Check (QR_Monster_GetTier ("progs/grem.mdl", "monster_gremlin", nullptr) == QR_MONSTER_TIER_MEDIUM,
	       "Gremlin MEDIUM tier");
	Check (QR_Monster_GetTier ("progs/scor.mdl", "monster_scourge", nullptr) == QR_MONSTER_TIER_MEDIUM,
	       "Scourge MEDIUM tier");
	Check (QR_Monster_GetTier ("progs/ogre.mdl", "monster_ogre_marksman", nullptr) == QR_MONSTER_TIER_LARGE,
	       "Ogre marksman LARGE tier");

	/* Rogue (Dissolution of Eternity) classification & exclusion rules */
	Check (QR_Monster_IsExcludedBoss ("progs/eel2.mdl", "monster_eel", 0) == 0, "Eel not excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/wrath.mdl", "monster_wrath", 0) == 0, "Wrath not excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/mummy.mdl", "monster_mummy", 0) == 0, "Mummy not excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/morph_az.mdl", "monster_morph", 0) == 0, "Guardian Azoth not excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/morph_eg.mdl", "monster_morph", 0) == 0, "Guardian Egypt not excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/morph_gr.mdl", "monster_morph", 0) == 0, "Guardian Greek not excluded");
	Check (QR_Model_CanUseRagdoll ("progs/eel2.mdl", 0) == 1, "Eel ragdollable");
	Check (QR_Model_CanUseRagdoll ("progs/wrath.mdl", 0) == 1, "Wrath ragdollable");
	Check (QR_Model_CanUseRagdoll ("progs/mummy.mdl", 0) == 1, "Mummy ragdollable");
	Check (QR_Model_CanUseRagdoll ("progs/morph_az.mdl", 0) == 1, "Guardian Azoth ragdollable");
	Check (QR_Model_CanUseRagdoll ("progs/sword.mdl", 0) == 0, "Phantom sword excluded from ragdoll");
	Check (QR_Model_CanUseRagdoll ("progs/statgib1.mdl", 0) == 0, "Statue gib excluded from ragdoll");
	Check (QR_Model_CanUseRagdoll ("progs/wrthgib1.mdl", 0) == 0, "Wrath gib excluded from ragdoll");
	Check (QR_Model_CanUseRagdoll ("progs/eelgib.mdl", 0) == 0, "Eel gib excluded from ragdoll");
	Check (QR_Monster_GetTier ("progs/eel2.mdl", "monster_eel", nullptr) == QR_MONSTER_TIER_MEDIUM, "Eel MEDIUM tier");
	Check (QR_Monster_GetTier ("progs/wrath.mdl", "monster_wrath", nullptr) == QR_MONSTER_TIER_MEDIUM,
	       "Wrath MEDIUM tier");
	Check (QR_Monster_GetTier ("progs/mummy.mdl", "monster_mummy", nullptr) == QR_MONSTER_TIER_MEDIUM,
	       "Mummy MEDIUM tier");
	Check (QR_Monster_GetTier ("progs/morph_az.mdl", "monster_morph", nullptr) == QR_MONSTER_TIER_LARGE,
	       "Guardian Azoth LARGE tier");
	Check (QR_Monster_GetTier ("progs/morph_eg.mdl", "monster_morph", nullptr) == QR_MONSTER_TIER_LARGE,
	       "Guardian Egypt LARGE tier");
	Check (QR_Monster_GetTier ("progs/morph_gr.mdl", "monster_morph", nullptr) == QR_MONSTER_TIER_LARGE,
	       "Guardian Greek LARGE tier");
	QR_MonsterRules_Shutdown ();

#ifdef QR_SOURCE_DIR
	const std::filesystem::path steam_root = FindSteamQuakeRoot ();
	const std::filesystem::path rigs = std::filesystem::path (QR_SOURCE_DIR) / "gfx" / "rigs";
	if (!steam_root.empty () && std::filesystem::is_directory (rigs))
	{
		static const ClassicModelExpectation kHipModels[2] = {
			{"grem", false, 0, 6},
			{"scor", false, 0, 6},
		};
		VerifyAddonPackModels (steam_root / "hipnotic" / "pak0.pak", rigs, kHipModels, 2u);

		static const ClassicModelExpectation kRogueModels[10] = {
			{"eel2", false, 0, 4},     {"wrath", false, 0, 5},    {"mummy", false, 0, 6},
			{"morph_az", true, 1, 5},  {"morph_eg", true, 1, 5},  {"morph_gr", true, 1, 5},
			{"knight", false, 1, 6},   {"hknight", true, 1, 5},   {"ogre", true, 2, 5},
			{"zombie", false, 0, 6},
		};
		VerifyAddonPackModels (steam_root / "rogue" / "pak0.pak", rigs, kRogueModels, 10u);
	}
#endif
}

void TestZonalSmallMediumDismemberment (const HumanoidFixture &fx)
{
	qr_cut_mesh_in_t cin {fx.rig, fx.tpl_verts.data (), static_cast<uint32_t> (fx.tpl_verts.size ()),
	                      &fx.surf_slice, 1u, {0.18f, 0.22f, 0.42f, 0.78f}};
	qr_cut_piece_t   torso {};
	Check (QR_MeshCut_BuildInitialPiece (&cin, &torso) == 1, "Zonal test initial piece built");

	auto check_pieces = [] (const qr_cut_piece_t *pieces, int n, const char *label) {
		int roots = 0;
		for (int i = 0; i < n; i++)
		{
			Check (pieces[i].surfaces && pieces[i].surfaces[0].num_indices >= 9u, label);
			Check (pieces[i].meat_cap.num_indices >= 9u, label);
			if (pieces[i].root_part == 0)
				roots++;
		}
		Check (roots == 1, "Zonal dismemberment produces exactly 1 connected remnant piece");
	};

	qr_cut_piece_t upper[16] {};
	const int      nu = QR_MeshCut_DismemberPieceZone (fx.rig, &torso, QR_DISMEMBER_UPPER, cin.meat_uv_box, upper, 16u);
	Check (nu == 4, "Upper-zone dismemberment yields 4 pieces (head + 2 arms + connected lower torso)");
	check_pieces (upper, nu, "Upper-zone piece geometry and cap valid");
	QR_MeshCut_FreePieces (upper, static_cast<uint32_t> (nu));

	qr_cut_piece_t lower[16] {};
	const int      nl = QR_MeshCut_DismemberPieceZone (fx.rig, &torso, QR_DISMEMBER_LOWER, cin.meat_uv_box, lower, 16u);
	Check (nl == 3, "Lower-zone dismemberment yields 3 pieces (2 legs + connected upper torso)");
	check_pieces (lower, nl, "Lower-zone piece geometry and cap valid");
	QR_MeshCut_FreePieces (lower, static_cast<uint32_t> (nl));

	qr_cut_piece_t full[16] {};
	const int      nf = QR_MeshCut_DismemberPieceZone (fx.rig, &torso, QR_DISMEMBER_FULL, cin.meat_uv_box, full, 16u);
	Check (nf == 6, "Full-zone dismemberment yields 6 pieces (5 limbs + torso)");
	check_pieces (full, nf, "Full-zone piece geometry and cap valid");
	QR_MeshCut_FreePieces (full, static_cast<uint32_t> (nf));

	QR_MeshCut_FreePiece (&torso);
}

void TestShamblerRuleAndTinySliverGuard (const HumanoidFixture &fx)
{
	uint8_t *blob = nullptr;
	size_t   sz = 0u;
	Check (QR_Rig_Serialize (fx.rig, &blob, &sz) == 1 && blob != nullptr, "Serialize rig for shambler rule check");
	if (!blob)
		return;

	qr_rig_t *copy = QR_Rig_Deserialize (blob, sz, fx.rig->mesh_topology_hash, fx.rig->num_vbo_verts);
	QR_Rig_FreeBuffer (blob);
	Check (copy != nullptr, "Deserialized rig copy for shambler rule check");
	if (!copy)
		return;

	QR_Rig_ApplyQuakeRules (copy, "progs/shambler.mdl");
	int sev_limbs = 0;
	int sev_head = 0;
	for (uint32_t p = 0u; p < copy->num_parts; p++)
	{
		if (!copy->parts[p].severable)
			continue;
		if (copy->bones[copy->parts[p].bone_index].semantic_tag == QR_BONE_HEAD)
			sev_head++;
		else
			sev_limbs++;
	}
	Check (sev_head == 0 && sev_limbs == 4, "Shambler rule keeps 4 limbs severable and clears head severability");
	QR_Rig_Free (copy);
}

void TestMdlGridDisconnectedIslandsAndTrimmedMeatCaps ()
{
	std::vector<qr_md5_vert_in_t>   verts;
	std::vector<qr_md5_weight_in_t> weights;
	std::vector<uint32_t>           indices;
	AppendTriBox ({{-18.0f, -18.0f, -18.0f}, {-6.0f, 18.0f, 18.0f}, 0u}, verts, weights, indices);
	AppendTriBox ({{6.0f, -18.0f, -18.0f}, {18.0f, 18.0f, 18.0f}, 0u}, verts, weights, indices);

	std::vector<QrVertex> tpl (verts.size (), QrVertex {});
	for (size_t i = 0u; i < verts.size (); i++)
	{
		std::memcpy (tpl[i].position, verts[i].bind_pos, sizeof (tpl[i].position));
		tpl[i].normal[2] = 1.0f;
	}
	qr_cut_surf_in_t sin {0u, static_cast<uint32_t> (tpl.size ()), static_cast<uint32_t> (indices.size ()),
	                      indices.data ()};
	qr_cut_mesh_in_t cin {nullptr, tpl.data (), static_cast<uint32_t> (tpl.size ()), &sin, 1u,
	                      {0.18f, 0.22f, 0.42f, 0.78f}};
	qr_cut_piece_t   init {};
	Check (QR_MeshCut_BuildInitialPiece (&cin, &init) == 1, "Unrigged multi-island MDL initial piece built");

	qr_cut_piece_t pieces[QR_CUT_MAX_PIECES] {};
	const int      np = QR_MeshCut_DismemberPieceMdlGrid (nullptr, &init, QR_DISMEMBER_FULL, 0x777u, cin.meat_uv_box,
	                                                       pieces, QR_CUT_MAX_PIECES);
	Check (np == 8, "Two separated blocks in 2x2x2 oblique grid split into 8 capped islands");
	for (int i = 0; i < np; i++)
	{
		Check (pieces[i].surfaces && pieces[i].surfaces[0].num_indices >= 12u && pieces[i].meat_cap.num_indices >= 9u,
		       "Split grid island has valid surfaces and trimmed meat cap");
		const qr_cut_surface_t &ss = pieces[i].surfaces[0];
		float                   smin[3] {1e30f, 1e30f, 1e30f}, smax[3] {-1e30f, -1e30f, -1e30f};
		for (uint32_t v = 0u; v < ss.num_verts; v++)
		{
			for (int a = 0; a < 3; a++)
			{
				smin[a] = std::min (smin[a], ss.verts[v].skin.bind_pos[a]);
				smax[a] = std::max (smax[a], ss.verts[v].skin.bind_pos[a]);
			}
		}
		bool cap_within_bounds = true;
		for (uint32_t v = 0u; v < pieces[i].meat_cap.num_verts; v++)
		{
			for (int a = 0; a < 3; a++)
			{
				const float p = pieces[i].meat_cap.verts[v].skin.bind_pos[a];
				if (p < smin[a] - 0.35f || p > smax[a] + 0.35f)
					cap_within_bounds = false;
			}
		}
		Check (cap_within_bounds, "Intersecting grid planes trim prior gib3 meat caps cleanly inside piece bounds");
	}
	QR_MeshCut_FreePiece (&init);
	QR_MeshCut_FreePieces (pieces, static_cast<uint32_t> (np));
}

struct TestBoxSpec
{
	float cx;
	float cy;
	float cz;
	float hx;
	float hy;
	float hz;
};

void AppendTestBox (std::vector<QrVertex> &verts, std::vector<uint32_t> &inds, const TestBoxSpec &b)
{
	static const float kSign[8][3] = {
		{-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
		{-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1},
	};
	static const uint32_t kTris[36] = {
		0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4,
		2, 3, 7, 2, 7, 6, 1, 2, 6, 1, 6, 5, 3, 0, 4, 3, 4, 7,
	};
	const uint32_t base = static_cast<uint32_t> (verts.size ());
	for (int i = 0; i < 8; i++)
	{
		QrVertex v {};
		v.position[0] = b.cx + kSign[i][0] * b.hx;
		v.position[1] = b.cy + kSign[i][1] * b.hy;
		v.position[2] = b.cz + kSign[i][2] * b.hz;
		v.normal[2] = 1.0f;
		v.packedColor = 0xFFFFFFFFu;
		verts.push_back (v);
	}
	for (uint32_t idx : kTris)
		inds.push_back (base + idx);
}

void CheckRoundTrippedPresetCuts (const qr_dismember_preset_t *got)
{
	Check (got->tier_override == QR_TIER_OVR_LARGE && got->ref_frame == 4 && got->num_cuts == 2u,
	       "Preset tier, ref_frame, and cut count preserved");
	Check (std::strcmp (got->cuts[0].name, "left_arm") == 0 && got->cuts[0].kind == QR_CUT_KIND_LIMB &&
	           got->cuts[0].zone == QR_CUT_ZONE_UPPER,
	       "Cut[0] name, kind, and zone round-tripped cleanly");
	Check (std::fabs (got->cuts[0].half_size[0] - 9.0f) < 1e-3f &&
	           std::fabs (got->cuts[0].depth - 20.0f) < 1e-3f && got->cuts[0].has_rot == 0u,
	       "Cut[0] dimensions round-tripped accurately without spurious rot");
	Check (std::strcmp (got->cuts[1].name, "rifle") == 0 && got->cuts[1].parent_piece == 1 &&
	           got->cuts[1].kind == QR_CUT_KIND_WEAPON && got->cuts[1].zone == QR_CUT_ZONE_FULL_ONLY &&
	           got->cuts[1].has_rot == 1u,
	       "Cut[1] parent_piece, kind, zone, and has_rot round-tripped accurately");
	Check (std::fabs (got->cuts[1].rot_deg[0] - 35.0f) < 0.05f &&
	           std::fabs (got->cuts[1].rot_deg[1] - 120.0f) < 0.05f &&
	           std::fabs (got->cuts[1].rot_deg[2] - 245.0f) < 0.05f,
	       "Cut[1] 3-axis rot round-tripped accurately");
}

void TestDismemberPresetYamlRoundTrip ()
{
	QR_DismemberPresets_Init ();
	QR_DismemberPresets_Clear ();

	qr_dismember_preset_t in {};
	std::snprintf (in.model_name, sizeof (in.model_name), "progs/soldier.mdl");
	in.topology_hash = 0x123456789ABCDEF0ULL;
	in.tier_override = QR_TIER_OVR_LARGE;
	in.source_scope = 1;
	in.ref_frame = 4;
	in.num_cuts = 2;

	QR_DismemberPresets_InitDefaultCut (&in.cuts[0], 0);
	std::snprintf (in.cuts[0].name, sizeof (in.cuts[0].name), "left_arm");
	in.cuts[0].kind = QR_CUT_KIND_LIMB;
	in.cuts[0].zone = QR_CUT_ZONE_UPPER;
	in.cuts[0].pos[0] = 2.5f;
	in.cuts[0].pos[1] = 10.0f;
	in.cuts[0].pos[2] = 18.0f;
	in.cuts[0].normal[0] = 0.0f;
	in.cuts[0].normal[1] = 1.0f;
	in.cuts[0].normal[2] = 0.0f;
	in.cuts[0].half_size[0] = 9.0f;
	in.cuts[0].half_size[1] = 11.0f;
	in.cuts[0].depth = 20.0f;

	QR_DismemberPresets_InitDefaultCut (&in.cuts[1], 1);
	std::snprintf (in.cuts[1].name, sizeof (in.cuts[1].name), "rifle");
	in.cuts[1].parent_piece = 1;
	in.cuts[1].kind = QR_CUT_KIND_WEAPON;
	in.cuts[1].zone = QR_CUT_ZONE_FULL_ONLY;
	in.cuts[1].rot_deg[0] = 35.0f;
	in.cuts[1].rot_deg[1] = 120.0f;
	in.cuts[1].rot_deg[2] = 245.0f;
	in.cuts[1].has_rot = 1u;

	Check (QR_DismemberPresets_Upsert (&in) == 1, "Dismember preset Upsert succeeds");

	char  *yaml_text = nullptr;
	size_t yaml_len = 0u;
	Check (QR_DismemberPresets_FormatYaml (1, &yaml_text, &yaml_len) == 1 && yaml_text != nullptr && yaml_len > 20u,
	       "FormatYaml produces non-empty YAML");

	QR_DismemberPresets_Clear ();
	Check (QR_DismemberPresets_LoadYamlBuffer (yaml_text, yaml_len, 1) > 0, "LoadYamlBuffer parses saved YAML");
	QR_DismemberPresets_FreeBuffer (yaml_text);

	const qr_dismember_preset_t *got = QR_DismemberPresets_Find ("progs/soldier.mdl", in.topology_hash);
	Check (got != nullptr, "Round-tripped preset found by normalized name + hash");
	if (got)
		CheckRoundTrippedPresetCuts (got);
	QR_DismemberPresets_Shutdown ();
}

void TestBoundedPlaneAndRefFrameInvariance ()
{
	std::vector<QrVertex> verts;
	std::vector<uint32_t> inds;
	// Torso + Left Arm (+Y) + Right Arm (-Y), sharing Z = 20 height
	AppendTestBox (verts, inds, {0.0f, 0.0f, 20.0f, 6.0f, 6.0f, 12.0f});
	AppendTestBox (verts, inds, {0.0f, 16.0f, 20.0f, 4.0f, 10.0f, 4.0f});
	AppendTestBox (verts, inds, {0.0f, -16.0f, 20.0f, 4.0f, 10.0f, 4.0f});

	std::vector<float> ref_xyz (verts.size () * 3u);
	for (size_t i = 0; i < verts.size (); i++)
	{
		ref_xyz[i * 3 + 0] = verts[i].position[0];
		ref_xyz[i * 3 + 1] = verts[i].position[1];
		ref_xyz[i * 3 + 2] = verts[i].position[2];
	}

	qr_cut_surf_in_t sin {0u, static_cast<uint32_t> (verts.size ()), static_cast<uint32_t> (inds.size ()), inds.data ()};
	qr_cut_mesh_in_t cin {nullptr, verts.data (), static_cast<uint32_t> (verts.size ()), &sin, 1u,
	                      {0.14f, 0.25f, 0.36f, 0.75f}, ref_xyz.data ()};

	qr_cut_piece_t body {};
	Check (QR_MeshCut_BuildInitialPiece (&cin, &body) == 1, "Initial synthetic 2-arm body built");

	qr_cut_plane_def_t cut {};
	QR_DismemberPresets_InitDefaultCut (&cut, 0);
	cut.pos[0] = 0.0f;
	cut.pos[1] = 12.0f;
	cut.pos[2] = 20.0f;
	cut.normal[0] = 0.0f;
	cut.normal[1] = 1.0f;
	cut.normal[2] = 0.0f;
	cut.half_size[0] = 8.0f;
	cut.half_size[1] = 8.0f;
	cut.depth = 18.0f;

	qr_cut_piece_t kept {}, det {};
	Check (QR_MeshCut_SliceByBoundedPlane (nullptr, &body, &cut, cin.meat_uv_box, &kept, &det) == 1,
	       "Bounded plane cut succeeds on left arm only");
	Check (det.meat_cap.num_indices >= 3u && kept.meat_cap.num_indices >= 3u,
	       "Bounded plane produces sealed meat caps on both sides");

	// Verify right arm vertices (-Y) stayed exclusively inside kept and did not enter det
	float min_y_det = 1e9f, min_y_kept = 1e9f;
	for (uint32_t v = 0u; v < det.surfaces[0].num_verts; v++)
		min_y_det = std::min (min_y_det, det.surfaces[0].verts[v].ref_pos[1]);
	for (uint32_t v = 0u; v < kept.surfaces[0].num_verts; v++)
		min_y_kept = std::min (min_y_kept, kept.surfaces[0].verts[v].ref_pos[1]);
	Check (min_y_det >= 11.5f && min_y_kept <= -20.0f,
	       "Bounded card isolates +Y left arm while preserving -Y right arm in kept body");

	const uint32_t ref_kept_ni = kept.surfaces[0].num_indices;
	const uint32_t ref_det_ni = det.surfaces[0].num_indices;
	QR_MeshCut_FreePiece (&kept);
	QR_MeshCut_FreePiece (&det);
	QR_MeshCut_FreePiece (&body);

	// Deform animated vertices strongly while keeping ref_xyz fixed at ref_frame
	for (size_t i = 0; i < verts.size (); i++)
	{
		verts[i].position[0] += 18.0f;
		verts[i].position[2] += (verts[i].position[1] > 0.0f) ? 14.0f : -12.0f;
	}
	qr_cut_piece_t body_anim {}, kept_anim {}, det_anim {};
	Check (QR_MeshCut_BuildInitialPiece (&cin, &body_anim) == 1, "Deformed anim pose body built");
	Check (QR_MeshCut_SliceByBoundedPlane (nullptr, &body_anim, &cut, cin.meat_uv_box, &kept_anim, &det_anim) == 1,
	       "SliceByBoundedPlane succeeds on deformed anim pose");
	Check (kept_anim.surfaces[0].num_indices == ref_kept_ni && det_anim.surfaces[0].num_indices == ref_det_ni,
	       "Cuts evaluated in static ref_frame remain invariant across animated frames");

	// Zone & Weapon split check
	qr_dismember_preset_t preset {};
	std::snprintf (preset.model_name, sizeof (preset.model_name), "progs/test_zone.mdl");
	preset.num_cuts = 3;
	preset.cuts[0] = cut;
	preset.cuts[0].kind = QR_CUT_KIND_LIMB;
	preset.cuts[0].zone = QR_CUT_ZONE_UPPER;
	preset.cuts[1] = cut;
	preset.cuts[1].pos[1] = -12.0f;
	preset.cuts[1].normal[1] = -1.0f;
	preset.cuts[1].kind = QR_CUT_KIND_LIMB;
	preset.cuts[1].zone = QR_CUT_ZONE_LOWER;
	preset.cuts[2] = cut;
	preset.cuts[2].parent_piece = 1;
	preset.cuts[2].pos[1] = 20.0f;
	preset.cuts[2].kind = QR_CUT_KIND_WEAPON;
	preset.cuts[2].zone = QR_CUT_ZONE_FULL_ONLY;

	qr_cut_piece_t                 zpieces[8] {}, zweaps[4] {};
	int                            wc = 0;
	const qr_cut_preset_zone_req_t zreq1 {nullptr, &body_anim, &preset, cin.meat_uv_box, QR_DISMEMBER_UPPER};
	qr_cut_preset_zone_out_t       zout1 {zpieces, zweaps, &wc, 8u, 4u};
	const int                      zp = QR_MeshCut_ApplyPresetZone (&zreq1, &zout1);
	Check (zp == 2 && wc == 1,
	       "UPPER zone keeps lower branch attached to body while detaching upper cut and nested weapon prop");
	QR_MeshCut_FreePieces (zpieces, static_cast<uint32_t> (zp > 0 ? zp : 0));
	QR_MeshCut_FreePieces (zweaps, static_cast<uint32_t> (wc > 0 ? wc : 0));

	qr_dismember_preset_t preset_lower = preset;
	preset_lower.cuts[0].zone = QR_CUT_ZONE_LOWER;
	int                            wc_fb = 0;
	qr_cut_piece_t                 fb_pieces[8] {}, fb_weaps[4] {};
	const qr_cut_preset_zone_req_t zreq2 {nullptr, &body_anim, &preset_lower, cin.meat_uv_box, QR_DISMEMBER_UPPER};
	qr_cut_preset_zone_out_t       zout2 {fb_pieces, fb_weaps, &wc_fb, 8u, 4u};
	const int                      zp_fb = QR_MeshCut_ApplyPresetZone (&zreq2, &zout2);
	Check (zp_fb >= 3, "Unmatched zone fallback runs FULL dismemberment instead of leaving 1 uncut body");
	QR_MeshCut_FreePieces (fb_pieces, static_cast<uint32_t> (zp_fb > 0 ? zp_fb : 0));
	QR_MeshCut_FreePieces (fb_weaps, static_cast<uint32_t> (wc_fb > 0 ? wc_fb : 0));

	QR_MeshCut_FreePiece (&body_anim);
	QR_MeshCut_FreePiece (&kept_anim);
	QR_MeshCut_FreePiece (&det_anim);
}

void TestConnectedTwoLegsSingleLegBoundedCut ()
{
	std::vector<QrVertex> verts;
	std::vector<uint32_t> inds;
	// Connected pelvis + two legs + chest + right arm + floating sword
	AppendTestBox (verts, inds, {0.0f, 0.0f, 6.0f, 4.0f, 4.0f, 6.0f});     // pelvis [-4..4, -4..4, 0..12]
	AppendTestBox (verts, inds, {0.0f, 7.0f, 4.0f, 4.0f, 3.0f, 4.0f});     // hipL   [-4..4, 4..10, 0..8]
	AppendTestBox (verts, inds, {0.0f, 7.0f, -10.0f, 4.0f, 3.0f, 10.0f});  // legL   [-4..4, 4..10, -20..0]
	AppendTestBox (verts, inds, {0.0f, -7.0f, 4.0f, 4.0f, 3.0f, 4.0f});    // hipR   [-4..4, -10..-4, 0..8]
	AppendTestBox (verts, inds, {0.0f, -7.0f, -10.0f, 4.0f, 3.0f, 10.0f}); // legR   [-4..4, -10..-4, -20..0]
	AppendTestBox (verts, inds, {0.0f, 0.0f, 18.0f, 4.0f, 4.0f, 6.0f});    // chest  [-4..4, -4..4, 12..24]
	AppendTestBox (verts, inds, {0.0f, -10.0f, 16.0f, 4.0f, 6.0f, 4.0f});  // armR   [-4..4, -16..-4, 12..20]
	AppendTestBox (verts, inds, {0.0f, -18.75f, 17.5f, 2.0f, 1.25f, 4.5f});// sword  [-2..2, -20..-17.5, 13..22]

	std::vector<float> ref_xyz (verts.size () * 3u);
	for (size_t i = 0; i < verts.size (); i++)
	{
		ref_xyz[i * 3 + 0] = verts[i].position[0];
		ref_xyz[i * 3 + 1] = verts[i].position[1];
		ref_xyz[i * 3 + 2] = verts[i].position[2];
	}

	qr_cut_surf_in_t sin {0u, static_cast<uint32_t> (verts.size ()), static_cast<uint32_t> (inds.size ()), inds.data ()};
	qr_cut_mesh_in_t cin {nullptr, verts.data (), static_cast<uint32_t> (verts.size ()), &sin, 1u,
	                      {0.14f, 0.25f, 0.36f, 0.75f}, ref_xyz.data ()};
	qr_cut_piece_t   body {};
	Check (QR_MeshCut_BuildInitialPiece (&cin, &body) == 1, "Connected two-leg body built");

	qr_cut_plane_def_t cut {};
	QR_DismemberPresets_InitDefaultCut (&cut, 0);
	cut.pos[0] = 0.0f;
	cut.pos[1] = -7.0f;
	cut.pos[2] = -10.0f;
	cut.normal[0] = 0.0f;
	cut.normal[1] = 0.0f;
	cut.normal[2] = -1.0f;
	cut.half_size[0] = 5.5f;
	cut.half_size[1] = 5.5f;

	for (int flip = 0; flip < 2; flip++)
	{
		if (flip == 1)
			cut.normal[2] = 1.0f;
		qr_cut_piece_t kept {}, det {};
		Check (QR_MeshCut_SliceByBoundedPlane (nullptr, &body, &cut, cin.meat_uv_box, &kept, &det) == 1,
		       "Bounded right-leg cut succeeds on connected 2-leg mesh");
		bool det_has_left_leg = false;
		bool kept_has_left_foot = false;
		for (uint32_t v = 0u; v < det.surfaces[0].num_verts; v++)
		{
			if (det.surfaces[0].verts[v].ref_pos[1] > -1.0f)
				det_has_left_leg = true;
		}
		for (uint32_t v = 0u; v < kept.surfaces[0].num_verts; v++)
		{
			if (kept.surfaces[0].verts[v].ref_pos[1] > 4.0f && kept.surfaces[0].verts[v].ref_pos[2] < -15.0f)
				kept_has_left_foot = true;
		}
		Check (!det_has_left_leg && kept_has_left_foot,
		       "Right-leg cut isolates only right leg without cutting left leg regardless of normal sign");
		QR_MeshCut_FreePiece (&kept);
		QR_MeshCut_FreePiece (&det);
	}

	qr_dismember_preset_t preset {};
	preset.num_cuts = 2u;
	preset.cuts[0] = cut;
	QR_DismemberPresets_InitDefaultCut (&preset.cuts[1], 1);
	preset.cuts[1].parent_piece = 1; // intentionally stale leg parent
	preset.cuts[1].pos[0] = 0.0f;
	preset.cuts[1].pos[1] = -10.0f;
	preset.cuts[1].pos[2] = 16.0f;
	preset.cuts[1].normal[0] = 0.0f;
	preset.cuts[1].normal[1] = -1.0f;
	preset.cuts[1].normal[2] = 0.0f;
	preset.cuts[1].half_size[0] = 5.5f;
	preset.cuts[1].half_size[1] = 5.5f;

	qr_cut_piece_t pieces[4] {};
	const int      np = QR_MeshCut_EvalPresetAllPieces (nullptr, &body, &preset, cin.meat_uv_box, pieces, 4u);
	Check (np == 3, "EvalPresetAllPieces recovers stale parent_piece and splits body + legR + armR");
	bool arm_has_sword = false;
	if (np == 3 && pieces[2].num_surfaces > 0u)
	{
		for (uint32_t v = 0u; v < pieces[2].surfaces[0].num_verts; v++)
		{
			if (pieces[2].surfaces[0].verts[v].ref_pos[1] < -19.0f)
				arm_has_sword = true;
		}
	}
	Check (arm_has_sword, "Engine bounded cut attaches floating sword to severed right arm");
	QR_MeshCut_FreePieces (pieces, static_cast<uint32_t> (np > 0 ? np : 0));
	QR_MeshCut_FreePiece (&body);
}

void TestRootBodyHangingArmCutKeepsLargerTorsoRuntime ()
{
	std::vector<QrVertex> verts;
	std::vector<uint32_t> inds;
	AppendTestBox (verts, inds, {0.0f, 0.0f, -10.5f, 3.0f, 4.0f, 17.5f}); // legs [-3..3,-4..4,-28..7]
	AppendTestBox (verts, inds, {0.0f, 0.0f, 14.5f, 3.0f, 4.0f, 7.5f});   // torso [-3..3,-4..4,7..22]
	AppendTestBox (verts, inds, {0.0f, -6.0f, 13.5f, 3.0f, 2.0f, 6.5f});  // R shoulder
	AppendTestBox (verts, inds, {0.0f, -7.0f, 4.0f, 3.0f, 1.0f, 3.0f});   // R forearm
	AppendTestBox (verts, inds, {0.0f, 6.0f, 13.5f, 3.0f, 2.0f, 6.5f});   // L shoulder
	AppendTestBox (verts, inds, {0.0f, 7.0f, 4.0f, 3.0f, 1.0f, 3.0f});    // L forearm

	std::vector<float> ref_xyz (verts.size () * 3u);
	for (size_t i = 0; i < verts.size (); i++)
	{
		ref_xyz[i * 3 + 0] = verts[i].position[0];
		ref_xyz[i * 3 + 1] = verts[i].position[1];
		ref_xyz[i * 3 + 2] = verts[i].position[2];
	}

	qr_cut_surf_in_t sin {0u, static_cast<uint32_t> (verts.size ()), static_cast<uint32_t> (inds.size ()), inds.data ()};
	qr_cut_mesh_in_t cin {nullptr, verts.data (), static_cast<uint32_t> (verts.size ()), &sin, 1u,
	                      {0.14f, 0.25f, 0.36f, 0.75f}, ref_xyz.data ()};
	qr_cut_piece_t   body {};
	Check (QR_MeshCut_BuildInitialPiece (&cin, &body) == 1, "Hanging-arm runtime test body built");

	qr_dismember_preset_t preset {};
	preset.num_cuts = 3u;
	QR_DismemberPresets_InitDefaultCut (&preset.cuts[0], 0);
	preset.cuts[0].pos[2] = 6.5f;
	preset.cuts[0].normal[0] = 0.0f;
	preset.cuts[0].normal[1] = 0.0f;
	preset.cuts[0].normal[2] = -1.0f;
	preset.cuts[0].half_size[0] = 5.0f;
	preset.cuts[0].half_size[1] = 5.0f;

	QR_DismemberPresets_InitDefaultCut (&preset.cuts[1], 1);
	preset.cuts[1].pos[1] = -4.5f;
	preset.cuts[1].pos[2] = 13.5f;
	preset.cuts[1].normal[0] = 0.0f;
	preset.cuts[1].normal[1] = -1.0f;
	preset.cuts[1].normal[2] = 0.0f;
	preset.cuts[1].half_size[0] = 5.0f;
	preset.cuts[1].half_size[1] = 8.0f;

	QR_DismemberPresets_InitDefaultCut (&preset.cuts[2], 2);
	preset.cuts[2].pos[1] = 4.5f;
	preset.cuts[2].pos[2] = 13.5f;
	preset.cuts[2].normal[0] = 0.0f;
	preset.cuts[2].normal[1] = -1.0f; // inward-pointing normal must not flip torso into detached
	preset.cuts[2].normal[2] = 0.0f;
	preset.cuts[2].half_size[0] = 5.0f;
	preset.cuts[2].half_size[1] = 8.0f;

	qr_cut_piece_t pieces[5] {};
	const int      np = QR_MeshCut_EvalPresetAllPieces (nullptr, &body, &preset, cin.meat_uv_box, pieces, 5u);
	Check (np == 4, "EvalPresetAllPieces produces body + waist + R arm + L arm");
	if (np == 4 && pieces[0].num_surfaces > 0u && pieces[3].num_surfaces > 0u)
	{
		float sum_y0 = 0.0f, sum_y3 = 0.0f;
		for (uint32_t v = 0u; v < pieces[0].surfaces[0].num_verts; v++)
			sum_y0 += pieces[0].surfaces[0].verts[v].ref_pos[1];
		for (uint32_t v = 0u; v < pieces[3].surfaces[0].num_verts; v++)
			sum_y3 += pieces[3].surfaces[0].verts[v].ref_pos[1];
		const float avg_y0 = sum_y0 / float (pieces[0].surfaces[0].num_verts);
		const float avg_y3 = sum_y3 / float (pieces[3].surfaces[0].num_verts);
		const uint32_t tris0 = pieces[0].surfaces[0].num_indices / 3u;
		const uint32_t tris3 = pieces[3].surfaces[0].num_indices / 3u;
		Check (std::fabs (avg_y0) < 2.0f && avg_y3 > 4.0f && tris0 > tris3,
		       "Runtime waist+arm cuts keep centered larger torso as body and detach smaller left arm");
	}
	QR_MeshCut_FreePieces (pieces, static_cast<uint32_t> (np > 0 ? np : 0));
	QR_MeshCut_FreePiece (&body);
}

void TestTorsoFullDismemberAndUserPresets ()
{
	/* Torso hit classification: horizontal rockets (+16..+22), chest/stomach (+8), pelvis (-4), telefrag */
	Check (QR_Monster_ClassifyDismemberZone (-24.0f, 40.0f, 20.0f, 1) == QR_DISMEMBER_FULL,
	       "Horizontal chest rocket hit (z_frac=0.6875) selects FULL dismemberment");
	Check (QR_Monster_ClassifyDismemberZone (-24.0f, 40.0f, 8.0f, 1) == QR_DISMEMBER_FULL,
	       "Mid-torso hit (z_frac=0.50) selects FULL dismemberment");
	Check (QR_Monster_ClassifyDismemberZone (-24.0f, 40.0f, -4.0f, 1) == QR_DISMEMBER_FULL,
	       "Pelvis hit (z_frac=0.3125) selects FULL dismemberment");
	Check (QR_Monster_ClassifyDismemberZone (-24.0f, 40.0f, 0.0f, 0) == QR_DISMEMBER_FULL,
	       "Impulse-less gibbing (telefrag/trigger) selects FULL dismemberment");
	Check (QR_Monster_ClassifyDismemberZone (-24.0f, 40.0f, 34.0f, 1) == QR_DISMEMBER_UPPER,
	       "High head hit (z_frac=0.906) selects UPPER dismemberment");
	Check (QR_Monster_ClassifyDismemberZone (-24.0f, 40.0f, -20.0f, 1) == QR_DISMEMBER_LOWER,
	       "Low foot/floor hit (z_frac=0.0625) selects LOWER dismemberment");

	/* Overkill clamping policy: Large single-limb tier clamps overkill so only the closest limb severs,
	 * while Small/Medium auto/normal monsters never clamp torso hits so QuakeC gibs + udeath.wav fire. */
	Check (QR_Monster_ShouldClampOverkillOnKilled (1, 1, 0, 0, 1, QR_DISMEMBER_FULL) == 0,
	       "Torso hit on auto tier never clamps overkill health");
	Check (QR_Monster_ShouldClampOverkillOnKilled (1, 1, 0, 1, 1, QR_DISMEMBER_FULL) == 1,
	       "Large single-limb tier clamps overkill even on torso hit so only closest limb severs");
	Check (QR_Monster_ShouldClampOverkillOnKilled (1, 0, 0, 1, 1, QR_DISMEMBER_FULL) == 0,
	       "Disabled ragdoll never clamps overkill health");
	Check (QR_Monster_ShouldClampOverkillOnKilled (1, 1, 0, 0, 1, QR_DISMEMBER_UPPER) == 0,
	       "Upper hit on auto tier does not clamp overkill health");
	Check (QR_Monster_ShouldClampOverkillOnKilled (1, 1, 0, 0, 0, QR_DISMEMBER_FULL) == 0,
	       "Unconfigured classic monster never clamps overkill health");
	Check (QR_Monster_ShouldClampOverkillOnKilled (1, 1, 1, 0, 1, QR_DISMEMBER_FULL) == 1,
	       "No-gib override clamps overkill health to preserve intact ragdoll");
	Check (QR_Monster_ShouldClampOverkillOnKilled (1, 1, 0, 1, 1, QR_DISMEMBER_LOWER) == 1,
	       "Explicit Large (1 limb) clamps non-torso hit for single-limb severing");
	Check (QR_Monster_GetTier ("progs/demon.mdl", "monster_demon1", nullptr) == QR_MONSTER_TIER_LARGE,
	       "Demon resolves to LARGE single-limb tier");

#ifdef QR_SOURCE_DIR
	const std::filesystem::path src (QR_SOURCE_DIR);
	const std::filesystem::path yaml_path = src / "build" / "linux-debug" / "id1" / "qray.dismember.yaml";
	const std::filesystem::path pak0 = src / "build" / "linux-debug" / "id1" / "pak0.pak";
	const std::filesystem::path pak1 = src / "build" / "linux-debug" / "id1" / "pak1.pak";
	const std::filesystem::path rigs = src / "gfx" / "rigs";
	if (std::filesystem::is_regular_file (yaml_path) && std::filesystem::is_regular_file (pak0) &&
	    std::filesystem::is_directory (rigs))
	{
		std::ifstream        yf (yaml_path, std::ios::binary | std::ios::ate);
		const std::streamoff ysz = yf.tellg ();
		yf.seekg (0);
		std::string ybuf (ysz > 0 ? static_cast<size_t> (ysz) : 0u, '\0');
		if (ysz > 0)
			yf.read (ybuf.data (), ysz);

		QR_DismemberPresets_Init ();
		QR_DismemberPresets_Clear ();
		Check (QR_DismemberPresets_LoadYamlBuffer (ybuf.data (), ybuf.size (), 0u) > 0,
		       "Loaded user qray.dismember.yaml for FULL torso dismember check");

		static const char *const kStems[] = {"soldier", "demon", "dog", "hknight", "enforcer", "ogre", "shalrath"};
		const float              uv_box[4] = {0.14f, 0.25f, 0.36f, 0.75f};
		for (const char *stem : kStems)
		{
			ClassicMdlSurface surf;
			const std::string qpath = std::string ("progs/") + stem + ".mdl";
			if (!LoadClassicMdlFromPak (pak0, qpath, surf) && !LoadClassicMdlFromPak (pak1, qpath, surf))
				continue;
			qr_rig_t *rig = LoadBakedQrigForClassicMdl (rigs, stem, surf);
			Check (rig != nullptr, (std::string ("Loaded rig for preset ") + stem).c_str ());
			const qr_dismember_preset_t *preset = QR_DismemberPresets_Find (qpath.c_str (), 0ull);
			Check (preset != nullptr, (std::string ("Found preset in YAML for ") + stem).c_str ());
			if (rig && preset)
			{
				Check (preset->tier_override != QR_TIER_OVR_NOGIB,
				       (std::string ("Preset tier allows gibbing on ") + stem).c_str ());
				std::vector<QrVertex> tpl (surf.num_verts, QrVertex {});
				std::vector<float>    ref_xyz (static_cast<size_t> (surf.num_verts) * 3u, 0.0f);
				for (uint32_t v = 0u; v < surf.num_verts; v++)
				{
					std::memcpy (tpl[v].position, rig->vert_skins[v].bind_pos, sizeof (tpl[v].position));
					std::memcpy (ref_xyz.data () + static_cast<size_t> (v) * 3u, rig->vert_skins[v].bind_pos,
					             3u * sizeof (float));
				}
				qr_cut_surf_in_t sin {0u, surf.num_verts, static_cast<uint32_t> (surf.indices.size ()),
				                      surf.indices.data ()};
				qr_cut_mesh_in_t cin {rig, tpl.data (), surf.num_verts, &sin, 1u,
				                      {uv_box[0], uv_box[1], uv_box[2], uv_box[3]}, ref_xyz.data ()};
				qr_cut_piece_t   init {};
				Check (QR_MeshCut_BuildInitialPiece (&cin, &init) == 1,
				       (std::string ("Built initial piece for ") + stem).c_str ());
				qr_cut_piece_t                 pieces[QR_CUT_MAX_PIECES] {};
				qr_cut_piece_t                 weaps[4] {};
				int                            wc = 0;
				const qr_cut_preset_zone_req_t zreq {rig, &init, preset, uv_box, QR_DISMEMBER_FULL};
				qr_cut_preset_zone_out_t       zout {pieces, weaps, &wc, QR_CUT_MAX_PIECES, 4u};
				const int                      np = QR_MeshCut_ApplyPresetZone (&zreq, &zout);
				Check (np >= 5, (std::string ("FULL dismember severs all limbs (>=5 pieces) on ") + stem).c_str ());
				QR_MeshCut_FreePieces (pieces, static_cast<uint32_t> (np > 0 ? np : 0));
				QR_MeshCut_FreePieces (weaps, static_cast<uint32_t> (wc > 0 ? wc : 0));
				QR_MeshCut_FreePiece (&init);
			}
			QR_Rig_Free (rig);
		}
		QR_DismemberPresets_Shutdown ();
	}
#endif
}

void TestUnconfiguredMdlVsMd5ChunkPolicy (const HumanoidFixture &fx)
{
	if (!fx.rig)
		return;
	const uint8_t orig_md5 = fx.rig->is_native_md5;
	fx.rig->is_native_md5 = 0u; // simulate classic non-MD5 .mdl rig

	qr_cut_surf_in_t sin {0u, static_cast<uint32_t> (fx.tpl_verts.size ()),
	                      static_cast<uint32_t> (fx.indices.size ()), fx.indices.data ()};
	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 99;
	desc.model_key = fx.rig;
	desc.rig = fx.rig;
	desc.total_mass_kg = 75.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	desc.curr_entity_mat12[0] = desc.curr_entity_mat12[5] = desc.curr_entity_mat12[10] = 1.0f;
	desc.prev_entity_mat12[0] = desc.prev_entity_mat12[5] = desc.prev_entity_mat12[10] = 1.0f;
	desc.template_verts = fx.tpl_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fx.tpl_verts.size ());
	desc.surfaces = &sin;
	desc.num_surfaces = 1u;
	desc.meat_uv_box[0] = 0.14f;
	desc.meat_uv_box[1] = 0.25f;
	desc.meat_uv_box[2] = 0.36f;
	desc.meat_uv_box[3] = 0.75f;
	desc.impulse_scale = 1.0f;
	desc.impulse.has_impulse = 1;
	desc.impulse.is_explosion = 1;
	desc.impulse.damage = 120.0f;
	desc.preset = nullptr;

	QR_PhysicsCore_SetDismemberEnabled (1);
	const int rig_fallback_count = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	Check (rig_fallback_count >= 5,
	       "Classic .mdl with rig and no YAML preset falls back to rig-part dismemberment");
	QR_PhysicsCore_ClearDynamic ();

	desc.rig = nullptr;
	const int uncfg_count = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	Check (uncfg_count == 0, "Unconfigured model with rig == nullptr and preset == nullptr spawns 0 chunks");

	fx.rig->is_native_md5 = orig_md5;
	QR_PhysicsCore_ClearDynamic ();
}

void CollectMdlWeaponTestChunks (int &out_weapon_chunks, int &out_body_chunks, float &out_max_weapon_z,
                                 bool &out_all_weapons_uncapped)
{
	out_weapon_chunks = 0;
	out_body_chunks = 0;
	out_max_weapon_z = -1e30f;
	out_all_weapons_uncapped = true;
	auto inspect = [&] (const qr_chunk_render_t &cr) {
		if (cr.is_weapon_prop != 0)
		{
			out_weapon_chunks++;
			if (cr.curr_pos_qu[2] > out_max_weapon_z)
				out_max_weapon_z = cr.curr_pos_qu[2];
			if (cr.meat_cap.num_indices != 0u)
				out_all_weapons_uncapped = false;
		}
		else
			out_body_chunks++;
	};
	for (uint32_t s = 0u; s < QR_MAX_ACTIVE_CHUNKS; s++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetChunkRender (s, &cr) != 0)
			inspect (cr);
	}
	const uint32_t nf = QR_PhysicsCore_GetFrozenChunkCount ();
	for (uint32_t f = 0u; f < nf; f++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetFrozenChunkRender (f, &cr) != 0)
			inspect (cr);
	}
}

struct ClassicWeaponCase
{
	const char *stem;
	int         exp_weapons;
	bool        has_yaml_preset;
};

void InitClassicWeaponDropDesc (const char *stem, qr_rig_t *rig, const qr_dismember_preset_t *preset, int entnum,
                                ClassicMdlSpawnMesh &mesh, qr_ragdoll_spawn_desc_t &desc)
{
	const float uv_box[4] = {0.14f, 0.25f, 0.36f, 0.75f};
	desc = {};
	desc.entnum = entnum;
	desc.model_key = rig;
	desc.rig = rig;
	desc.total_mass_kg = (std::strcmp (stem, "ogre") == 0 || std::strcmp (stem, "hknight") == 0) ? 150.0f : 75.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (28.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (28.0f, desc.prev_entity_mat12);
	desc.template_verts = mesh.tpl.data ();
	desc.num_template_verts = static_cast<uint32_t> (mesh.tpl.size ());
	desc.impulse_scale = 1.0f;
	desc.impulse = {1, 0, {0.0f, 0.0f, 36.0f}, {1.0f, 0.0f, 0.0f}, 30.0f};
	desc.surfaces = &mesh.surf_in;
	desc.num_surfaces = 1u;
	for (int k = 0; k < 4; k++)
		desc.meat_uv_box[k] = uv_box[k];
	desc.preset = preset;
	desc.ref_positions_xyz = preset ? mesh.ref_xyz.data () : nullptr;
}

void VerifyClassicRagdollDropsWeapons (const ClassicWeaponCase &c, qr_rig_t *rig, const qr_dismember_preset_t *preset,
                                       qr_ragdoll_spawn_desc_t &desc)
{
	SetupFlatFloorWorld ();
	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1,
	       (std::string ("Classic ragdoll spawned for ") + c.stem).c_str ());
	qr_physics_stats_t  st {};
	qr_ragdoll_render_t rr {};
	QR_PhysicsCore_GetStats (&st);
	Check (st.active_ragdolls == 1u && st.active_chunks == static_cast<uint32_t> (c.exp_weapons),
	       (std::string ("Classic ragdoll spawn dropped exact weapon count for ") + c.stem).c_str ());
	Check (QR_PhysicsCore_GetRagdollRender (500, rig, &rr) == 1 && rr.is_severed == 1,
	       (std::string ("Classic ragdoll uses weapon-stripped body mesh for ") + c.stem).c_str ());

	int   wc = 0, bc = 0;
	float max_wz = 0.0f;
	bool  uncapped = false;
	CollectMdlWeaponTestChunks (wc, bc, max_wz, uncapped);
	Check (wc == c.exp_weapons && bc == 0 && uncapped,
	       (std::string ("Classic ragdoll dropped weapons flagged uncapped is_weapon_prop for ") + c.stem).c_str ());

	for (int f = 0; f < 90; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	CollectMdlWeaponTestChunks (wc, bc, max_wz, uncapped);
	Check (wc == c.exp_weapons && max_wz < 24.0f,
	       (std::string ("Classic dropped weapon(s) descend toward floor for ") + c.stem).c_str ());
	QR_PhysicsCore_ClearDynamic ();

	SetupFlatFloorWorld ();
	desc.impulse.is_explosion = 1;
	desc.impulse.damage = 140.0f;
	if (!c.has_yaml_preset)
		return;
	Check (preset != nullptr, (std::string ("Found YAML preset for ") + c.stem).c_str ());
	const int sp = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	Check (sp >= c.exp_weapons + 5,
	       (std::string ("Configured classic dismemberment spawns weapons + body chunks for ") + c.stem).c_str ());
	CollectMdlWeaponTestChunks (wc, bc, max_wz, uncapped);
	Check (wc == c.exp_weapons && bc >= 5 && uncapped,
	       (std::string ("Configured classic dismemberment separates uncapped weapons from body for ") + c.stem)
	           .c_str ());
}

void VerifyUnconfiguredClassicFallback (const ClassicWeaponCase &c, const qr_dismember_preset_t *preset,
                                        qr_ragdoll_spawn_desc_t &desc)
{
	int   wc = 0, bc = 0;
	float max_wz = 0.0f;
	bool  uncapped = false;

	QR_PhysicsCore_ClearDynamic ();
	SetupFlatFloorWorld ();
	desc.impulse.is_explosion = 1;
	desc.impulse.damage = 140.0f;
	desc.preset = nullptr;
	desc.ref_positions_xyz = nullptr;
	if (!c.has_yaml_preset)
		Check (preset == nullptr, (std::string ("Unconfigured classic model has no preset: ") + c.stem).c_str ());
	Check (QR_DismemberPresets_Find ("progs/unconfigured_dummy.mdl", 0ull) == nullptr,
	       "Unconfigured classic model lookup returns nullptr for missing preset");
	const int wd = QR_PhysicsCore_SpawnDetachedWeaponsOnly (&desc);
	Check (wd == c.exp_weapons,
	       (std::string ("Unconfigured classic weapon-only drop spawns exact detached weapon(s): ") + c.stem).c_str ());
	CollectMdlWeaponTestChunks (wc, bc, max_wz, uncapped);
	Check (wc == c.exp_weapons && bc == 0 && uncapped,
	       (std::string ("Unconfigured classic weapon-only drop spawns uncapped weapon props: ") + c.stem).c_str ());
	QR_PhysicsCore_ClearDynamic ();

	SetupFlatFloorWorld ();
	const int sp = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	Check (sp >= c.exp_weapons + 4,
	       (std::string ("Unconfigured classic rig model falls back to rig-part dismemberment + weapon: ") + c.stem)
	           .c_str ());
	CollectMdlWeaponTestChunks (wc, bc, max_wz, uncapped);
	Check (wc == c.exp_weapons && bc >= 4 && uncapped,
	       (std::string ("Unconfigured classic rig fallback keeps uncapped weapon separate from body chunks: ") +
	        c.stem)
	           .c_str ());
}

void VerifyEnforcerBlastNoDupWeapon (const char *stem, qr_rig_t *rig, const qr_dismember_preset_t *preset,
                                     ClassicMdlSpawnMesh &mesh)
{
	qr_ragdoll_spawn_desc_t desc {};
	InitClassicWeaponDropDesc (stem, rig, preset, 501, mesh, desc);
	SetupFlatFloorWorld ();
	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1, "Spawned active Enforcer ragdoll before explosion");
	for (int f = 0; f < 5; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	int                retired[8] {};
	const float        blast_pos[3] = {0.0f, 0.0f, 36.0f};
	const int          ret = QR_PhysicsCore_ApplyExplosion (blast_pos, 250.0f, 160.0f, 1, retired, 8);
	qr_physics_stats_t st {};
	QR_PhysicsCore_GetStats (&st);
	int   wc = 0, bc = 0;
	float max_wz = 0.0f;
	bool  uncapped = false;
	CollectMdlWeaponTestChunks (wc, bc, max_wz, uncapped);
	Check (ret == 1 && st.active_ragdolls == 0u && wc == 1 && bc >= 5,
	       "Dismembering active classic Enforcer ragdoll does not duplicate detached gun");
	QR_PhysicsCore_ClearDynamic ();
}

void TestClassicMdlWeaponDropRuntime ()
{
#ifdef QR_SOURCE_DIR
	ClassicTestPaths paths;
	if (!ResolveClassicTestPaths (paths))
		return;
	Check (LoadUserYamlPresetsForTest (paths.yaml_path) > 0,
	       "Loaded user qray.dismember.yaml for classic .mdl weapon drop tests");

	static const ClassicWeaponCase kCases[5] = {
		{"soldier", 1, true}, {"enforcer", 1, true}, {"ogre", 2, true},
		{"knight", 1, true},  {"hknight", 1, true},
	};
	QR_PhysicsCore_SetDismemberEnabled (1);

	for (const auto &c : kCases)
	{
		ClassicMdlSurface surf;
		const std::string qpath = std::string ("progs/") + c.stem + ".mdl";
		if (!LoadClassicMdlFromPak (paths.pak0, qpath, surf) && !LoadClassicMdlFromPak (paths.pak1, qpath, surf))
			continue;
		qr_rig_t *rig = LoadBakedQrigForClassicMdl (paths.rigs, c.stem, surf);
		Check (rig != nullptr && rig->is_native_md5 == 0u,
		       (std::string ("Classic .mdl rig loaded for weapon runtime test: ") + c.stem).c_str ());
		if (!rig)
			continue;

		const qr_dismember_preset_t *preset = QR_DismemberPresets_Find (qpath.c_str (), 0ull);
		ClassicMdlSpawnMesh          mesh;
		BuildClassicMdlSpawnMesh (surf, rig, mesh);
		qr_ragdoll_spawn_desc_t desc {};
		InitClassicWeaponDropDesc (c.stem, rig, preset, 500, mesh, desc);

		VerifyClassicRagdollDropsWeapons (c, rig, preset, desc);
		if (!c.has_yaml_preset || std::strcmp (c.stem, "knight") == 0)
			VerifyUnconfiguredClassicFallback (c, preset, desc);
		QR_PhysicsCore_ClearDynamic ();
		if (std::strcmp (c.stem, "enforcer") == 0 && preset != nullptr)
			VerifyEnforcerBlastNoDupWeapon (c.stem, rig, preset, mesh);
		QR_Rig_Free (rig);
	}
	QR_DismemberPresets_Shutdown ();
#endif
}

void CountLargeSeverChunks (int &out_weapon_chunks, int &out_body_chunks, bool &out_all_weapons_uncapped)
{
	out_weapon_chunks = 0;
	out_body_chunks = 0;
	out_all_weapons_uncapped = true;
	auto inspect = [&] (const qr_chunk_render_t &cr) {
		if (cr.is_weapon_prop != 0)
		{
			out_weapon_chunks++;
			if (cr.meat_cap.num_indices != 0u)
				out_all_weapons_uncapped = false;
		}
		else
			out_body_chunks++;
	};
	for (uint32_t s = 0u; s < QR_MAX_ACTIVE_CHUNKS; s++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetChunkRender (s, &cr) != 0)
			inspect (cr);
	}
	const uint32_t nf = QR_PhysicsCore_GetFrozenChunkCount ();
	for (uint32_t f = 0u; f < nf; f++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetFrozenChunkRender (f, &cr) != 0)
			inspect (cr);
	}
}

void VerifyShamblerUnconfiguredFallback (qr_ragdoll_spawn_desc_t &desc, int exp_weapons)
{
	SetupFlatFloorWorld ();
	desc.preset = nullptr;
	desc.ref_positions_xyz = nullptr;
	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1,
	       "Large sever SpawnRagdoll (unconfigured fallback) succeeds for shambler");
	int fb_weapons = 0;
	int fb_body = 0;
	for (uint32_t s = 0u; s < QR_MAX_ACTIVE_CHUNKS; s++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetChunkRender (s, &cr) != 0)
		{
			if (cr.is_weapon_prop != 0)
				fb_weapons++;
			else
				fb_body++;
		}
	}
	Check (fb_weapons == exp_weapons,
	       "shambler unconfigured fallback drops exact held weapon count alongside limb sever");
	Check (fb_body >= 1 && fb_body <= 4, "shambler unconfigured large rig severs localized impact sector");
	QR_PhysicsCore_ClearDynamic ();
}

struct LargeSeverCase
{
	const char *stem;
	const char *cls;
	float       hit_pos_qu[3];
	int         exp_weapons;
	int         has_preset;
};

#ifdef QR_SOURCE_DIR
void AssertLargeSeverOutcome (const LargeSeverCase &c, qr_rig_t *rig, const ClassicMdlSurface &surf)
{
	qr_physics_stats_t     st {};
	qr_ragdoll_render_t    rr {};
	qr_chunk_surf_render_t sv_cap {};
	qr_chunk_surf_render_t sv_surf {};
	QR_PhysicsCore_GetStats (&st);
	Check (st.active_ragdolls == 1u, (std::string (c.stem) + " keeps surviving body ragdoll active").c_str ());
	Check (QR_PhysicsCore_GetRagdollRender (600, rig, &rr) == 1 && rr.is_severed == 1,
	       (std::string (c.stem) + " surviving ragdoll marked is_severed").c_str ());
	Check (QR_PhysicsCore_GetSeveredRagdollCap (600, rig, &sv_cap) == 1 && sv_cap.num_indices >= 3u,
	       (std::string (c.stem) + " surviving ragdoll body has meat cap").c_str ());

	int  weapon_chunks = 0;
	int  body_chunks = 0;
	bool all_weapons_uncapped = true;
	CountLargeSeverChunks (weapon_chunks, body_chunks, all_weapons_uncapped);

	Check (weapon_chunks == c.exp_weapons && all_weapons_uncapped,
	       (std::string (c.stem) + " drops exact uncapped held weapon count alongside limb sever").c_str ());
	if (c.has_preset != 0)
		Check (body_chunks == 1,
		       (std::string (c.stem) + " severs strictly 1 closest limb chunk instead of full gibs").c_str ());
	else
		Check (body_chunks >= 1 && body_chunks <= 4,
		       (std::string (c.stem) + " unconfigured large rig severs localized impact sector").c_str ());

	if (std::strcmp (c.stem, "hknight") == 0)
	{
		const int got_surf = QR_PhysicsCore_GetSeveredRagdollSurface (600, rig, 0u, &sv_surf);
		Check (got_surf == 1 && sv_surf.num_indices > static_cast<uint32_t> (surf.indices.size () / 2u),
		       "hknight waist-near hit skips zone:full waist bisection and keeps >50% body geometry");
	}
}

void VerifyLargeMonsterSeverCase (const LargeSeverCase &c, const ClassicTestPaths &paths)
{
	ClassicMdlSurface surf;
	const std::string qpath = std::string ("progs/") + c.stem + ".mdl";
	if (!LoadClassicMdlFromPak (paths.pak0, qpath, surf) && !LoadClassicMdlFromPak (paths.pak1, qpath, surf))
		return;

	Check (QR_Monster_GetTier (qpath.c_str (), c.cls, nullptr) == QR_MONSTER_TIER_LARGE,
	       (std::string (c.stem) + " resolves to LARGE tier").c_str ());
	qr_rig_t *rig = LoadBakedQrigForClassicMdl (paths.rigs, c.stem, surf);
	Check (rig != nullptr && rig->is_native_md5 == 0u,
	       (std::string ("Classic .mdl rig loaded for large sever test: ") + c.stem).c_str ());
	if (!rig)
		return;

	const qr_dismember_preset_t *preset = QR_DismemberPresets_Find (qpath.c_str (), 0ull);
	Check ((preset != nullptr) == (c.has_preset != 0),
	       (std::string (c.stem) + " preset presence matches expectation").c_str ());

	ClassicMdlSpawnMesh mesh;
	BuildClassicMdlSpawnMesh (surf, rig, mesh);
	const float uv_box[4] = {0.14f, 0.25f, 0.36f, 0.75f};

	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 600;
	desc.model_key = rig;
	desc.rig = rig;
	desc.total_mass_kg = 180.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (28.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (28.0f, desc.prev_entity_mat12);
	desc.template_verts = mesh.tpl.data ();
	desc.num_template_verts = surf.num_verts;
	desc.impulse_scale = 1.0f;
	desc.impulse = {1, 1, {c.hit_pos_qu[0], c.hit_pos_qu[1], c.hit_pos_qu[2]}, {1.0f, 0.0f, 0.0f}, 120.0f};
	desc.surfaces = &mesh.surf_in;
	desc.num_surfaces = 1u;
	for (int k = 0; k < 4; k++)
		desc.meat_uv_box[k] = uv_box[k];
	desc.sever_closest_limb = 1;
	desc.preset = preset;
	desc.ref_positions_xyz = preset ? mesh.ref_xyz.data () : nullptr;

	SetupFlatFloorWorld ();
	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1,
	       (std::string ("Large sever SpawnRagdoll succeeds for ") + c.stem).c_str ());
	AssertLargeSeverOutcome (c, rig, surf);

	for (int f = 0; f < 60; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	qr_ragdoll_render_t rr {};
	Check (QR_PhysicsCore_GetRagdollRender (600, rig, &rr) == 1 && std::isfinite (rr.pelvis_world_qu[0]) &&
	           std::isfinite (rr.pelvis_world_qu[1]) && std::isfinite (rr.pelvis_world_qu[2]),
	       (std::string (c.stem) + " surviving severed ragdoll stays finite after simulation").c_str ());

	QR_PhysicsCore_ClearDynamic ();
	if (std::strcmp (c.stem, "shambler") == 0)
		VerifyShamblerUnconfiguredFallback (desc, c.exp_weapons);
	QR_Rig_Free (rig);
}
#endif

void TestLargeMonsterClosestLimbSeverAllFour ()
{
#ifdef QR_SOURCE_DIR
	ClassicTestPaths paths;
	if (!ResolveClassicTestPaths (paths))
		return;
	Check (LoadUserYamlPresetsForTest (paths.yaml_path) > 0,
	       "Loaded user qray.dismember.yaml for large monster single-limb sever tests");

	static const LargeSeverCase kCases[4] = {
		{"ogre", "monster_ogre", {0.0f, 14.0f, 38.0f}, 2, 1},
		{"hknight", "monster_hell_knight", {0.0f, 0.0f, 28.0f}, 1, 1},
		{"demon", "monster_demon1", {12.0f, 10.0f, 34.0f}, 0, 1},
		{"shambler", "monster_shambler", {0.0f, 16.0f, 44.0f}, 0, 1},
	};
	QR_PhysicsCore_SetDismemberEnabled (1);
	for (const auto &c : kCases)
		VerifyLargeMonsterSeverCase (c, paths);
	QR_DismemberPresets_Shutdown ();
#endif
}

#ifdef QR_SOURCE_DIR
float AntiBalloonDist3 (const float a[3], const float b[3])
{
	const float dx = a[0] - b[0];
	const float dy = a[1] - b[1];
	const float dz = a[2] - b[2];
	return std::sqrt (dx * dx + dy * dy + dz * dz);
}

bool LoadAntiBalloonClassicModel (const ClassicTestPaths &paths, const char *stem, ClassicMdlSurface &out_surf,
                                  qr_rig_t *&out_rig)
{
	const std::string qpath = std::string ("progs/") + stem + ".mdl";
	if (!LoadClassicMdlFromPak (paths.pak0, qpath, out_surf) &&
	    !LoadClassicMdlFromPak (paths.pak1, qpath, out_surf))
		return false;
	out_rig = LoadBakedQrigForClassicMdl (paths.rigs, stem, out_surf);
	if (out_rig)
		QR_Rig_ApplyQuakeRules (out_rig, qpath.c_str ());
	return out_rig != nullptr;
}

int FindAntiBalloonPartByBone (const qr_rig_t *rig, const char *bone_name)
{
	for (uint32_t p = 0u; p < rig->num_parts; p++)
	{
		if (std::strcmp (rig->bones[rig->parts[p].bone_index].name, bone_name) == 0)
			return static_cast<int> (p);
	}
	return -1;
}

void VerifyClassicCapsuleRefits (const ClassicTestPaths &paths)
{
	ClassicMdlSurface surf;
	qr_rig_t         *rig = nullptr;
	if (LoadAntiBalloonClassicModel (paths, "soldier", surf, rig))
	{
		const int p = FindAntiBalloonPartByBone (rig, "LowerArm_L");
		Check (p >= 0 && rig->parts[p].radius < 6.0f,
		       "soldier LowerArm_L capsule radius refitted below 6.0 QU without Gun pollution");
		QR_Rig_Free (rig);
	}
	rig = nullptr;
	if (LoadAntiBalloonClassicModel (paths, "ogre", surf, rig))
	{
		const int p = FindAntiBalloonPartByBone (rig, "Thigh_L");
		Check (p >= 0 && rig->parts[p].radius < 11.0f,
		       "ogre Thigh_L capsule radius refitted below 11.0 QU without Gun pollution");
		QR_Rig_Free (rig);
	}
	rig = nullptr;
	if (LoadAntiBalloonClassicModel (paths, "enforcer", surf, rig))
	{
		const int p = FindAntiBalloonPartByBone (rig, "lower_arm_R");
		Check (p >= 0 && std::fabs (rig->parts[p].shape_offset[1]) < 9.0f,
		       "enforcer lower_arm_R capsule shape_offset.y refitted below 9.0 QU");
		QR_Rig_Free (rig);
	}
}

void VerifyClassicWeaponExtractionIslands (const ClassicTestPaths &paths)
{
	struct ExtractCase
	{
		const char *stem;
		int         exp_weapons;
		uint32_t    exp_body_tris;
	};
	static const ExtractCase kExtractCases[3] = {
		{"soldier", 1, 286u},
		{"ogre", 2, 230u},
		{"knight", 1, 0u},
	};
	for (const auto &ec : kExtractCases)
	{
		ClassicMdlSurface surf;
		qr_rig_t         *rig = nullptr;
		if (!LoadAntiBalloonClassicModel (paths, ec.stem, surf, rig))
			continue;
		std::vector<QrVertex> tpl (surf.num_verts, QrVertex {});
		for (uint32_t v = 0u; v < surf.num_verts; v++)
			std::memcpy (tpl[v].position, rig->vert_skins[v].bind_pos, sizeof (tpl[v].position));
		const qr_cut_surf_in_t sin {0u, surf.num_verts, static_cast<uint32_t> (surf.indices.size ()),
		                            surf.indices.data ()};
		const qr_cut_mesh_in_t cin {rig, tpl.data (), surf.num_verts, &sin, 1u, {0.14f, 0.25f, 0.36f, 0.75f}, nullptr};
		qr_cut_piece_t         body {}, weaps[8] {};
		int                    mod = 0;
		Check (QR_MeshCut_BuildInitialPiece (&cin, &body) == 1,
		       (std::string (ec.stem) + " build initial piece for weapon check").c_str ());
		const int wc = QR_MeshCut_ExtractDetachedWeapons (rig, &body, weaps, 8u, &mod);
		Check (wc == ec.exp_weapons,
		       (std::string (ec.stem) + " island-first weapon extraction yields expected weapon count").c_str ());
		if (ec.exp_body_tris > 0u && body.num_surfaces > 0u)
			Check (body.surfaces[0].num_indices / 3u == ec.exp_body_tris,
			       (std::string (ec.stem) + " keeps 100% of body triangles intact without stealing arm faces").c_str ());
		QR_MeshCut_FreePiece (&body);
		QR_MeshCut_FreePieces (weaps, static_cast<uint32_t> (wc > 0 ? wc : 0));
		QR_Rig_Free (rig);
	}
}

struct LiveMeshCheckInput
{
	const QrVertex       *verts;
	const uint32_t       *idx;
	const qr_rig_t       *rig;
	const qr_cut_piece_t *ref_body;
	uint32_t              nv;
	uint32_t              ni;
};

struct LiveMeshCheckMetrics
{
	float max_stretch;
	float max_seam_crack;
	bool  all_finite;
};

void AccumulateLiveEdgeStretchAndSeamCrack (const LiveMeshCheckInput &in,
                                            const std::vector<std::array<float, 3>> &bind_pts,
                                            LiveMeshCheckMetrics &m)
{
	for (uint32_t i = 0u; i + 2u < in.ni; i += 3u)
	{
		const uint32_t tri[3] = {in.idx[i], in.idx[i + 1u], in.idx[i + 2u]};
		for (int e = 0; e < 3; e++)
		{
			const uint32_t u = tri[e];
			const uint32_t v = tri[(e + 1) % 3];
			if (u >= in.nv || v >= in.nv)
				continue;
			const float d0 = AntiBalloonDist3 (bind_pts[u].data (), bind_pts[v].data ());
			if (d0 >= 1.5f)
				m.max_stretch = std::max (m.max_stretch, AntiBalloonDist3 (in.verts[u].position, in.verts[v].position) / d0);
		}
	}

	for (uint32_t i = 0u; i < in.nv; i++)
	{
		for (uint32_t j = i + 1u; j < in.nv; j++)
		{
			if (AntiBalloonDist3 (bind_pts[i].data (), bind_pts[j].data ()) < 0.01f)
				m.max_seam_crack = std::max (m.max_seam_crack, AntiBalloonDist3 (in.verts[i].position, in.verts[j].position));
		}
	}
}

LiveMeshCheckMetrics EvaluateLiveRagdollMeshMetrics (const LiveMeshCheckInput &in, bool is_severed)
{
	LiveMeshCheckMetrics              m {1.0f, 0.0f, true};
	std::vector<std::array<float, 3>> bind_pts (in.nv);
	const bool                        use_ref =
	    is_severed && in.ref_body != nullptr && in.ref_body->num_surfaces > 0u;
	for (uint32_t v = 0u; v < in.nv; v++)
	{
		if (!std::isfinite (in.verts[v].position[0]) || !std::isfinite (in.verts[v].position[1]) ||
		    !std::isfinite (in.verts[v].position[2]))
			m.all_finite = false;
		const float *bp = (use_ref && v < in.ref_body->surfaces[0].num_verts)
		                      ? in.ref_body->surfaces[0].verts[v].skin.bind_pos
		                      : in.rig->vert_skins[v].bind_pos;
		bind_pts[v] = {bp[0], bp[1], bp[2]};
	}

	AccumulateLiveEdgeStretchAndSeamCrack (in, bind_pts, m);
	return m;
}

void CheckLiveRagdollMeshIntegrity (const char *stem, int pose1, const char *stage, qr_rig_t *rig,
                                   const ClassicMdlSurface &surf, const qr_cut_piece_t &ref_body)
{
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	qr_ragdoll_render_t    rr {};
	qr_chunk_surf_render_t sv_surf {};
	const int              got_rr = QR_PhysicsCore_GetRagdollRender (700, rig, &rr);
	Check (got_rr == 1 && rr.active != 0, (std::string (stem) + " " + stage + " render active").c_str ());
	if (got_rr != 1)
		return;

	LiveMeshCheckInput in {rr.vertices, surf.indices.data (), rig, &ref_body,
	                       rr.num_vertices, static_cast<uint32_t> (surf.indices.size ())};
	if (rr.is_severed != 0)
	{
		const int got_sv = QR_PhysicsCore_GetSeveredRagdollSurface (700, rig, 0u, &sv_surf);
		Check (got_sv == 1 && sv_surf.num_vertices > 0u,
		       (std::string (stem) + " " + stage + " severed surface valid").c_str ());
		in.verts = sv_surf.vertices;
		in.nv = sv_surf.num_vertices;
		in.idx = sv_surf.indices;
		in.ni = sv_surf.num_indices;
	}

	const LiveMeshCheckMetrics m = EvaluateLiveRagdollMeshMetrics (in, rr.is_severed != 0);
	Check (m.all_finite, (std::string (stem) + " " + stage + " vertices all finite").c_str ());
	Check (m.max_stretch < 2.45f,
	       (std::string (stem) + " pose " + std::to_string (pose1) + " " + stage +
	        " edge stretch < 2.45x (no joint ballooning)")
	           .c_str ());
	Check (m.max_seam_crack < 0.05f,
	       (std::string (stem) + " pose " + std::to_string (pose1) + " " + stage + " UV-seam crack < 0.05 QU")
	           .c_str ());
}

void RunLiveSimAntiBalloonCase (const ClassicTestPaths &paths, const char *stem, int pose1)
{
	ClassicMdlSurface surf;
	qr_rig_t         *rig = nullptr;
	if (!LoadAntiBalloonClassicModel (paths, stem, surf, rig))
		return;

	std::vector<QrVertex> tpl (surf.num_verts, QrVertex {});
	for (uint32_t v = 0u; v < surf.num_verts; v++)
		std::memcpy (tpl[v].position, rig->vert_skins[v].bind_pos, sizeof (tpl[v].position));
	const qr_cut_surf_in_t sin {0u, surf.num_verts, static_cast<uint32_t> (surf.indices.size ()),
	                            surf.indices.data ()};

	qr_cut_piece_t         ref_body {}, ref_weaps[8] {};
	int                    ref_mod = 0;
	const qr_cut_mesh_in_t cin {rig, tpl.data (), surf.num_verts, &sin, 1u, {0.14f, 0.25f, 0.36f, 0.75f}, nullptr};
	QR_MeshCut_BuildInitialPiece (&cin, &ref_body);
	const int ref_wc = QR_MeshCut_ExtractDetachedWeapons (rig, &ref_body, ref_weaps, 8u, &ref_mod);
	QR_MeshCut_FreePieces (ref_weaps, static_cast<uint32_t> (ref_wc > 0 ? ref_wc : 0));

	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 700;
	desc.model_key = rig;
	desc.rig = rig;
	desc.total_mass_kg = 75.0f;
	desc.pose1 = std::min (pose1, static_cast<int> (rig->num_poses) - 1);
	desc.pose2 = desc.pose1;
	desc.prev_pose1 = desc.pose1;
	desc.prev_pose2 = desc.pose1;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (28.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (28.0f, desc.prev_entity_mat12);
	desc.template_verts = tpl.data ();
	desc.num_template_verts = surf.num_verts;
	desc.impulse_scale = 1.0f;
	desc.impulse = {1, 1, {0.0f, 4.0f, 38.0f}, {1.0f, 0.0f, 0.0f}, 56.0f};
	desc.surfaces = &sin;
	desc.num_surfaces = 1u;

	SetupFlatFloorWorld ();
	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1,
	       (std::string (stem) + " pose " + std::to_string (pose1) + " spawns ragdoll").c_str ());

	for (int f = 0; f < 10; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	CheckLiveRagdollMeshIntegrity (stem, pose1, "mid", rig, surf, ref_body);

	for (int f = 0; f < 80; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	CheckLiveRagdollMeshIntegrity (stem, pose1, "settled", rig, surf, ref_body);

	QR_MeshCut_FreePiece (&ref_body);
	QR_PhysicsCore_ClearDynamic ();
	QR_Rig_Free (rig);
}
#endif

void TestClassicMdlJointAntiBallooning ()
{
#ifdef QR_SOURCE_DIR
	ClassicTestPaths paths;
	if (!ResolveClassicTestPaths (paths))
		return;

	VerifyClassicCapsuleRefits (paths);
	VerifyClassicWeaponExtractionIslands (paths);

	struct SimCase
	{
		const char *stem;
		int         pose1;
	};
	static const SimCase kSimCases[6] = {
		{"soldier", 35}, {"soldier", 48}, {"enforcer", 85},
		{"ogre", 41},    {"demon", 42},   {"shambler", 10},
	};
	for (const auto &sc : kSimCases)
		RunLiveSimAntiBalloonCase (paths, sc.stem, sc.pose1);
#endif
}

qr_kill_dismember_plan_t ResolveTestKillDismember (int allow_gib, int is_large, int weapon_class, float damage,
                                                   int has_quad)
{
	const qr_kill_dismember_query_t q {allow_gib, 0, 1, 1, 1, is_large, weapon_class, damage, 1u, has_quad, 5};
	return QR_Monster_ResolveKillDismember (&q);
}

void VerifySeverCountFormulaRules ()
{
	Check (QR_Monster_ComputeSeverCount (QR_WEAPON_ROCKET, 140.0f, 0u, 0, 0, 0) == 0,
	       "Zero non-torso parts yields N=0");

	Check (QR_Monster_ComputeSeverCount (QR_WEAPON_SUPER_SHOTGUN, 10.0f, 0xFFFFu, 0, 0, 5) == 2 &&
	           QR_Monster_ComputeSeverCount (QR_WEAPON_SUPER_SHOTGUN, 20.0f, 0u, 0, 0, 5) == 2 &&
	           QR_Monster_ComputeSeverCount (QR_WEAPON_SUPER_SHOTGUN, 20.0f, 0xFFFFu, 0, 0, 5) == 2,
	       "SSG low/min damage clamps to N=2 regardless of seed");
	Check (QR_Monster_ComputeSeverCount (QR_WEAPON_SUPER_SHOTGUN, 60.0f, 0u, 0, 0, 5) == 3 &&
	           QR_Monster_ComputeSeverCount (QR_WEAPON_SUPER_SHOTGUN, 200.0f, 0u, 0, 0, 5) == 3,
	       "SSG max/overkill damage clamps to N=3");
	Check (QR_Monster_ComputeSeverCount (QR_WEAPON_SUPER_SHOTGUN, 40.0f, 0x0000u, 0, 0, 5) == 2 &&
	           QR_Monster_ComputeSeverCount (QR_WEAPON_SUPER_SHOTGUN, 40.0f, 0x7FFFu, 0, 0, 5) == 2 &&
	           QR_Monster_ComputeSeverCount (QR_WEAPON_SUPER_SHOTGUN, 40.0f, 0x8000u, 0, 0, 5) == 3 &&
	           QR_Monster_ComputeSeverCount (QR_WEAPON_SUPER_SHOTGUN, 40.0f, 0xFFFFu, 0, 0, 5) == 3,
	       "SSG midpoint dmg=40 resolves deterministically by cut_seed low 16 bits");
	const int ssg_repeat_a = QR_Monster_ComputeSeverCount (QR_WEAPON_SUPER_SHOTGUN, 44.0f, 0xABCD1234u, 0, 0, 5);
	const int ssg_repeat_b = QR_Monster_ComputeSeverCount (QR_WEAPON_SUPER_SHOTGUN, 44.0f, 0xABCD1234u, 0, 0, 5);
	Check (ssg_repeat_a == ssg_repeat_b, "Identical (damage, cut_seed) produces deterministic N");
}

void VerifyWeaponClassSeverRanges ()
{
	for (int w : {QR_WEAPON_ROCKET, QR_WEAPON_GRENADE, QR_WEAPON_MOD_EXPLOSIVE})
	{
		Check (QR_Monster_ComputeSeverCount (w, 40.0f, 0xFFFFu, 0, 0, 6) == 3 &&
		           QR_Monster_ComputeSeverCount (w, 90.0f, 0u, 0, 0, 6) == 4 &&
		           QR_Monster_ComputeSeverCount (w, 140.0f, 0u, 0, 0, 6) == 5 &&
		           QR_Monster_ComputeSeverCount (w, 300.0f, 0u, 0, 0, 6) == 5,
		       "Explosive classes (Rocket/Grenade/Mod) follow 3..5 bounds over 40..140");
		Check (QR_Monster_ComputeSeverCount (w, 65.0f, 0x0000u, 0, 0, 6) == 3 &&
		           QR_Monster_ComputeSeverCount (w, 65.0f, 0x8000u, 0, 0, 6) == 4,
		       "Explosive classes follow seed tie-break at midpoint dmg=65");
	}

	Check (QR_Monster_ComputeSeverCount (QR_WEAPON_MOD_NONEXPLOSIVE, 15.0f, 0xFFFFu, 0, 0, 5) == 1 &&
	           QR_Monster_ComputeSeverCount (QR_WEAPON_MOD_NONEXPLOSIVE, 32.5f, 0u, 0, 0, 5) == 1 &&
	           QR_Monster_ComputeSeverCount (QR_WEAPON_MOD_NONEXPLOSIVE, 32.5f, 0x8000u, 0, 0, 5) == 2 &&
	           QR_Monster_ComputeSeverCount (QR_WEAPON_MOD_NONEXPLOSIVE, 50.0f, 0u, 0, 0, 5) == 2,
	       "Mod non-explosive follows 1..2 over 15..50");

	for (int w : {QR_WEAPON_SHOTGUN, QR_WEAPON_NAILGUN, QR_WEAPON_SUPER_NAILGUN, QR_WEAPON_AXE})
	{
		Check (QR_Monster_ComputeSeverCount (w, 10.0f, 0xFFFFu, 0, 0, 5) == 1 &&
		           QR_Monster_ComputeSeverCount (w, 500.0f, 0xFFFFu, 0, 0, 5) == 1,
		       "Shotgun/Nailgun/SNG/Axe always yield fixed N=1");
	}

	Check (QR_Monster_ComputeSeverCount (QR_WEAPON_LIGHTNING, 30.0f, 0u, 0, 0, 5) == 5 &&
	           QR_Monster_ComputeSeverCount (QR_WEAPON_LIGHTNING, 30.0f, 0u, 0, 0, 6) == 6,
	       "Lightning yields all non-torso limbs");

	for (int w : {QR_WEAPON_SHOTGUN, QR_WEAPON_SUPER_SHOTGUN, QR_WEAPON_ROCKET, QR_WEAPON_LIGHTNING})
	{
		Check (QR_Monster_ComputeSeverCount (w, 200.0f, 0xFFFFu, 1, 0, 5) == 1 &&
		           QR_Monster_ComputeSeverCount (w, 200.0f, 0u, 1, 1, 5) == 2,
		       "Large monster ignores weapon range (1 normal, 2 with Quad)");
	}
}

void VerifyGibThresholdSmallScenarios ()
{
	Check (QR_Monster_EvalGibThreshold (-20.0f, 0, 0.0f, 0, 0.0f, "progs/soldier.mdl", "monster_army") == 0,
	       "Grunt with health=-20 fails gib threshold");
	const qr_kill_dismember_plan_t p_sg = ResolveTestKillDismember (0, 0, QR_WEAPON_SUPER_SHOTGUN, 56.0f, 0);
	const qr_kill_dismember_plan_t p_lg = ResolveTestKillDismember (0, 0, QR_WEAPON_LIGHTNING, 120.0f, 0);
	Check (p_sg.allow_gib == 0 && p_sg.mode == QR_KILL_DISMEMBER_NONE && p_sg.sever_count == 0 &&
	           p_sg.clamp_overkill == 0,
	       "Grunt above gib threshold disallows SSG dismemberment");
	Check (p_lg.allow_gib == 0 && p_lg.mode == QR_KILL_DISMEMBER_NONE && p_lg.sever_count == 0,
	       "Grunt above gib threshold disallows Lightning dismemberment");

	Check (QR_Monster_EvalGibThreshold (-35.0f, 0, 0.0f, 0, 0.0f, "progs/soldier.mdl", "monster_army") == 0 &&
	           QR_Monster_EvalGibThreshold (-36.0f, 0, 0.0f, 0, 0.0f, "progs/soldier.mdl", "monster_army") == 1,
	       "Grunt classic gib threshold triggers strictly at < -35");
	const qr_kill_dismember_plan_t p_ssg = ResolveTestKillDismember (1, 0, QR_WEAPON_SUPER_SHOTGUN, 56.0f, 0);
	const qr_kill_dismember_plan_t p_rk = ResolveTestKillDismember (1, 0, QR_WEAPON_ROCKET, 140.0f, 0);
	const qr_kill_dismember_plan_t p_lt = ResolveTestKillDismember (1, 0, QR_WEAPON_LIGHTNING, 30.0f, 0);
	Check (p_ssg.allow_gib == 1 && p_ssg.mode == QR_KILL_DISMEMBER_PARTIAL_RAGDOLL &&
	           p_ssg.sever_count >= 2 && p_ssg.sever_count <= 3 && p_ssg.clamp_overkill == 1,
	       "Grunt below threshold with SSG chooses partial ragdoll (N=2..3) and clamps health");
	Check (p_rk.allow_gib == 1 && p_rk.mode == QR_KILL_DISMEMBER_FULL_CHUNKS && p_rk.clamp_overkill == 0,
	       "Grunt below threshold when Rocket N covers 5 limbs chooses FULL chunks without clamping");
	Check (p_lt.allow_gib == 1 && p_lt.mode == QR_KILL_DISMEMBER_FULL_CHUNKS && p_lt.clamp_overkill == 0,
	       "Grunt below threshold with Lightning chooses FULL chunks without clamping");
}

void VerifyGibThresholdRemaster ()
{
	Check (QR_Monster_EvalGibThreshold (-34.0f, 0, 0.0f, 1, -35.0f, "progs/soldier.mdl", "monster_army") == 0 &&
	           QR_Monster_EvalGibThreshold (-35.0f, 0, 0.0f, 1, -35.0f, "progs/soldier.mdl", "monster_army") == 1 &&
	           QR_Monster_EvalGibThreshold (-40.0f, 0, 0.0f, 1, -35.0f, "progs/soldier.mdl", "monster_army") == 1,
	       "Remaster/AD gibhealth threshold triggers at <= gibhealth");
	Check (QR_Monster_EvalGibThreshold (-500.0f, 0, 0.0f, 1, -300.0f, "progs/soldier.mdl", "monster_army") == 0 &&
	           QR_Monster_EvalGibThreshold (-1.0f, 1, 1.0f, 1, -35.0f, "progs/soldier.mdl", "monster_army") == 1,
	       "Remaster/AD -300 nogib sentinel and gibondeath force exact gate");
	const int gh_above =
	    QR_Monster_EvalGibThreshold (-34.0f, 0, 0.0f, 1, -35.0f, "progs/custom.mdl", "monster_custom");
	const int gh_at = QR_Monster_EvalGibThreshold (-35.0f, 0, 0.0f, 1, -35.0f, "progs/custom.mdl", "monster_custom");
	const qr_kill_dismember_plan_t p_above = ResolveTestKillDismember (gh_above, 0, QR_WEAPON_ROCKET, 120.0f, 0);
	const qr_kill_dismember_plan_t p_at = ResolveTestKillDismember (gh_at, 0, QR_WEAPON_ROCKET, 120.0f, 0);
	Check (p_above.mode == QR_KILL_DISMEMBER_NONE && p_at.mode == QR_KILL_DISMEMBER_PARTIAL_RAGDOLL &&
	           p_at.sever_count == 4,
	       "Remaster gibhealth transitions from NONE above threshold to partial N at/below threshold");
}

void VerifyGibThresholdLargeMonsters ()
{
	Check (QR_Monster_EvalGibThreshold (-50.0f, 0, 0.0f, 0, 0.0f, "progs/ogre.mdl", "monster_ogre") == 0 &&
	           QR_Monster_EvalGibThreshold (-81.0f, 0, 0.0f, 0, 0.0f, "progs/ogre.mdl", "monster_ogre") == 1 &&
	           QR_Monster_EvalGibThreshold (-40.0f, 0, 0.0f, 0, 0.0f, "progs/shambler.mdl", "monster_shambler") == 0 &&
	           QR_Monster_EvalGibThreshold (-61.0f, 0, 0.0f, 0, 0.0f, "progs/shambler.mdl", "monster_shambler") == 1,
	       "Ogre and Shambler thresholds match original per-class gib boundaries");
	Check (QR_Monster_EvalGibThreshold (-25.0f, 0, 0.0f, 0, 0.0f, "progs/hknight.mdl", "monster_hell_knight") == 0 &&
	           QR_Monster_EvalGibThreshold (-41.0f, 0, 0.0f, 0, 0.0f, "progs/hknight.mdl", "monster_hell_knight") == 1,
	       "Hell Knight threshold matches original per-class gib boundary");
	const qr_kill_dismember_plan_t lg_no_gib = ResolveTestKillDismember (0, 1, QR_WEAPON_ROCKET, 200.0f, 1);
	const qr_kill_dismember_plan_t lg_1 = ResolveTestKillDismember (1, 1, QR_WEAPON_ROCKET, 200.0f, 0);
	const qr_kill_dismember_plan_t lg_2 = ResolveTestKillDismember (1, 1, QR_WEAPON_ROCKET, 200.0f, 1);
	Check (lg_no_gib.mode == QR_KILL_DISMEMBER_NONE && lg_no_gib.sever_count == 0,
	       "Large monster requires gib gate before severing");
	Check (lg_1.mode == QR_KILL_DISMEMBER_PARTIAL_RAGDOLL && lg_1.sever_count == 1 && lg_1.clamp_overkill == 1,
	       "Large monster below gib gate severs 1 limb and clamps");
	Check (lg_2.mode == QR_KILL_DISMEMBER_PARTIAL_RAGDOLL && lg_2.sever_count == 2 && lg_2.clamp_overkill == 1,
	       "Large monster with Quad below gib gate severs 2 limbs and clamps");
}

void VerifyGibThresholdExplosions ()
{
	const int grunt_exp_lo =
	    QR_Monster_EvalGibThreshold (-20.0f, 0, 0.0f, 0, 0.0f, "progs/soldier.mdl", "monster_army");
	const int grunt_exp_hi =
	    QR_Monster_EvalGibThreshold (-40.0f, 0, 0.0f, 0, 0.0f, "progs/soldier.mdl", "monster_army");
	const int fish_exp = QR_Monster_EvalGibThreshold (-200.0f, 0, 0.0f, 0, 0.0f, "progs/fish.mdl", "monster_fish");
	const int morph_lo = QR_Monster_EvalGibThreshold (-40.0f, 0, 0.0f, 0, 0.0f, "progs/morph_eg.mdl", "monster_morph");
	const int morph_hi = QR_Monster_EvalGibThreshold (-70.0f, 0, 0.0f, 0, 0.0f, "progs/morph_eg.mdl", "monster_morph");
	const qr_kill_dismember_plan_t p_lo = ResolveTestKillDismember (grunt_exp_lo, 0, QR_WEAPON_ROCKET, 120.0f, 0);
	const qr_kill_dismember_plan_t p_hi = ResolveTestKillDismember (grunt_exp_hi, 0, QR_WEAPON_ROCKET, 120.0f, 0);
	Check (p_lo.mode == QR_KILL_DISMEMBER_NONE && p_hi.allow_gib == 1 && p_hi.mode != QR_KILL_DISMEMBER_NONE &&
	           fish_exp == 0 && morph_lo == 0 && morph_hi == 1,
	       "Explosions obey gib threshold without is_explosion bypass (grunt, fish, morph)");
}

void VerifySyntheticPartialRagdollSpawn (const HumanoidFixture &fx)
{
	if (!fx.rig)
		return;
	const int syn_cnt = QR_MeshCut_CountNonTorsoParts (fx.rig, nullptr);
	Check (syn_cnt == 5, "Synthetic humanoid rig reports 5 root non-torso limbs");

	SetupFlatFloorWorld ();
	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 710;
	desc.model_key = &fx;
	desc.rig = fx.rig;
	desc.total_mass_kg = 75.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (28.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (28.0f, desc.prev_entity_mat12);
	desc.template_verts = fx.tpl_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fx.tpl_verts.size ());
	desc.surfaces = &fx.surf_slice;
	desc.num_surfaces = 1u;
	desc.meat_uv_box[0] = 0.14f;
	desc.meat_uv_box[1] = 0.25f;
	desc.meat_uv_box[2] = 0.36f;
	desc.meat_uv_box[3] = 0.75f;
	desc.impulse_scale = 1.0f;
	desc.impulse = {1, 1, {0.0f, 14.0f, 40.0f}, {0.0f, -1.0f, 0.0f}, 90.0f};
	desc.sever_closest_limb = 2;

	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1, "Synthetic partial ragdoll (N=2) spawns cleanly");
	qr_physics_stats_t  st {};
	qr_ragdoll_render_t rr {};
	QR_PhysicsCore_GetStats (&st);
	Check (st.active_ragdolls == 1u && st.active_chunks == 2u,
	       "Synthetic partial ragdoll (N=2) spawns exact 2 severed limb chunks");
	Check (QR_PhysicsCore_GetRagdollRender (710, &fx, &rr) == 1 && rr.is_severed == 1,
	       "Synthetic partial ragdoll marks is_severed");
	QR_PhysicsCore_ClearDynamic ();
}

#ifdef QR_SOURCE_DIR
void AccumulateChunkSplitCount (const qr_chunk_render_t &cr, int &out_w, int &out_b)
{
	if (cr.is_weapon_prop != 0)
		out_w++;
	else
		out_b++;
}

void CountDynamicAndFrozenChunksSplit (int &out_w, int &out_b)
{
	out_w = 0;
	out_b = 0;
	for (uint32_t s = 0u; s < QR_MAX_ACTIVE_CHUNKS; s++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetChunkRender (s, &cr) != 0)
			AccumulateChunkSplitCount (cr, out_w, out_b);
	}
	const uint32_t nf = QR_PhysicsCore_GetFrozenChunkCount ();
	for (uint32_t f = 0u; f < nf; f++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetFrozenChunkRender (f, &cr) != 0)
			AccumulateChunkSplitCount (cr, out_w, out_b);
	}
}

struct RuntimeGibPolicyCase
{
	const char *stem;
	const char *cls;
	float       mass_kg;
	int         sever_n;
	int         expect_full;
	int         exp_weapons;
	int         exp_body_exact_or_min;
};

void AssertPartialPolicyOutcome (const RuntimeGibPolicyCase &rc, qr_rig_t *rig, int wc, int bc)
{
	qr_ragdoll_render_t    rr {};
	qr_chunk_surf_render_t cap {};
	Check (wc == rc.exp_weapons && bc == rc.exp_body_exact_or_min,
	       (std::string (rc.stem) + " sever_n=" + std::to_string (rc.sever_n) +
	        " produces exact body chunks=" + std::to_string (rc.exp_body_exact_or_min))
	           .c_str ());
	const int exp_sev = (rc.sever_n > 0 || rc.exp_weapons > 0) ? 1 : 0;
	const int exp_limb = (rc.sever_n > 0) ? 1 : 0;
	Check (QR_PhysicsCore_GetRagdollRender (720, rig, &rr) == 1 && rr.is_severed == exp_sev &&
	           rr.limb_severed == exp_limb,
	       (std::string (rc.stem) + " ragdoll is_severed and limb_severed match expected state").c_str ());
	if (rc.sever_n > 0)
	{
		Check (QR_PhysicsCore_GetSeveredRagdollCap (720, rig, &cap) == 1 && cap.num_indices >= 3u &&
		           QR_PhysicsCore_GetSeveredRagdollCap (720, rig, nullptr) == 1,
		       (std::string (rc.stem) + " partial ragdoll (N=" + std::to_string (rc.sever_n) + ") has meat cap")
		           .c_str ());
		Check (QR_Monster_ResolveInitialKillSound (1, rc.sever_n, rr.limb_severed) == QR_GORE_SOUND_ORIGINAL_GIB,
		       (std::string (rc.stem) + " initial overkill partial sever resolves original gib sound").c_str ());
	}
	else
	{
		Check (QR_PhysicsCore_GetSeveredRagdollCap (720, rig, nullptr) == 0,
		       (std::string (rc.stem) + " intact ragdoll (N=0) has no meat cap even if weapon dropped").c_str ());
		Check (QR_Monster_ResolveInitialKillSound (1, rc.sever_n, rr.limb_severed) == QR_GORE_SOUND_NONE,
		       (std::string (rc.stem) + " intact ragdoll with weapon drop plays no gore sound").c_str ());
	}
	for (int f = 0; f < 60; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	Check (QR_PhysicsCore_GetRagdollRender (720, rig, &rr) == 1 && std::isfinite (rr.pelvis_world_qu[0]) &&
	           std::isfinite (rr.pelvis_world_qu[1]) && std::isfinite (rr.pelvis_world_qu[2]),
	       (std::string (rc.stem) + " N=" + std::to_string (rc.sever_n) + " stays finite after sim").c_str ());
}

void RunRuntimeGibPolicyCase (const ClassicTestPaths &paths, const RuntimeGibPolicyCase &rc)
{
	ClassicMdlSurface surf;
	const std::string qpath = std::string ("progs/") + rc.stem + ".mdl";
	if (!LoadClassicMdlFromPak (paths.pak0, qpath, surf) && !LoadClassicMdlFromPak (paths.pak1, qpath, surf))
		return;
	qr_rig_t *rig = LoadBakedQrigForClassicMdl (paths.rigs, rc.stem, surf);
	Check (rig != nullptr, (std::string ("Loaded rig for runtime gate case: ") + rc.stem).c_str ());
	if (!rig)
		return;

	const qr_dismember_preset_t *preset = QR_DismemberPresets_Find (qpath.c_str (), 0ull);
	const int                    total_parts = QR_MeshCut_CountNonTorsoParts (rig, preset);
	Check (total_parts >= 4,
	       (std::string (rc.stem) + " CountNonTorsoParts >= 4 (" + std::to_string (total_parts) + ")").c_str ());

	ClassicMdlSpawnMesh mesh;
	BuildClassicMdlSpawnMesh (surf, rig, mesh);
	const float uv_box[4] = {0.14f, 0.25f, 0.36f, 0.75f};

	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 720;
	desc.model_key = rig;
	desc.rig = rig;
	desc.total_mass_kg = rc.mass_kg;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (28.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (28.0f, desc.prev_entity_mat12);
	desc.template_verts = mesh.tpl.data ();
	desc.num_template_verts = surf.num_verts;
	desc.impulse_scale = 1.0f;
	desc.impulse = {1, 1, {0.0f, 14.0f, 38.0f}, {0.0f, -1.0f, 0.0f}, 110.0f};
	desc.surfaces = &mesh.surf_in;
	desc.num_surfaces = 1u;
	for (int k = 0; k < 4; k++)
		desc.meat_uv_box[k] = uv_box[k];
	desc.sever_closest_limb = rc.sever_n;
	desc.preset = preset;
	desc.ref_positions_xyz = preset ? mesh.ref_xyz.data () : nullptr;

	SetupFlatFloorWorld ();
	QR_PhysicsCore_SetDismemberEnabled (1);

	int wc = 0, bc = 0;
	if (rc.expect_full != 0)
	{
		const int spawned = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
		CountDynamicAndFrozenChunksSplit (wc, bc);
		Check (spawned >= rc.exp_weapons + rc.exp_body_exact_or_min && wc == rc.exp_weapons &&
		           bc >= rc.exp_body_exact_or_min,
		       (std::string (rc.stem) + " FULL chunks spawns all chunks + detached weapon(s)").c_str ());
	}
	else
	{
		Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1,
		       (std::string (rc.stem) + " ragdoll spawn N=" + std::to_string (rc.sever_n) + " succeeds").c_str ());
		CountDynamicAndFrozenChunksSplit (wc, bc);
		AssertPartialPolicyOutcome (rc, rig, wc, bc);
	}

	QR_PhysicsCore_ClearDynamic ();
	QR_Rig_Free (rig);
	(void)rc.cls;
}
#endif

void VerifyGoreAudioSmallMonsters ()
{
	const int allow_ssg_after_sg =
	    QR_Monster_EvalGibThreshold (-50.0f, 0, 0.0f, 0, 0.0f, "progs/soldier.mdl", "monster_army");
	const qr_kill_dismember_plan_t plan_ssg =
	    ResolveTestKillDismember (allow_ssg_after_sg, 0, QR_WEAPON_SUPER_SHOTGUN, 56.0f, 0);
	Check (allow_ssg_after_sg == 1 && plan_ssg.mode == QR_KILL_DISMEMBER_PARTIAL_RAGDOLL &&
	           plan_ssg.clamp_overkill == 1 && plan_ssg.sever_count >= 2 && plan_ssg.sever_count <= 3,
	       "Grunt SG then point-blank SSG overkill resolves partial sever");
	Check (QR_Monster_ResolveInitialKillSound (plan_ssg.allow_gib, plan_ssg.sever_count, 1) ==
	               QR_GORE_SOUND_ORIGINAL_GIB &&
	           QR_Monster_ShouldSuppressDeathGroan (plan_ssg.mode, plan_ssg.sever_count) == 1,
	       "Grunt partial overkill sever plays original gib sound and suppresses groan");

	const int allow_intact =
	    QR_Monster_EvalGibThreshold (-18.0f, 0, 0.0f, 0, 0.0f, "progs/soldier.mdl", "monster_army");
	const qr_kill_dismember_plan_t plan_intact =
	    ResolveTestKillDismember (allow_intact, 0, QR_WEAPON_SHOTGUN, 24.0f, 0);
	Check (allow_intact == 0 && plan_intact.mode == QR_KILL_DISMEMBER_NONE &&
	           QR_Monster_ResolveInitialKillSound (allow_intact, 0, 0) == QR_GORE_SOUND_NONE &&
	           QR_Monster_ShouldSuppressDeathGroan (plan_intact.mode, plan_intact.sever_count) == 0,
	       "Intact kill keeps death groan and suppresses initial gib sound");
	Check (QR_Monster_ResolveInitialKillSound (1, 0, 0) == QR_GORE_SOUND_NONE &&
	           QR_Monster_ResolveInitialKillSound (1, 2, 0) == QR_GORE_SOUND_NONE,
	       "Unsevered limb failsafe suppresses initial gib sound");

	const qr_kill_dismember_plan_t plan_full = ResolveTestKillDismember (1, 0, QR_WEAPON_LIGHTNING, 120.0f, 0);
	Check (plan_full.mode == QR_KILL_DISMEMBER_FULL_CHUNKS &&
	           QR_Monster_ShouldSuppressDeathGroan (plan_full.mode, plan_full.sever_count) == 0,
	       "Full chunks kill does not clamp overkill or double-suppress death groan");
}

void VerifyGoreAudioLargeAndPostDeath ()
{
	const int allow_ogre = QR_Monster_EvalGibThreshold (-85.0f, 0, 0.0f, 0, 0.0f, "progs/ogre.mdl", "monster_ogre");
	const qr_kill_dismember_plan_t plan_ogre = ResolveTestKillDismember (allow_ogre, 1, QR_WEAPON_ROCKET, 120.0f, 0);
	const int allow_sham =
	    QR_Monster_EvalGibThreshold (-65.0f, 0, 0.0f, 0, 0.0f, "progs/shambler.mdl", "monster_shambler");
	const qr_kill_dismember_plan_t plan_sham = ResolveTestKillDismember (allow_sham, 1, QR_WEAPON_ROCKET, 120.0f, 0);
	Check (plan_ogre.mode == QR_KILL_DISMEMBER_PARTIAL_RAGDOLL && plan_ogre.clamp_overkill == 1 &&
	           plan_ogre.sever_count == 1 &&
	           QR_Monster_ResolveInitialKillSound (plan_ogre.allow_gib, plan_ogre.sever_count, 1) ==
	               QR_GORE_SOUND_ORIGINAL_GIB &&
	           QR_Monster_ShouldSuppressDeathGroan (plan_ogre.mode, plan_ogre.sever_count) == 1,
	       "Ogre initial overkill partial sever plays original gib sound and suppresses groan");
	Check (plan_sham.mode == QR_KILL_DISMEMBER_PARTIAL_RAGDOLL && plan_sham.clamp_overkill == 1 &&
	           plan_sham.sever_count == 1 &&
	           QR_Monster_ResolveInitialKillSound (plan_sham.allow_gib, plan_sham.sever_count, 1) ==
	               QR_GORE_SOUND_ORIGINAL_GIB &&
	           QR_Monster_ShouldSuppressDeathGroan (plan_sham.mode, plan_sham.sever_count) == 1,
	       "Shambler initial overkill partial sever plays original gib sound and suppresses groan");

	Check (QR_Monster_ResolvePostDeathSound (0, 1) == QR_GORE_SOUND_LIMB_SEVER &&
	           QR_Monster_ResolvePostDeathSound (1, 0) == QR_GORE_SOUND_ORIGINAL_GIB &&
	           QR_Monster_ResolvePostDeathSound (0, 0) == QR_GORE_SOUND_NONE,
	       "Post-death lying limb sever uses z_hit sound while crusher uses original gib sound");
}

void TestGibGateAndDamageSeverPolicy (const HumanoidFixture &fx)
{
	VerifySeverCountFormulaRules ();
	VerifyWeaponClassSeverRanges ();
	VerifyGibThresholdSmallScenarios ();
	VerifyGibThresholdRemaster ();
	VerifyGibThresholdLargeMonsters ();
	VerifyGibThresholdExplosions ();
	VerifySyntheticPartialRagdollSpawn (fx);

#ifdef QR_SOURCE_DIR
	ClassicTestPaths paths;
	if (!ResolveClassicTestPaths (paths))
		return;
	Check (LoadUserYamlPresetsForTest (paths.yaml_path) > 0,
	       "Loaded user qray.dismember.yaml for end-to-end runtime gate tests");

	static const RuntimeGibPolicyCase kCases[12] = {
		{"soldier", "monster_army", 35.0f, 0, 0, 1, 0},
		{"soldier", "monster_army", 35.0f, 2, 0, 1, 2},
		{"soldier", "monster_army", 35.0f, 3, 0, 1, 3},
		{"soldier", "monster_army", 35.0f, 5, 1, 1, 6},
		{"ogre", "monster_ogre", 180.0f, 0, 0, 2, 0},
		{"ogre", "monster_ogre", 180.0f, 1, 0, 2, 1},
		{"ogre", "monster_ogre", 180.0f, 2, 0, 2, 2},
		{"shambler", "monster_shambler", 180.0f, 0, 0, 0, 0},
		{"shambler", "monster_shambler", 180.0f, 1, 0, 0, 1},
		{"shambler", "monster_shambler", 180.0f, 2, 0, 0, 2},
		{"knight", "monster_knight", 75.0f, 2, 0, 1, 2},
		{"knight", "monster_knight", 75.0f, 5, 1, 1, 5},
	};
	for (const auto &rc : kCases)
		RunRuntimeGibPolicyCase (paths, rc);

	VerifyGoreAudioSmallMonsters ();
	VerifyGoreAudioLargeAndPostDeath ();
	QR_DismemberPresets_Shutdown ();
#endif
}

void VerifyClassicFrozenRemnantsImmobile (uint32_t frozen_n)
{
	std::vector<std::array<float, 3>> saved (frozen_n);
	for (uint32_t i = 0u; i < frozen_n; i++)
	{
		qr_chunk_render_t cr {};
		Check (QR_PhysicsCore_GetFrozenChunkRender (i, &cr) == 1, "Classic frozen soldier remnant render accessible");
		saved[i] = {cr.curr_pos_qu[0], cr.curr_pos_qu[1], cr.curr_pos_qu[2]};
	}
	if (!saved.empty ())
	{
		int retired[4] {};
		QR_PhysicsCore_ApplyExplosion (saved.back ().data (), 250.0f, 200.0f, 1, retired, 4);
		for (int f = 0; f < 60; f++)
		{
			QR_PhysicsCore_Step (1.0f / 60.0f);
			QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
		}
		bool immobile = (QR_PhysicsCore_GetFrozenChunkCount () == frozen_n);
		for (uint32_t i = 0u; i < frozen_n && immobile; i++)
		{
			qr_chunk_render_t cr {};
			if (QR_PhysicsCore_GetFrozenChunkRender (i, &cr) != 1 ||
			    std::fabs (cr.curr_pos_qu[0] - saved[i][0]) > 1e-4f ||
			    std::fabs (cr.curr_pos_qu[1] - saved[i][1]) > 1e-4f ||
			    std::fabs (cr.curr_pos_qu[2] - saved[i][2]) > 1e-4f)
				immobile = false;
		}
		Check (immobile, "Classic frozen soldier limbless torso cannot be moved by 200-dmg blast");
	}
}

#ifdef QR_SOURCE_DIR
void VerifyClassicSoldierBlastStaticFreeze (qr_ragdoll_spawn_desc_t &desc, qr_rig_t *rig)
{
	SetupFlatFloorWorld ();
	desc.entnum = 804;
	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1,
	       "Spawned classic preset soldier ragdoll for progressive post-death test");
	for (int f = 0; f < 30; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}

	int retired[4] {};
	int total_ret = 0;
	for (int wave = 0; wave < 4 && total_ret == 0; wave++)
	{
		QR_PhysicsCore_UpdateRagdollsSkinning (64);
		qr_ragdoll_render_t rr {};
		if (QR_PhysicsCore_GetRagdollRender (804, rig, &rr) != 1)
			break;
		total_ret += QR_PhysicsCore_ApplyExplosion (rr.pelvis_world_qu, 220.0f, 85.0f, 1, retired, 4);
		for (int f = 0; f < 15; f++)
		{
			QR_PhysicsCore_Step (1.0f / 60.0f);
			QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
		}
	}
	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	qr_physics_stats_t st {};
	QR_PhysicsCore_GetStats (&st);
	const uint32_t frozen_n = QR_PhysicsCore_GetFrozenChunkCount ();
	Check (total_ret == 1 && st.active_ragdolls == 0u && st.dynamic_chunks == 0u && frozen_n >= 4u,
	       "Classic preset soldier severs all limbs across blasts and settles into static frozen torso");
	VerifyClassicFrozenRemnantsImmobile (frozen_n);
}

int FinishClassicRayBlasts (qr_rig_t *rig, int init_retired)
{
	int ray_total_ret = init_retired;
	int ray_ret[4] {};
	if (ray_total_ret != 0)
		return ray_total_ret;

	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	qr_ragdoll_render_t rr_post {};
	Check (QR_PhysicsCore_GetRagdollRender (805, rig, &rr_post) == 1 &&
	           std::isfinite (rr_post.pelvis_world_qu[0]) && std::isfinite (rr_post.pelvis_world_qu[1]) &&
	           std::isfinite (rr_post.pelvis_world_qu[2]),
	       "Classic preset soldier partial ragdoll stays finite after SSG ray rebuild");

	for (int wave = 0; wave < 4 && ray_total_ret == 0; wave++)
	{
		QR_PhysicsCore_UpdateRagdollsSkinning (64);
		qr_ragdoll_render_t rr_w {};
		if (QR_PhysicsCore_GetRagdollRender (805, rig, &rr_w) != 1)
			break;
		ray_total_ret += QR_PhysicsCore_ApplyExplosion (rr_w.pelvis_world_qu, 220.0f, 85.0f, 1, ray_ret, 4);
		for (int f = 0; f < 15; f++)
		{
			QR_PhysicsCore_Step (1.0f / 60.0f);
			QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
		}
	}
	return ray_total_ret;
}

void VerifyClassicSoldierRayStaticFreeze (qr_ragdoll_spawn_desc_t &desc, qr_rig_t *rig)
{
	QR_PhysicsCore_ClearDynamic ();
	desc.entnum = 805;
	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1,
	       "Spawned classic preset soldier ragdoll for ray-hit post-death test");
	for (int f = 0; f < 30; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	qr_ragdoll_render_t rr_ray {};
	Check (QR_PhysicsCore_GetRagdollRender (805, rig, &rr_ray) == 1,
	       "Classic preset soldier render available before SSG ray hit");

	int                             ray_ret[4] {};
	int                             ray_ret_cnt = 0, ray_severed = 0;
	float                           ray_hit_qu[3] {};
	const qr_physics_hit_ray_desc_t rdesc {
		{rr_ray.pelvis_world_qu[0], rr_ray.pelvis_world_qu[1], rr_ray.pelvis_world_qu[2] + 96.0f},
		{rr_ray.pelvis_world_qu[0], rr_ray.pelvis_world_qu[1], rr_ray.pelvis_world_qu[2] - 48.0f},
		0.0f,
		56.0f,
		-1,
		QR_WEAPON_SUPER_SHOTGUN,
		0,
		0x55AAu,
		1,
	};
	qr_physics_hit_ray_out_t rout {nullptr, ray_ret, &ray_ret_cnt, ray_hit_qu, &ray_severed, 4};
	const int                ssg_hit = QR_PhysicsCore_ApplyHitRay (&rdesc, &rout);
	Check (ssg_hit == 1 && (ray_severed == 1 || ray_ret_cnt == 1),
	       "Classic preset Super Shotgun ray severs limb(s) or retires limbless torso cleanly");

	for (int f = 0; f < 15; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	const int ray_total_ret = FinishClassicRayBlasts (rig, ray_ret_cnt);
	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	qr_physics_stats_t st_ray {};
	QR_PhysicsCore_GetStats (&st_ray);
	const uint32_t frozen_ray_n = QR_PhysicsCore_GetFrozenChunkCount ();
	Check (ray_total_ret == 1 && st_ray.active_ragdolls == 0u && st_ray.dynamic_chunks == 0u && frozen_ray_n >= 4u,
	       "Classic preset soldier after SSG ray finishes into static frozen torso");
	VerifyClassicFrozenRemnantsImmobile (frozen_ray_n);
}
#endif

void TestClassicPresetPostDeathStaticFreeze ()
{
#ifdef QR_SOURCE_DIR
	ClassicTestPaths paths;
	if (!ResolveClassicTestPaths (paths))
		return;
	LoadUserYamlPresetsForTest (paths.yaml_path);

	ClassicMdlSurface surf;
	if (LoadClassicMdlFromPak (paths.pak0, "progs/soldier.mdl", surf))
	{
		qr_rig_t                    *rig = LoadBakedQrigForClassicMdl (paths.rigs, "soldier", surf);
		const qr_dismember_preset_t *preset = QR_DismemberPresets_Find ("progs/soldier.mdl", 0ull);
		if (rig && preset)
		{
			ClassicMdlSpawnMesh mesh;
			BuildClassicMdlSpawnMesh (surf, rig, mesh);
			qr_ragdoll_spawn_desc_t desc {};
			desc.model_key = rig;
			desc.rig = rig;
			desc.total_mass_kg = 55.0f;
			desc.pose_dt = 0.05f;
			desc.entity_dt = 0.05f;
			BuildIdentityMat12AtZ (28.0f, desc.curr_entity_mat12);
			BuildIdentityMat12AtZ (28.0f, desc.prev_entity_mat12);
			desc.template_verts = mesh.tpl.data ();
			desc.num_template_verts = surf.num_verts;
			desc.impulse_scale = 1.0f;
			desc.surfaces = &mesh.surf_in;
			desc.num_surfaces = 1u;
			desc.preset = preset;
			desc.ref_positions_xyz = mesh.ref_xyz.data ();

			VerifyClassicSoldierBlastStaticFreeze (desc, rig);
			VerifyClassicSoldierRayStaticFreeze (desc, rig);
		}
		QR_Rig_Free (rig);
	}
	QR_PhysicsCore_ClearDynamic ();
	QR_DismemberPresets_Shutdown ();
#endif
}

bool IsValidChunkImpactEvent (const qr_chunk_impact_t &ev, int seq_count)
{
	if (ev.speed_m_s < 1.35f || !std::isfinite (ev.pos_qu[0]) || !std::isfinite (ev.pos_qu[1]) ||
	    !std::isfinite (ev.pos_qu[2]))
		return false;
	return ev.bounce_index >= 0 && ev.bounce_index < 3 && seq_count <= 3;
}

#ifdef QR_SOURCE_DIR
void VerifyDetachedWeaponGroundImpacts ()
{
	ClassicTestPaths paths;
	if (!ResolveClassicTestPaths (paths))
		return;
	LoadUserYamlPresetsForTest (paths.yaml_path);

	ClassicMdlSurface surf;
	if (!LoadClassicMdlFromPak (paths.pak0, "progs/soldier.mdl", surf))
	{
		QR_DismemberPresets_Shutdown ();
		return;
	}
	qr_rig_t                    *rig = LoadBakedQrigForClassicMdl (paths.rigs, "soldier", surf);
	const qr_dismember_preset_t *preset = QR_DismemberPresets_Find ("progs/soldier.mdl", 0ull);
	if (rig && preset)
	{
		SetupFlatFloorWorld ();
		ClassicMdlSpawnMesh mesh;
		BuildClassicMdlSpawnMesh (surf, rig, mesh);

		qr_ragdoll_spawn_desc_t wdesc {};
		wdesc.entnum = 91;
		wdesc.model_key = rig;
		wdesc.rig = rig;
		wdesc.total_mass_kg = 55.0f;
		wdesc.pose_dt = 0.05f;
		wdesc.entity_dt = 0.05f;
		BuildIdentityMat12AtZ (36.0f, wdesc.curr_entity_mat12);
		BuildIdentityMat12AtZ (36.0f, wdesc.prev_entity_mat12);
		wdesc.template_verts = mesh.tpl.data ();
		wdesc.num_template_verts = surf.num_verts;
		wdesc.impulse_scale = 1.0f;
		wdesc.surfaces = &mesh.surf_in;
		wdesc.num_surfaces = 1u;
		wdesc.preset = preset;
		wdesc.ref_positions_xyz = mesh.ref_xyz.data ();

		const int wspawned = QR_PhysicsCore_SpawnDetachedWeaponsOnly (&wdesc);
		Check (wspawned >= 1, "Detached weapon spawned for floor impact test");
		int               weapon_impacts = 0;
		qr_chunk_impact_t ev {};
		for (int f = 0; f < 120; f++)
		{
			QR_PhysicsCore_Step (1.0f / 60.0f);
			QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
			while (QR_PhysicsCore_PopChunkImpact (&ev))
			{
				if (ev.is_weapon_prop != 0 && ev.speed_m_s >= 1.35f)
					weapon_impacts++;
			}
		}
		Check (weapon_impacts >= 1, "Detached weapon landing emits >= 1 weapon impact event");
	}
	QR_Rig_Free (rig);
	QR_DismemberPresets_Shutdown ();
}
#endif

void VerifyClearDynamicDrainsImpacts (const qr_ragdoll_spawn_desc_t &desc)
{
	qr_chunk_impact_t ev {};
	SetupFlatFloorWorld ();
	Check (QR_PhysicsCore_SpawnDismemberedChunks (&desc) >= 4, "Spawned chunks for impact queue clear test");
	for (int f = 0; f < 120; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	QR_PhysicsCore_ClearDynamic ();
	Check (QR_PhysicsCore_PopChunkImpact (&ev) == 0, "ClearDynamic drains any unpopped chunk impact events");
}

void TestChunkGroundImpactEvents (const HumanoidFixture &fx)
{
	SetupFlatFloorWorld ();
	qr_ragdoll_spawn_desc_t desc {};
	FillHumanoidDismemberDesc (fx, 90, 0.0f, 0.0f, 36.0f, desc);
	desc.impulse = {1, 1, {0.0f, 0.0f, 32.0f}, {0.0f, 0.0f, 1.0f}, 95.0f};

	const int spawned = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	Check (spawned >= 4, "Spawned flesh chunks for ground impact event test");

	int                               flesh_impacts = 0;
	bool                              all_valid = true;
	std::unordered_map<uint64_t, int> seq_counts;
	qr_chunk_impact_t                 ev {};
	for (int f = 0; f < 180; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
		while (QR_PhysicsCore_PopChunkImpact (&ev))
		{
			flesh_impacts++;
			const int cnt = ++seq_counts[ev.chunk_seq];
			if (!IsValidChunkImpactEvent (ev, cnt))
				all_valid = false;
		}
	}
	Check (flesh_impacts >= 1, "Falling flesh chunks emit >= 1 ground impact event");
	Check (all_valid, "All chunk impact events satisfy speed/bounds/cooldown/bounce-cap invariants");

	int resting_impacts = 0;
	for (int f = 0; f < 60; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
		while (QR_PhysicsCore_PopChunkImpact (&ev))
			resting_impacts++;
	}
	Check (resting_impacts == 0, "Settled/resting chunks emit zero spurious floor impacts");

#ifdef QR_SOURCE_DIR
	VerifyDetachedWeaponGroundImpacts ();
#endif
	VerifyClearDynamicDrainsImpacts (desc);
}

void BuildTestBoxMesh (float hx, float hy, float hz, std::vector<float> &verts, std::vector<uint32_t> &indices)
{
	const float p[8][3] = {
		{-hx, -hy, -hz}, {+hx, -hy, -hz}, {+hx, +hy, -hz}, {-hx, +hy, -hz},
		{-hx, -hy, +hz}, {+hx, -hy, +hz}, {+hx, +hy, +hz}, {-hx, +hy, +hz},
	};
	for (const auto &v : p)
	{
		verts.push_back (v[0]);
		verts.push_back (v[1]);
		verts.push_back (v[2]);
	}
	const uint32_t faces[12][3] = {
		{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7},
		{0, 1, 5}, {0, 5, 4}, {3, 7, 6}, {3, 6, 2},
		{0, 4, 7}, {0, 7, 3}, {1, 2, 6}, {1, 6, 5},
	};
	for (const auto &f : faces)
	{
		indices.push_back (f[0]);
		indices.push_back (f[1]);
		indices.push_back (f[2]);
	}
}

qr_kinematic_sync_t MakeTestKinematicBrush (uint64_t key, const std::vector<float> &verts,
                                            const std::vector<uint32_t> &inds, float ox, float oz)
{
	qr_kinematic_sync_t b {};
	b.brush_key = key;
	b.mesh = {verts.data (), static_cast<uint32_t> (verts.size () / 3u),
	          inds.data (), static_cast<uint32_t> (inds.size ())};
	b.origin_qu[0] = ox;
	b.origin_qu[2] = oz;
	return b;
}

int StepBrushAndChunks (qr_kinematic_sync_t &brush, int frames, float dt, bool count_impacts)
{
	int               impacts = 0;
	qr_chunk_impact_t imp_ev {};
	for (int f = 0; f < frames; f++)
	{
		QR_PhysicsCore_SyncKinematicBrushes (&brush, 1u, dt);
		QR_PhysicsCore_Step (dt);
		QR_PhysicsCore_UpdateChunks (dt, QR_MAX_ACTIVE_CHUNKS);
		if (count_impacts)
		{
			while (QR_PhysicsCore_PopChunkImpact (&imp_ev))
			{
				if (imp_ev.speed_m_s >= 1.35f)
					impacts++;
			}
		}
	}
	return impacts;
}

float FindFrozenChunkZExtreme (bool find_min)
{
	float z_best = find_min ? 1e9f : -1e9f;
	for (uint32_t i = 0u; i < QR_PhysicsCore_GetFrozenChunkCount (); i++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetFrozenChunkRender (i, &cr) != 1)
			continue;
		z_best = find_min ? std::min (z_best, cr.curr_pos_qu[2]) : std::max (z_best, cr.curr_pos_qu[2]);
	}
	return z_best;
}

void RunLiftDropSubtestA (const HumanoidFixture &fx, qr_kinematic_sync_t &lift)
{
	SetupFlatFloorWorld (4096.0f);
	lift.origin_qu[0] = 0.0f;
	lift.origin_qu[1] = 0.0f;
	lift.origin_qu[2] = 96.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);

	qr_ragdoll_spawn_desc_t desc {};
	FillHumanoidDismemberDesc (fx, 901, 0.0f, 0.0f, 102.0f, desc);
	desc.impulse_scale = 0.25f;
	desc.impulse = {1, 0, {0.0f, 0.0f, 126.0f}, {0.0f, 0.0f, -1.0f}, 25.0f, 0, QR_DISMEMBER_UPPER};
	const int spawned_a = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	Check (spawned_a >= 2, "Lift-drop test spawns >= 2 chunks including heavy remnant");

	StepBrushAndChunks (lift, 240, 1.0f / 60.0f, false);
	const uint32_t frozen_a = QR_PhysicsCore_GetFrozenChunkCount ();
	uint32_t       promoted = 0u, pending = 0u;
	uint64_t       mut_gen_0 = 0u;
	QR_PhysicsCore_GetFrozenStaticState (&promoted, &pending, &mut_gen_0);
	Check (QR_PhysicsCore_GetDynamicChunkCount () == 0u && frozen_a == static_cast<uint32_t> (spawned_a),
	       "Lift-top chunks freeze after settling on raised lift");
	Check (promoted == 0u && pending == 0u,
	       "Chunks resting on moving lift stay non-static (no static BLAS rebuild hitch)");
	Check (FindFrozenChunkZExtreme (true) >= 98.0f, "Frozen chunks start resting on top of raised z=100 QU lift");

	qr_chunk_impact_t imp_ev {};
	while (QR_PhysicsCore_PopChunkImpact (&imp_ev)) {}

	lift.origin_qu[0] += 700.0f;
	lift.origin_qu[2] -= 12.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);
	Check (QR_PhysicsCore_GetDynamicChunkCount () == static_cast<uint32_t> (spawned_a),
	       "All frozen lift chunks (including heavy remnant) thaw immediately when lift moves");

	int fall_impacts = 0;
	for (int f = 0; f < 30; f++)
	{
		lift.origin_qu[0] += 8.0f;
		lift.origin_qu[2] = std::max (4.0f, lift.origin_qu[2] - 3.0f);
		fall_impacts += StepBrushAndChunks (lift, 1, 1.0f / 60.0f, true);
	}
	fall_impacts += StepBrushAndChunks (lift, 240, 1.0f / 60.0f, true);

	QR_PhysicsCore_GetFrozenStaticState (&promoted, &pending, &mut_gen_0);
	Check (QR_PhysicsCore_GetDynamicChunkCount () == 0u && FindFrozenChunkZExtreme (false) < 40.0f,
	       "Thawed chunks and heavy remnant fall onto lower static floor and re-freeze");
	Check (fall_impacts >= 1, "Thawed chunks falling onto floor emit fresh landing impact sound event");
	Check (pending == frozen_a && promoted == 0u,
	       "Chunks re-frozen away on static BSP floor become eligible for static BLAS promotion");
}

void RunRisingLiftSubtestB (const HumanoidFixture &fx, qr_kinematic_sync_t &lift)
{
	QR_PhysicsCore_ClearDynamic ();
	SetupFlatFloorWorld (4096.0f);
	lift.origin_qu[0] = 0.0f;
	lift.origin_qu[1] = 0.0f;
	lift.origin_qu[2] = 12.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 120.0f);

	qr_ragdoll_spawn_desc_t desc {};
	FillHumanoidDismemberDesc (fx, 902, 0.0f, 0.0f, 18.0f, desc);
	desc.impulse_scale = 0.25f;
	desc.impulse = {1, 0, {0.0f, 0.0f, 42.0f}, {0.0f, 0.0f, -1.0f}, 25.0f, 0, QR_DISMEMBER_UPPER};
	const int spawned_b = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	Check (spawned_b >= 2, "Lift-rise test spawns >= 2 chunks on low lift");

	StepBrushAndChunks (lift, 420, 1.0f / 120.0f, false);
	uint32_t promoted = 0u, pending = 0u;
	uint64_t mut_rise_before = 0u;
	QR_PhysicsCore_GetFrozenStaticState (&promoted, &pending, &mut_rise_before);
	Check (QR_PhysicsCore_GetDynamicChunkCount () == 0u && promoted == 0u && pending == 0u,
	       "Chunks freeze on stationary low lift without static BLAS promotion");

	for (int f = 0; f < 210; f++)
	{
		lift.origin_qu[2] += 0.4f;
		StepBrushAndChunks (lift, 1, 1.0f / 120.0f, false);
	}
	StepBrushAndChunks (lift, 360, 1.0f / 120.0f, false);

	uint64_t mut_rise_after = 0u;
	QR_PhysicsCore_GetFrozenStaticState (&promoted, &pending, &mut_rise_after);
	Check (QR_PhysicsCore_GetDynamicChunkCount () == 0u && FindFrozenChunkZExtreme (true) >= 96.0f,
	       "Frozen chunks wake at 120 FPS, ride +84 QU rising lift to top, and settle cleanly");
	Check (promoted == 0u && pending == 0u && mut_rise_after == mut_rise_before,
	       "Lift rise & settle causes zero static BLAS mutations or hitches");
}

void RunDoorBumpSubtestC (const HumanoidFixture &fx)
{
	QR_PhysicsCore_ClearDynamic ();
	SetupFlatFloorWorld (4096.0f);
	qr_ragdoll_spawn_desc_t desc {};
	FillHumanoidDismemberDesc (fx, 903, 0.0f, 0.0f, 2.0f, desc);
	desc.impulse = {1, 0, {0.0f, 0.0f, 24.0f}, {0.0f, 0.0f, 1.0f}, 10.0f, 0, QR_DISMEMBER_FULL};
	Check (QR_PhysicsCore_SpawnDismemberedChunks (&desc) >= 2, "Spawned static floor chunks for door push test");
	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}
	QR_PhysicsCore_PromoteFrozenChunksToStatic ();
	uint32_t promoted = 0u, pending = 0u;
	uint64_t mut_door_before = 0u;
	QR_PhysicsCore_GetFrozenStaticState (&promoted, &pending, &mut_door_before);
	Check (promoted >= 2u && pending == 0u, "Static floor chunks promote to static BLAS before door test");

	std::vector<float>    door_v;
	std::vector<uint32_t> door_i;
	BuildTestBoxMesh (12.0f, 256.0f, 48.0f, door_v, door_i);
	qr_kinematic_sync_t door = MakeTestKinematicBrush (9002ull, door_v, door_i, -140.0f, 48.0f);
	QR_PhysicsCore_SyncKinematicBrushes (&door, 1u, 1.0f / 60.0f);
	for (int f = 0; f < 75; f++)
	{
		door.origin_qu[0] += 4.0f;
		StepBrushAndChunks (door, 1, 1.0f / 60.0f, false);
	}
	uint64_t mut_door_after = 0u;
	QR_PhysicsCore_GetFrozenStaticState (&promoted, &pending, &mut_door_after);
	Check (mut_door_after > mut_door_before,
	       "Sweeping door past static-promoted chunk wakes it and bumps static mut_gen to prevent BLAS ghost");
}

void RunPvsCullSubtestD (const HumanoidFixture &fx, qr_kinematic_sync_t &lift)
{
	QR_PhysicsCore_ClearDynamic ();
	SetupFlatFloorWorld (4096.0f);
	lift.origin_qu[0] = 0.0f;
	lift.origin_qu[1] = 0.0f;
	lift.origin_qu[2] = 96.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);

	qr_ragdoll_spawn_desc_t desc {};
	FillHumanoidDismemberDesc (fx, 904, 0.0f, 0.0f, 102.0f, desc);
	desc.impulse_scale = 0.25f;
	desc.impulse = {1, 0, {0.0f, 0.0f, 126.0f}, {0.0f, 0.0f, -1.0f}, 20.0f, 0, QR_DISMEMBER_UPPER};
	Check (QR_PhysicsCore_SpawnDismemberedChunks (&desc) >= 2, "PVS-cull reentry test spawns chunks on lift");
	StepBrushAndChunks (lift, 240, 1.0f / 60.0f, false);

	QR_PhysicsCore_SyncKinematicBrushes (nullptr, 0u, 1.0f / 60.0f);
	QR_PhysicsCore_Step (1.0f / 60.0f);
	lift.origin_qu[0] = 900.0f;
	lift.origin_qu[2] = 8.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);
	Check (QR_PhysicsCore_GetDynamicChunkCount () >= 2u,
	       "Re-adding PVS-culled lift at new position wakes frozen chunks left at old position");
	StepBrushAndChunks (lift, 240, 1.0f / 60.0f, false);
	Check (FindFrozenChunkZExtreme (false) < 40.0f,
	       "Chunks woken at old culled-lift position fall cleanly to z=0 floor");
}

void RunSleepingRagdollWakeSubtestE (const HumanoidFixture &fx, qr_kinematic_sync_t &lift)
{
	QR_PhysicsCore_ClearDynamic ();
	SetupFlatFloorWorld (4096.0f);
	lift.origin_qu[0] = 0.0f;
	lift.origin_qu[1] = 0.0f;
	lift.origin_qu[2] = 96.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);

	qr_ragdoll_spawn_desc_t desc {};
	FillHumanoidDismemberDesc (fx, 905, 0.0f, 0.0f, 102.0f, desc);
	desc.impulse = {};
	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1, "Sleeping ragdoll spawns on raised lift");
	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);
		QR_PhysicsCore_Step (1.0f / 60.0f);
	}
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	qr_ragdoll_render_t rr_sleep {};
	Check (QR_PhysicsCore_GetRagdollRender (905, &fx, &rr_sleep) == 1 && rr_sleep.sleeping == 1 &&
	           rr_sleep.pelvis_world_qu[2] >= 98.0f,
	       "Ragdoll sleeps intact on raised lift before drop");

	for (int f = 0; f < 30; f++)
	{
		lift.origin_qu[0] += 32.0f;
		lift.origin_qu[2] = std::max (4.0f, lift.origin_qu[2] - 3.5f);
		QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);
		QR_PhysicsCore_Step (1.0f / 60.0f);
	}
	for (int f = 0; f < 180; f++)
	{
		QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);
		QR_PhysicsCore_Step (1.0f / 60.0f);
	}
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	qr_ragdoll_render_t rr_fallen {};
	Check (QR_PhysicsCore_GetRagdollRender (905, &fx, &rr_fallen) == 1 && rr_fallen.pelvis_world_qu[2] < 40.0f,
	       "Sleeping ragdoll wakes atomically when lift leaves and falls to lower floor");
}

void RunStackedChunksCascadeSubtestF (const HumanoidFixture &fx, qr_kinematic_sync_t &lift)
{
	QR_PhysicsCore_ClearDynamic ();
	SetupFlatFloorWorld (4096.0f);
	lift.origin_qu[0] = 0.0f;
	lift.origin_qu[1] = 0.0f;
	lift.origin_qu[2] = 96.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);

	qr_ragdoll_spawn_desc_t desc {};
	FillHumanoidDismemberDesc (fx, 906, 0.0f, 0.0f, 100.0f, desc);
	desc.impulse_scale = 0.25f;
	desc.impulse = {1, 0, {0.0f, 0.0f, 120.0f}, {0.0f, 0.0f, -1.0f}, 2.0f, 0, QR_DISMEMBER_UPPER};
	const int lower_n = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	StepBrushAndChunks (lift, 240, 1.0f / 60.0f, false);
	Check (QR_PhysicsCore_GetDynamicChunkCount () == 0u &&
	           QR_PhysicsCore_GetFrozenChunkCount () == static_cast<uint32_t> (lower_n),
	       "Lower chunk layer freezes on lift before stacking upper chunks");

	FillHumanoidDismemberDesc (fx, 907, 0.0f, 0.0f, 122.0f, desc);
	desc.impulse_scale = 0.25f;
	desc.impulse = {1, 0, {0.0f, 0.0f, 145.0f}, {0.0f, 0.0f, -1.0f}, 1.0f, 0, QR_DISMEMBER_UPPER};
	const int upper_n = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	StepBrushAndChunks (lift, 240, 1.0f / 60.0f, false);
	const uint32_t total_stack = static_cast<uint32_t> (lower_n + upper_n);
	uint32_t       promoted = 0u, pending = 0u;
	uint64_t       mut_gen_0 = 0u;
	QR_PhysicsCore_GetFrozenStaticState (&promoted, &pending, &mut_gen_0);
	Check (QR_PhysicsCore_GetDynamicChunkCount () == 0u && QR_PhysicsCore_GetFrozenChunkCount () == total_stack &&
	           pending == 0u,
	       "Stacked upper chunks freeze atop lift pile without static BLAS promotion");

	lift.origin_qu[0] += 900.0f;
	lift.origin_qu[2] = 8.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);
	Check (QR_PhysicsCore_GetDynamicChunkCount () == total_stack,
	       "Cascade wakes every lower and stacked upper frozen chunk together when lift moves");
	StepBrushAndChunks (lift, 240, 1.0f / 60.0f, false);
	Check (FindFrozenChunkZExtreme (false) < 45.0f, "All cascade-woken stacked chunks fall onto z=0 floor");
}

#ifdef QR_SOURCE_DIR
void RunDetachedOgreWeaponLiftSubtestG (qr_kinematic_sync_t &lift)
{
	ClassicTestPaths paths;
	if (!ResolveClassicTestPaths (paths))
		return;
	LoadUserYamlPresetsForTest (paths.yaml_path);

	ClassicMdlSurface ogre_surf;
	if (!LoadClassicMdlFromPak (paths.pak0, "progs/ogre.mdl", ogre_surf))
	{
		QR_DismemberPresets_Shutdown ();
		return;
	}
	qr_rig_t                    *ogre_rig = LoadBakedQrigForClassicMdl (paths.rigs, "ogre", ogre_surf);
	const qr_dismember_preset_t *ogre_preset = QR_DismemberPresets_Find ("progs/ogre.mdl", 0ull);
	if (ogre_rig && ogre_preset)
	{
		QR_PhysicsCore_ClearDynamic ();
		SetupFlatFloorWorld (4096.0f);
		lift.origin_qu[0] = 0.0f;
		lift.origin_qu[1] = 0.0f;
		lift.origin_qu[2] = 96.0f;
		QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);

		ClassicMdlSpawnMesh mesh;
		BuildClassicMdlSpawnMesh (ogre_surf, ogre_rig, mesh);
		qr_ragdoll_spawn_desc_t wdesc {};
		wdesc.entnum = 908;
		wdesc.model_key = ogre_rig;
		wdesc.rig = ogre_rig;
		wdesc.total_mass_kg = 95.0f;
		wdesc.pose_dt = 0.05f;
		wdesc.entity_dt = 0.05f;
		BuildIdentityMat12AtZ (104.0f, wdesc.curr_entity_mat12);
		BuildIdentityMat12AtZ (104.0f, wdesc.prev_entity_mat12);
		wdesc.template_verts = mesh.tpl.data ();
		wdesc.num_template_verts = ogre_surf.num_verts;
		wdesc.impulse_scale = 0.25f;
		wdesc.surfaces = &mesh.surf_in;
		wdesc.num_surfaces = 1u;
		wdesc.preset = ogre_preset;
		wdesc.ref_positions_xyz = mesh.ref_xyz.data ();

		const int wspawned = QR_PhysicsCore_SpawnDetachedWeaponsOnly (&wdesc);
		Check (wspawned >= 1, "Detached ogre chainsaw weapon spawned on raised lift");
		StepBrushAndChunks (lift, 240, 1.0f / 60.0f, false);
		Check (QR_PhysicsCore_GetDynamicChunkCount () == 0u &&
		           QR_PhysicsCore_GetFrozenChunkCount () == static_cast<uint32_t> (wspawned),
		       "Detached ogre chainsaw freezes on top of lift");

		qr_chunk_render_t w_before {};
		if (QR_PhysicsCore_GetFrozenChunkRender (0u, &w_before) == 1)
			Check (w_before.is_weapon_prop == 1 && w_before.curr_pos_qu[2] >= 98.0f,
			       "Frozen ogre weapon starts resting on lift top");

		lift.origin_qu[0] = 900.0f;
		lift.origin_qu[2] = 8.0f;
		QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);
		Check (QR_PhysicsCore_GetDynamicChunkCount () == static_cast<uint32_t> (wspawned),
		       "Frozen ogre chainsaw thaws immediately when lift moves away");
		StepBrushAndChunks (lift, 240, 1.0f / 60.0f, false);
		qr_chunk_render_t w_after {};
		Check (QR_PhysicsCore_GetFrozenChunkCount () == static_cast<uint32_t> (wspawned) &&
		           QR_PhysicsCore_GetFrozenChunkRender (0u, &w_after) == 1 && w_after.curr_pos_qu[2] < 35.0f,
		       "Thawed ogre chainsaw falls onto lower z=0 floor");
	}
	QR_Rig_Free (ogre_rig);
	QR_DismemberPresets_Shutdown ();
}
#endif

void TestFrozenChunksWakeOnMovingLiftAndDoor (const HumanoidFixture &fx)
{
	std::vector<float>    plat_v;
	std::vector<uint32_t> plat_i;
	BuildTestBoxMesh (320.0f, 320.0f, 4.0f, plat_v, plat_i);
	qr_kinematic_sync_t lift = MakeTestKinematicBrush (9001ull, plat_v, plat_i, 0.0f, 96.0f);

	RunLiftDropSubtestA (fx, lift);
	RunRisingLiftSubtestB (fx, lift);
	RunDoorBumpSubtestC (fx);
	RunPvsCullSubtestD (fx, lift);
	RunSleepingRagdollWakeSubtestE (fx, lift);
	RunStackedChunksCascadeSubtestF (fx, lift);
#ifdef QR_SOURCE_DIR
	RunDetachedOgreWeaponLiftSubtestG (lift);
#endif
	QR_PhysicsCore_ClearDynamic ();
}

bool SpawnSettledHumanoidRagdoll (const HumanoidFixture &fx, int entnum)
{
	QR_PhysicsCore_ClearDynamic ();
	SetupFlatFloorWorld ();
	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = entnum;
	desc.model_key = &fx;
	desc.rig = fx.rig;
	desc.total_mass_kg = 70.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	BuildIdentityMat12AtZ (4.0f, desc.curr_entity_mat12);
	BuildIdentityMat12AtZ (4.0f, desc.prev_entity_mat12);
	desc.template_verts = fx.tpl_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fx.tpl_verts.size ());
	desc.impulse_scale = 1.0f;
	desc.surfaces = &fx.surf_slice;
	desc.num_surfaces = 1u;
	desc.tier_hint = 1;
	if (QR_PhysicsCore_SpawnRagdoll (&desc) != 1)
		return false;
	for (int f = 0; f < 30; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	return true;
}

struct TestHitRaySpec
{
	float    s[3];
	float    e[3];
	float    rad;
	float    dmg;
	int      wpn;
	uint32_t seed;
};

int CallTestHitRayEx (const TestHitRaySpec &spec, qr_physics_hit_ray_out_t &rout)
{
	const qr_physics_hit_ray_desc_t rdesc {
		{spec.s[0], spec.s[1], spec.s[2]},
		{spec.e[0], spec.e[1], spec.e[2]},
		spec.rad,
		spec.dmg,
		-1,
		spec.wpn,
		0,
		spec.seed,
		1,
	};
	return QR_PhysicsCore_ApplyHitRay (&rdesc, &rout);
}

void VerifyNailAndSngPostDeathCollision (const HumanoidFixture &fx)
{
	Check (SpawnSettledHumanoidRagdoll (fx, 810), "Spawned ragdoll 810 for sweep & nailgun accumulation test");
	qr_ragdoll_render_t rr {};
	Check (QR_PhysicsCore_GetRagdollRender (810, &fx, &rr) == 1 && rr.sever_gen == 0u,
	       "Fresh ragdoll reports sever_gen == 0");

	const TestHitRaySpec base_ray {
		{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2] + 96.0f},
		{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2] - 48.0f},
		2.0f,
		9.0f,
		QR_WEAPON_NAILGUN,
		101u,
	};
	int   sw_ent = 0;
	float sw_pos[3] {}, sw_nrm[3] {}, sw_frac = 0.0f;
	Check (QR_PhysicsCore_SweepRagdolls (base_ray.s, base_ray.e, 0.0f, -1, &sw_ent, sw_pos, sw_nrm, &sw_frac) == 1 &&
	           sw_ent == 810,
	       "SweepRagdolls radius=0 hits pelvis");
	Check (QR_PhysicsCore_SweepRagdolls (base_ray.s, base_ray.e, 4.5f, 810, &sw_ent, sw_pos, sw_nrm, &sw_frac) == 0,
	       "SweepRagdolls respects ignore_entnum");

	const float off_s[3] = {rr.pelvis_world_qu[0], rr.pelvis_world_qu[1] + 9.5f, rr.pelvis_world_qu[2] + 96.0f};
	const float off_e[3] = {rr.pelvis_world_qu[0], rr.pelvis_world_qu[1] + 9.5f, rr.pelvis_world_qu[2] - 48.0f};
	Check (QR_PhysicsCore_SweepRagdolls (off_s, off_e, 4.5f, -1, &sw_ent, sw_pos, sw_nrm, &sw_frac) == 1 &&
	           sw_ent == 810,
	       "SweepRagdolls radius=4.5 catches grazing trajectory past ragdoll capsule");

	int                      retired[4] {}, retired_cnt = 0, severed = 0, hit_ent = 0;
	float                    hit_pos[3] {};
	qr_physics_hit_ray_out_t rout {&hit_ent, retired, &retired_cnt, hit_pos, &severed, 4};
	TestHitRaySpec           n_spec = base_ray;
	Check (CallTestHitRayEx (n_spec, rout) == 1 && hit_ent == 810 && severed == 0 && retired_cnt == 0,
	       "Nailgun hit 1 (9 dmg) collides without severing");
	n_spec.seed = 102u;
	Check (CallTestHitRayEx (n_spec, rout) == 1 && hit_ent == 810 && severed == 0 && retired_cnt == 0,
	       "Nailgun hit 2 (18 dmg total) still nudges without severing");
	n_spec.seed = 103u;
	const int nail3 = CallTestHitRayEx (n_spec, rout);
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	qr_ragdoll_render_t rr_post {};
	QR_PhysicsCore_GetRagdollRender (810, &fx, &rr_post);
	Check (nail3 == 1 && severed == 1 && rr_post.sever_gen == 1u &&
	           QR_PhysicsCore_GetSeveredRagdollSurfaceCount (810, &fx) >= 1u,
	       "Nailgun hit 3 (27 dmg accumulated) severs limb and increments sever_gen");
}

void VerifyHeavyWeaponsPostDeathCollision (const HumanoidFixture &fx)
{
	int                      retired[4] {}, retired_cnt = 0, severed = 0, hit_ent = 0;
	float                    hit_pos[3] {};
	qr_physics_hit_ray_out_t rout {&hit_ent, retired, &retired_cnt, hit_pos, &severed, 4};
	qr_ragdoll_render_t      rr {};

	Check (SpawnSettledHumanoidRagdoll (fx, 811), "Spawned ragdoll 811 for Super Nailgun & Axe tests");
	QR_PhysicsCore_GetRagdollRender (811, &fx, &rr);
	TestHitRaySpec sng_spec {
		{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2] + 96.0f},
		{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2] - 48.0f},
		2.0f,
		18.0f,
		QR_WEAPON_SUPER_NAILGUN,
		201u,
	};
	Check (CallTestHitRayEx (sng_spec, rout) == 1 && severed == 0, "Super Nailgun hit 1 (18 dmg) sticks/nudges cleanly");
	sng_spec.seed = 202u;
	Check (CallTestHitRayEx (sng_spec, rout) == 1 && severed == 1,
	       "Super Nailgun hit 2 (36 dmg accumulated) severs limb");

	for (int f = 0; f < 10; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	QR_PhysicsCore_GetRagdollRender (811, &fx, &rr);
	const TestHitRaySpec axe_spec {
		{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2] + 96.0f},
		{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2] - 48.0f},
		4.0f,
		20.0f,
		QR_WEAPON_AXE,
		203u,
	};
	Check (CallTestHitRayEx (axe_spec, rout) == 1 && severed == 1,
	       "Axe hit (20 dmg) collides and severs limb on fallen ragdoll");

	Check (SpawnSettledHumanoidRagdoll (fx, 812), "Spawned ragdoll 812 for Rocket direct-hit test");
	QR_PhysicsCore_GetRagdollRender (812, &fx, &rr);
	const TestHitRaySpec rk_spec {
		{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2] + 96.0f},
		{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2] - 48.0f},
		4.5f,
		100.0f,
		QR_WEAPON_ROCKET,
		301u,
	};
	Check (CallTestHitRayEx (rk_spec, rout) == 1 && severed == 1,
	       "Rocket sweep collides and severs/retires fallen ragdoll");

	Check (SpawnSettledHumanoidRagdoll (fx, 813), "Spawned ragdoll 813 for Grenade & Lightning sweep tests");
	QR_PhysicsCore_GetRagdollRender (813, &fx, &rr);
	const TestHitRaySpec gr_spec {
		{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2] + 96.0f},
		{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2] - 48.0f},
		4.5f,
		100.0f,
		QR_WEAPON_GRENADE,
		401u,
	};
	Check (CallTestHitRayEx (gr_spec, rout) == 1 && severed == 1, "Grenade sweep collides and severs fallen ragdoll");

	for (int f = 0; f < 10; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	QR_PhysicsCore_UpdateRagdollsSkinning (64);
	if (QR_PhysicsCore_GetRagdollRender (813, &fx, &rr) == 1)
	{
		const TestHitRaySpec lg_spec {
			{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2] + 96.0f},
			{rr.pelvis_world_qu[0], rr.pelvis_world_qu[1], rr.pelvis_world_qu[2] - 48.0f},
			5.0f,
			30.0f,
			QR_WEAPON_LIGHTNING,
			501u,
		};
		Check (CallTestHitRayEx (lg_spec, rout) == 1 && severed == 1,
		       "Lightning sweep collides and severs remaining limbs cleanly");
	}
}

void TestAllWeaponsPostDeathRagdollCollisionAndSever (const HumanoidFixture &fx)
{
	VerifyNailAndSngPostDeathCollision (fx);
	VerifyHeavyWeaponsPostDeathCollision (fx);
	QR_PhysicsCore_ClearDynamic ();
}

} // namespace

int main ()
{
	qr_physics_config_t cfg;
	QR_PhysicsHost_FillCoreConfig (&cfg);
	QR_PhysicsCore_InitEx (&cfg);
	HumanoidFixture fx {};
	BuildHumanoidFixture (fx);
	Check (fx.rig != nullptr, "Synthetic multi-limb humanoid rig built");

	if (fx.rig)
	{
		TestPlaneCutAndEarClipping (fx);
		TestSmallMediumFullDismemberment (fx);
		TestClearRagdollsOnlyPreservesChunks (fx);
		TestFrozenChunksPermanentAndBlastImmune (fx);
		TestLargeMonsterClosestLimbSever (fx);
		TestPostDeathExplosionNoDismember (fx);
		TestPostDeathProgressiveDismemberAndRayHits (fx);
		Check (fx.rig->is_native_md5 == 1u, "Synthetic MD5 rig flagged is_native_md5");
		TestZonalSmallMediumDismemberment (fx);
		TestShamblerRuleAndTinySliverGuard (fx);
		TestUnconfiguredMdlVsMd5ChunkPolicy (fx);
		TestAllWeaponsPostDeathRagdollCollisionAndSever (fx);
	}
	TestDismemberPresetYamlRoundTrip ();
	TestBoundedPlaneAndRefFrameInvariance ();
	TestConnectedTwoLegsSingleLegBoundedCut ();
	TestRootBodyHangingArmCutKeepsLargerTorsoRuntime ();
	TestMdlGridDisconnectedIslandsAndTrimmedMeatCaps ();
	TestOpenCollarAndCurvedNeckSeamCaps ();
	TestDetachedWeaponAndMuzzleFlashExtraction ();
	TestClassicLowPolyKnightDismemberment ();
	TestBossExclusionsAndBakedQrigCutPlanes ();
	TestAllTwelveClassicId1MdlDismemberment ();
	TestAddonMonsterRulesAndMdlDismemberment ();
	TestTorsoFullDismemberAndUserPresets ();
	TestClassicMdlWeaponDropRuntime ();
	TestLargeMonsterClosestLimbSeverAllFour ();
	TestClassicMdlJointAntiBallooning ();
	TestGibGateAndDamageSeverPolicy (fx);
	TestClassicPresetPostDeathStaticFreeze ();
	if (fx.rig)
	{
		TestChunkGroundImpactEvents (fx);
		TestFrozenChunksWakeOnMovingLiftAndDoor (fx);
	}
	TestQcvmGuardTransitions ();
	if (fx.rig)
	{
		QR_Rig_Free (fx.rig);
		fx.rig = nullptr;
	}
	QR_PhysicsCore_Shutdown ();

	if (g_failures > 0)
	{
		std::cerr << g_failures << " check(s) failed\n";
		return 1;
	}
	std::cout << "dismemberment_tests PASSED\n";
	return 0;
}
