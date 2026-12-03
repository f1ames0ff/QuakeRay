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

#include "qr_mesh_cut.h"
#include "qr_monster_rules.h"
#include "qr_physics.h"
#include "qr_rig.h"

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

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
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

void SetupFlatFloorWorld ()
{
	const float verts[4 * 3] = {
		-1024.0f, -1024.0f, 0.0f, 1024.0f, -1024.0f, 0.0f,
		 1024.0f,  1024.0f, 0.0f,-1024.0f,  1024.0f, 0.0f,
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

void TestSmallMediumFullDismemberment (const HumanoidFixture &fx)
{
	SetupFlatFloorWorld ();
	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 10;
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
	desc.impulse = {1, 1, {0.0f, 0.0f, 24.0f}, {0.0f, 0.0f, 1.0f}, 110.0f};
	desc.surfaces = &fx.surf_slice;
	desc.num_surfaces = 1u;
	desc.meat_uv_box[0] = 0.18f;
	desc.meat_uv_box[1] = 0.22f;
	desc.meat_uv_box[2] = 0.42f;
	desc.meat_uv_box[3] = 0.78f;

	const int spawned = QR_PhysicsCore_SpawnDismemberedChunks (&desc);
	Check (spawned >= 4, "Small/Medium dismemberment spawns >= 4 3D chunks");

	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, QR_MAX_ACTIVE_CHUNKS);
	}

	qr_physics_stats_t stats {};
	QR_PhysicsCore_GetStats (&stats);
	Check (stats.active_chunks >= 4u, "3D chunks active after simulation");
	Check (stats.sleeping_chunks >= 1u, "3D chunks settle to sleep on floor");

	for (uint32_t s = 0u; s < QR_MAX_ACTIVE_CHUNKS; s++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetChunkRender (s, &cr))
		{
			Check (std::isfinite (cr.curr_pos_qu[2]) && cr.curr_pos_qu[2] > -20.0f,
			       "Settled chunk stayed above floor");
		}
	}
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

	Check (QR_PhysicsCore_SpawnRagdoll (&desc) == 1, "Spawned ragdoll for blast-immunity test");
	for (int f = 0; f < 30; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	int       retired[8] {};
	const float blast_pos[3] = {10.0f, 0.0f, 8.0f};
	const int r_no = QR_PhysicsCore_ApplyExplosion (blast_pos, 200.0f, 120.0f, 0, retired, 8);
	qr_physics_stats_t st {};
	QR_PhysicsCore_GetStats (&st);
	Check (r_no == 0 && st.active_ragdolls == 1u && st.active_chunks == 0u,
	       "Explosion with allow_dismember=0 does not dismember fallen ragdoll");

	const int r_yes = QR_PhysicsCore_ApplyExplosion (blast_pos, 200.0f, 120.0f, 1, retired, 8);
	QR_PhysicsCore_GetStats (&st);
	Check (r_yes == 1 && st.active_ragdolls == 0u && st.active_chunks >= 4u,
	       "Explosion with allow_dismember=1 still supports core dismemberment");
	QR_PhysicsCore_ClearDynamic ();
}

} // namespace

int main ()
{
	QR_PhysicsCore_Init ();
	HumanoidFixture fx {};
	BuildHumanoidFixture (fx);
	Check (fx.rig != nullptr, "Synthetic multi-limb humanoid rig built");

	if (fx.rig)
	{
		TestPlaneCutAndEarClipping (fx);
		TestSmallMediumFullDismemberment (fx);
		TestLargeMonsterClosestLimbSever (fx);
		TestPostDeathExplosionNoDismember (fx);
		QR_Rig_Free (fx.rig);
	}
	TestOpenCollarAndCurvedNeckSeamCaps ();
	TestDetachedWeaponAndMuzzleFlashExtraction ();
	TestBossExclusionsAndBakedQrigCutPlanes ();
	TestQcvmGuardTransitions ();
	QR_PhysicsCore_Shutdown ();

	if (g_failures > 0)
	{
		std::cerr << g_failures << " check(s) failed\n";
		return 1;
	}
	std::cout << "dismemberment_tests PASSED\n";
	return 0;
}
