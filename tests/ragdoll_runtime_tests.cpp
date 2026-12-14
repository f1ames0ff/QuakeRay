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

#include "qr_monster_rules.h"
#include "qr_physics.h"
#include <qray/rig.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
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

struct TestMonsterFixture
{
	qr_rig_t             *rig = nullptr;
	std::vector<QrVertex> template_verts;
	std::vector<uint32_t> indices;
};

struct MeshBuildInput
{
	std::vector<qr_md5_vert_in_t>   verts;
	std::vector<qr_md5_weight_in_t> weights;
	std::vector<uint32_t>           indices;
};

struct PartCubeSpec
{
	float    cx, cy, cz, r;
	uint32_t joint;
};

void AppendPartVerts (const PartCubeSpec &spec, MeshBuildInput &mesh)
{
	const float cx = spec.cx, cy = spec.cy, cz = spec.cz, r = spec.r;
	const float p[8][3] = {
		{cx - r, cy - r, cz - r}, {cx + r, cy - r, cz - r},
		{cx + r, cy + r, cz - r}, {cx - r, cy + r, cz - r},
		{cx - r, cy - r, cz + r}, {cx + r, cy - r, cz + r},
		{cx + r, cy + r, cz + r}, {cx - r, cy + r, cz + r},
	};
	const uint32_t base = static_cast<uint32_t> (mesh.verts.size ());
	for (const auto &pt : p)
	{
		qr_md5_vert_in_t v {};
		v.first_weight = static_cast<uint32_t> (mesh.weights.size ());
		v.num_weights = 1u;
		v.bind_pos[0] = pt[0];
		v.bind_pos[1] = pt[1];
		v.bind_pos[2] = pt[2];
		mesh.verts.push_back (v);
		mesh.weights.push_back ({spec.joint, 1.0f});
	}
	const uint32_t f[12][3] = {
		{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7},
		{0, 1, 5}, {0, 5, 4}, {3, 7, 6}, {3, 6, 2},
		{0, 4, 7}, {0, 7, 3}, {1, 2, 6}, {1, 6, 5},
	};
	for (const auto &tri : f)
	{
		mesh.indices.push_back (base + tri[0]);
		mesh.indices.push_back (base + tri[1]);
		mesh.indices.push_back (base + tri[2]);
	}
}

TestMonsterFixture BuildTestMonster ()
{
	const float q_id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	const float jpos[5][3] = {
		{0, 0, 20},  // 0: pelvis
		{0, 0, 36},  // 1: spine
		{0, 12, 38}, // 2: arm_l
		{0, -12, 38},// 3: arm_r
		{0, 0, 6},   // 4: leg
	};
	const char *names[5] = {"pelvis", "spine", "arm_l", "arm_r", "leg"};
	const int   pars[5] = {-1, 0, 1, 1, 0};

	float             bind_mats[5 * 12] {};
	qr_md5_joint_in_t joints[5] {};
	for (int j = 0; j < 5; j++)
	{
		QR_Rig_Mat34FromPosQuat (jpos[j], q_id, bind_mats + j * 12);
		joints[j] = {names[j], pars[j], bind_mats + j * 12};
	}

	MeshBuildInput mesh;
	AppendPartVerts ({0, 0, 20, 4, 0u}, mesh);
	AppendPartVerts ({0, 0, 36, 4, 1u}, mesh);
	AppendPartVerts ({0, 12, 38, 3, 2u}, mesh);
	AppendPartVerts ({0, -12, 38, 3, 3u}, mesh);
	AppendPartVerts ({0, 0, 8, 4, 4u}, mesh);

	float pose_mats[2 * 5 * 12] {};
	std::memcpy (pose_mats, bind_mats, sizeof (bind_mats));
	const float q_arm[4] = {0.0f, 0.0f, 0.382683f, 0.923880f}; // +45 deg Z rotation
	for (int j = 0; j < 5; j++)
		QR_Rig_Mat34FromPosQuat (jpos[j], (j == 2 || j == 3) ? q_arm : q_id, pose_mats + 5 * 12 + j * 12);

	const char *pnames[2] = {"stand1", "death1"};
	qr_md5_surf_in_t surf = {0u, static_cast<uint32_t> (mesh.verts.size ()), static_cast<uint32_t> (mesh.indices.size ()),
	                         mesh.indices.data (), mesh.verts.data (), static_cast<uint32_t> (mesh.weights.size ()),
	                         mesh.weights.data ()};
	qr_md5_build_desc_t desc = {5u, joints, 1u, &surf, static_cast<uint32_t> (mesh.verts.size ()), 2u, pose_mats, pnames};

	TestMonsterFixture fix;
	fix.rig = QR_Rig_BuildFromMD5 (&desc);
	fix.template_verts.resize (mesh.verts.size ());
	for (size_t i = 0; i < mesh.verts.size (); i++)
	{
		fix.template_verts[i].position[0] = mesh.verts[i].bind_pos[0];
		fix.template_verts[i].position[1] = mesh.verts[i].bind_pos[1];
		fix.template_verts[i].position[2] = mesh.verts[i].bind_pos[2];
		fix.template_verts[i].normal[2] = 1.0f;
		fix.template_verts[i].packedColor = 0xffffffffu;
	}
	fix.indices = std::move (mesh.indices);
	return fix;
}

void BuildFloor ()
{
	const float verts[] = {
		-1024.0f, -1024.0f, 0.0f, 1024.0f, -1024.0f, 0.0f,
		1024.0f,  1024.0f,  0.0f, -1024.0f, 1024.0f, 0.0f,
	};
	const uint32_t       indices[] = {0u, 1u, 2u, 0u, 2u, 3u};
	const qr_mesh_desc_t mesh = {verts, 4u, indices, 6u};
	QR_PhysicsCore_SetWorldMesh (&mesh);
}

void TransformWorld (const QrTransform &t, const float p[3], float out[3])
{
	for (int r = 0; r < 3; r++)
		out[r] = t.matrix[r][0] * p[0] + t.matrix[r][1] * p[1] + t.matrix[r][2] * p[2] + t.matrix[r][3];
}

void TestZeroPopContinuityAndSleep (TestMonsterFixture &fix)
{
	const float ent_pos[3] = {32.0f, -16.0f, 32.0f};
	const float ent_q[4] = {0.0f, 0.0f, 0.707107f, 0.707107f}; // 90 deg yaw
	float       ent_mat[12] {};
	QR_Rig_Mat34FromPosQuat (ent_pos, ent_q, ent_mat);

	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 10;
	desc.model_key = fix.rig;
	desc.rig = fix.rig;
	desc.total_mass_kg = 75.0f;
	desc.pose1 = 0;
	desc.pose2 = 1;
	desc.blend = 0.5f;
	desc.prev_pose1 = 0;
	desc.prev_pose2 = 1;
	desc.prev_blend = 0.5f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	std::memcpy (desc.curr_entity_mat12, ent_mat, sizeof (ent_mat));
	std::memcpy (desc.prev_entity_mat12, ent_mat, sizeof (ent_mat));
	desc.template_verts = fix.template_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fix.template_verts.size ());
	desc.impulse_scale = 1.0f;

	Check (QR_PhysicsCore_SpawnRagdoll (&desc) != 0, "SpawnRagdoll succeeds");

	qr_ragdoll_render_t r0 {};
	Check (QR_PhysicsCore_GetRagdollRender (10, fix.rig, &r0) != 0, "GetRagdollRender active at t=0");

	// Verify analytical interpolated LBS matches spawned render vertices at t=0
	float max_err = 0.0f;
	for (uint32_t v = 0u; v < r0.num_vertices; v++)
	{
		const uint8_t b = fix.rig->vert_skins[v].bone_idx[0];
		const auto   &pb1 = fix.rig->anim_poses[0u * fix.rig->num_bones + b];
		const auto   &pb2 = fix.rig->anim_poses[1u * fix.rig->num_bones + b];

		float mpos[3] = {
			pb1.pos[0] + 0.5f * (pb2.pos[0] - pb1.pos[0]),
			pb1.pos[1] + 0.5f * (pb2.pos[1] - pb1.pos[1]),
			pb1.pos[2] + 0.5f * (pb2.pos[2] - pb1.pos[2]),
		};
		float mq[4] = {
			pb1.quat[0] + 0.5f * (pb2.quat[0] - pb1.quat[0]),
			pb1.quat[1] + 0.5f * (pb2.quat[1] - pb1.quat[1]),
			pb1.quat[2] + 0.5f * (pb2.quat[2] - pb1.quat[2]),
			pb1.quat[3] + 0.5f * (pb2.quat[3] - pb1.quat[3]),
		};
		const float qn = std::sqrt (mq[0] * mq[0] + mq[1] * mq[1] + mq[2] * mq[2] + mq[3] * mq[3]);
		for (int k = 0; k < 4; k++)
			mq[k] /= qn;

		float pose_m[12] {}, world_b[12] {}, skin[12] {};
		QR_Rig_Mat34FromPosQuat (mpos, mq, pose_m);
		QR_Rig_Mat34Mul (ent_mat, pose_m, world_b);
		QR_Rig_Mat34Mul (world_b, fix.rig->bones[b].inv_bind_mat, skin);

		const float *bp = fix.rig->vert_skins[v].bind_pos;
		const float  exp_w[3] = {
			skin[0] * bp[0] + skin[1] * bp[1] + skin[2] * bp[2] + skin[3],
			skin[4] * bp[0] + skin[5] * bp[1] + skin[6] * bp[2] + skin[7],
			skin[8] * bp[0] + skin[9] * bp[1] + skin[10] * bp[2] + skin[11],
		};
		float got_w[3] {};
		TransformWorld (r0.transform, r0.vertices[v].position, got_w);
		const float err = std::sqrt ((got_w[0] - exp_w[0]) * (got_w[0] - exp_w[0]) +
		                             (got_w[1] - exp_w[1]) * (got_w[1] - exp_w[1]) +
		                             (got_w[2] - exp_w[2]) * (got_w[2] - exp_w[2]));
		if (err > max_err)
			max_err = err;
	}
	Check (max_err < 1e-2f, "Ragdoll t=0 pose continuity matches animated frame within < 0.01 QU");

	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateRagdollsSkinning (32);
	}

	qr_ragdoll_render_t r_sleep {};
	QR_PhysicsCore_GetRagdollRender (10, fix.rig, &r_sleep);
	Check (r_sleep.sleeping == 1, "Fallen ragdoll goes to sleep");
	const uint64_t evals_at_sleep = r_sleep.skin_eval_count;

	for (int f = 0; f < 60; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateRagdollsSkinning (32);
	}
	QR_PhysicsCore_GetRagdollRender (10, fix.rig, &r_sleep);
	Check (r_sleep.skin_eval_count == evals_at_sleep, "Sleeping ragdoll skips CPU skinning work completely");

	// Wake ragdoll via blast box and check re-activation
	const float mins[3] = {r_sleep.pelvis_world_qu[0] - 40.0f, r_sleep.pelvis_world_qu[1] - 40.0f, -20.0f};
	const float maxs[3] = {r_sleep.pelvis_world_qu[0] + 40.0f, r_sleep.pelvis_world_qu[1] + 40.0f, 80.0f};
	QR_PhysicsCore_WakeRagdollsInBox (mins, maxs);
	QR_PhysicsCore_Step (1.0f / 60.0f);
	QR_PhysicsCore_UpdateRagdollsSkinning (32);
	QR_PhysicsCore_GetRagdollRender (10, fix.rig, &r_sleep);
	Check (r_sleep.skin_eval_count > evals_at_sleep, "Woken ragdoll resumes CPU skinning");

	QR_PhysicsCore_RetireRagdoll (10);
}

void TestDirectionalImpulse (TestMonsterFixture &fix)
{
	const float ent_pos[3] = {120.0f, 0.0f, 24.0f};
	const float ent_q[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	float       ent_mat[12] {};
	QR_Rig_Mat34FromPosQuat (ent_pos, ent_q, ent_mat);

	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 11;
	desc.model_key = fix.rig;
	desc.rig = fix.rig;
	desc.total_mass_kg = 75.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	std::memcpy (desc.curr_entity_mat12, ent_mat, sizeof (ent_mat));
	std::memcpy (desc.prev_entity_mat12, ent_mat, sizeof (ent_mat));
	desc.template_verts = fix.template_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fix.template_verts.size ());
	desc.impulse_scale = 2.0f;
	desc.impulse.has_impulse = 1;
	desc.impulse.hit_pos_qu[0] = 120.0f;
	desc.impulse.hit_pos_qu[1] = -12.0f; // right arm world pos
	desc.impulse.hit_pos_qu[2] = 62.0f;
	desc.impulse.hit_dir[0] = 1.0f;
	desc.impulse.damage = 60.0f;

	QR_PhysicsCore_SpawnRagdoll (&desc);
	float ar_init[3] {}, al_init[3] {};
	QR_PhysicsCore_GetRagdollPartWorldPos (11, 2u, al_init);
	QR_PhysicsCore_GetRagdollPartWorldPos (11, 3u, ar_init);

	for (int f = 0; f < 8; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	float ar_after[3] {}, al_after[3] {};
	QR_PhysicsCore_GetRagdollPartWorldPos (11, 2u, al_after);
	QR_PhysicsCore_GetRagdollPartWorldPos (11, 3u, ar_after);
	Check ((ar_after[0] - ar_init[0]) > (al_after[0] - al_init[0]) + 1.0f,
	       "Point hit on arm_r accelerates arm_r more strongly than arm_l");

	QR_PhysicsCore_RetireRagdoll (11);
}

void TestShotgunKnockbackBounded (TestMonsterFixture &fix)
{
	auto run_pellet_shot = [&] (float damage) -> float {
		const float ent_pos[3] = {-120.0f, 0.0f, 24.0f};
		const float ent_q[4] = {0.0f, 0.0f, 0.0f, 1.0f};
		float       ent_mat[12] {};
		QR_Rig_Mat34FromPosQuat (ent_pos, ent_q, ent_mat);

		qr_ragdoll_spawn_desc_t desc {};
		desc.entnum = 12;
		desc.model_key = fix.rig;
		desc.rig = fix.rig;
		desc.total_mass_kg = 75.0f;
		desc.pose_dt = 0.05f;
		desc.entity_dt = 0.05f;
		std::memcpy (desc.curr_entity_mat12, ent_mat, sizeof (ent_mat));
		std::memcpy (desc.prev_entity_mat12, ent_mat, sizeof (ent_mat));
		desc.template_verts = fix.template_verts.data ();
		desc.num_template_verts = static_cast<uint32_t> (fix.template_verts.size ());
		desc.impulse_scale = 1.0f;
		desc.impulse.has_impulse = 1;
		desc.impulse.is_direct_hit = 1;
		desc.impulse.hit_pos_qu[0] = -120.0f;
		desc.impulse.hit_pos_qu[1] = -12.0f;
		desc.impulse.hit_pos_qu[2] = 62.0f;
		desc.impulse.hit_dir[0] = 1.0f;
		desc.impulse.damage = damage;

		QR_PhysicsCore_SpawnRagdoll (&desc);
		float pelv_init[3] {};
		QR_PhysicsCore_GetRagdollPartWorldPos (12, 0u, pelv_init);

		for (int f = 0; f < 90; f++)
			QR_PhysicsCore_Step (1.0f / 60.0f);

		float pelv_end[3] {};
		QR_PhysicsCore_GetRagdollPartWorldPos (12, 0u, pelv_end);
		QR_PhysicsCore_RetireRagdoll (12);
		return pelv_end[0] - pelv_init[0];
	};

	const float dx_4 = run_pellet_shot (4.0f);
	const float dx_24 = run_pellet_shot (24.0f);
	const float dx_56 = run_pellet_shot (56.0f);
	Check (dx_56 > 55.0f && dx_56 < 320.0f,
	       "Full double-barrel shotgun blast knocks 75kg ragdoll backward strongly but stays bounded");
	Check (dx_56 > dx_24 + 25.0f, "14-pellet shotgun kill produces >25 QU more knockback than 6-pellet hit");
	Check (dx_24 > dx_4 + 10.0f, "6-pellet shotgun kill produces >10 QU more knockback than 1-pellet hit");
}

void OptionalRealPakSmokeTest ()
{
	const char *pak_path = std::getenv ("QR_REMASTER_PAK");
	if (!pak_path || !pak_path[0])
		return;

	std::ifstream f (pak_path, std::ios::binary);
	if (!f.good ())
		return;

	std::cout << "QR_REMASTER_PAK present (" << pak_path << "); verifying boss exclusion rules\n";
	QR_MonsterRules_InitDefaults ();
	Check (QR_Monster_IsExcludedBoss ("progs/boss.mdl", "monster_boss", 0) == 1, "Remaster Chthon excluded");
	Check (QR_Monster_IsExcludedBoss ("progs/oldone.mdl", "monster_oldone", 0) == 1, "Remaster Shub excluded");
	QR_MonsterRules_Shutdown ();
}

void BuildBoxMesh (float hx, float hy, float hz, std::vector<float> &verts, std::vector<uint32_t> &indices)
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
		{0, 2, 1}, {0, 3, 2}, // -Z
		{4, 5, 6}, {4, 6, 7}, // +Z
		{0, 1, 5}, {0, 5, 4}, // -Y
		{3, 7, 6}, {3, 6, 2}, // +Y
		{0, 4, 7}, {0, 7, 3}, // -X
		{1, 2, 6}, {1, 6, 5}, // +X
	};
	for (const auto &f : faces)
	{
		indices.push_back (f[0]);
		indices.push_back (f[1]);
		indices.push_back (f[2]);
	}
}

void BuildFloorWithDoorWall ()
{
	const float verts[] = {
		// Floor at z = 0
		-1024.0f, -1024.0f, 0.0f,  1024.0f, -1024.0f, 0.0f,
		 1024.0f,  1024.0f, 0.0f, -1024.0f,  1024.0f, 0.0f,
		// Static opposing wall facing +X at x = 0
		0.0f, -256.0f,   0.0f, 0.0f,  256.0f,   0.0f,
		0.0f,  256.0f, 128.0f, 0.0f, -256.0f, 128.0f,
	};
	const uint32_t indices[] = {
		0u, 1u, 2u, 0u, 2u, 3u,
		4u, 5u, 6u, 4u, 6u, 7u,
	};
	const qr_mesh_desc_t mesh = {verts, 8u, indices, 12u};
	QR_PhysicsCore_SetWorldMesh (&mesh);
}

void FillRagdollSpawn (TestMonsterFixture &fix, int entnum, const float pos_qu[3], qr_ragdoll_spawn_desc_t &desc)
{
	const float q_id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	float       ent_mat[12] {};
	QR_Rig_Mat34FromPosQuat (pos_qu, q_id, ent_mat);

	desc = qr_ragdoll_spawn_desc_t {};
	desc.entnum = entnum;
	desc.model_key = fix.rig;
	desc.rig = fix.rig;
	desc.total_mass_kg = 75.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	std::memcpy (desc.curr_entity_mat12, ent_mat, sizeof (ent_mat));
	std::memcpy (desc.prev_entity_mat12, ent_mat, sizeof (ent_mat));
	desc.template_verts = fix.template_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fix.template_verts.size ());
	desc.impulse_scale = 1.0f;
}

void TestLiftRideNoFalseCrushAndDoorCrushGibs (TestMonsterFixture &fix)
{
	BuildFloorWithDoorWall ();

	// Subtest A: ragdoll riding an upward moving lift in open space must NOT false-gib
	std::vector<float>    plat_v;
	std::vector<uint32_t> plat_i;
	BuildBoxMesh (80.0f, 80.0f, 4.0f, plat_v, plat_i);

	qr_kinematic_sync_t lift = {};
	lift.brush_key = 501ull;
	lift.mesh = {plat_v.data (), static_cast<uint32_t> (plat_v.size () / 3u),
	             plat_i.data (), static_cast<uint32_t> (plat_i.size ())};
	lift.origin_qu[0] = 256.0f;
	lift.origin_qu[1] = 0.0f;
	lift.origin_qu[2] = 12.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);

	const float             lift_spawn_pos[3] = {256.0f, 0.0f, 20.0f};
	qr_ragdoll_spawn_desc_t lift_desc {};
	FillRagdollSpawn (fix, 20, lift_spawn_pos, lift_desc);
	Check (QR_PhysicsCore_SpawnRagdoll (&lift_desc) != 0, "Lift ragdoll spawns");

	for (int f = 0; f < 90; f++)
	{
		QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);
		QR_PhysicsCore_Step (1.0f / 60.0f);
	}
	for (int f = 0; f < 45; f++)
	{
		lift.origin_qu[2] += 0.8f;
		QR_PhysicsCore_SyncKinematicBrushes (&lift, 1u, 1.0f / 60.0f);
		QR_PhysicsCore_Step (1.0f / 60.0f);
	}

	qr_ragdoll_crush_t crush {};
	Check (QR_PhysicsCore_PopCrushedRagdoll (&crush) == 0, "Riding flat moving lift does NOT false-trigger crush gib");
	Check (QR_PhysicsCore_GetRagdollRender (20, fix.rig, nullptr) != 0, "Ragdoll remains intact on moving lift");
	QR_PhysicsCore_RetireRagdoll (20);

	// Subtest B: ragdoll pinned between closing kinematic door and static x=0 wall MUST crush & retire
	std::vector<float>    door_v;
	std::vector<uint32_t> door_i;
	BuildBoxMesh (8.0f, 64.0f, 48.0f, door_v, door_i);

	qr_kinematic_sync_t door = {};
	door.brush_key = 502ull;
	door.mesh = {door_v.data (), static_cast<uint32_t> (door_v.size () / 3u),
	             door_i.data (), static_cast<uint32_t> (door_i.size ())};
	door.origin_qu[0] = 32.0f;
	door.origin_qu[1] = 0.0f;
	door.origin_qu[2] = 48.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&door, 1u, 1.0f / 60.0f);

	const float             door_spawn_pos[3] = {12.0f, 0.0f, 12.0f};
	qr_ragdoll_spawn_desc_t door_desc {};
	FillRagdollSpawn (fix, 21, door_spawn_pos, door_desc);
	Check (QR_PhysicsCore_SpawnRagdoll (&door_desc) != 0, "Door-pinch ragdoll spawns");

	bool got_crush = false;
	for (int f = 0; f < 50 && !got_crush; f++)
	{
		door.origin_qu[0] -= 0.9f;
		QR_PhysicsCore_SyncKinematicBrushes (&door, 1u, 1.0f / 60.0f);
		QR_PhysicsCore_Step (1.0f / 60.0f);
		if (QR_PhysicsCore_PopCrushedRagdoll (&crush) != 0)
			got_crush = true;
	}

	Check (got_crush, "Closing door pinching ragdoll against opposing wall triggers crush-to-gibs");
	Check (crush.entnum == 21, "Crush report identifies pinned ragdoll entnum");
	Check (crush.chunks_spawned == 0, "Door crush reports 0 custom chunks when no preset/surfaces attached");
	Check (std::abs (crush.pos_qu[0]) < 48.0f, "Crush world position is at the door pinch");
	Check (QR_PhysicsCore_GetRagdollRender (21, fix.rig, nullptr) == 0,
	       "Crushed ragdoll is immediately retired from physics/render");

	QR_PhysicsCore_SyncKinematicBrushes (nullptr, 0u, 1.0f / 60.0f);
	BuildFloor ();
}

void TestDeathPoseVelocityAndPelletSpinImpulse (TestMonsterFixture &fix)
{
	if (!fix.rig || fix.rig->num_poses < 2u)
		return;

	// Build a static wall at x=240 behind the ragdoll to verify wall slam NEVER false-triggers crush vanish.
	std::vector<float>    wall_v;
	std::vector<uint32_t> wall_i;
	BuildBoxMesh (260.0f, 260.0f, 6.0f, wall_v, wall_i);
	for (size_t k = 0; k < wall_v.size (); k += 3u)
		wall_v[k + 2] -= 6.0f;
	const size_t base_nv = wall_v.size () / 3u;
	wall_v.insert (wall_v.end (), {
	                                  236.0f, -120.0f, 0.0f,  236.0f, 120.0f, 0.0f,
	                                  236.0f, 120.0f,  96.0f, 236.0f, -120.0f, 96.0f,
	                              });
	const uint32_t b = static_cast<uint32_t> (base_nv);
	wall_i.insert (wall_i.end (), {b + 0u, b + 1u, b + 2u, b + 0u, b + 2u, b + 3u});
	qr_mesh_desc_t wall_mesh {wall_v.data (), static_cast<uint32_t> (wall_v.size () / 3u), wall_i.data (),
	                          static_cast<uint32_t> (wall_i.size ())};
	QR_PhysicsCore_SetWorldMesh (&wall_mesh);

	const float ent_pos[3] = {200.0f, 0.0f, 32.0f};
	const float ent_q[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	float       ent_mat[12] {};
	QR_Rig_Mat34FromPosQuat (ent_pos, ent_q, ent_mat);

	qr_ragdoll_spawn_desc_t desc {};
	desc.entnum = 22;
	desc.model_key = fix.rig;
	desc.rig = fix.rig;
	desc.total_mass_kg = 75.0f;
	desc.prev_pose1 = 0;
	desc.prev_pose2 = 0;
	desc.prev_blend = 0.0f;
	desc.pose1 = 0;
	desc.pose2 = 0;
	desc.blend = 0.0f;
	desc.pose_dt = 0.05f;
	desc.entity_dt = 0.05f;
	std::memcpy (desc.curr_entity_mat12, ent_mat, sizeof (ent_mat));
	std::memcpy (desc.prev_entity_mat12, ent_mat, sizeof (ent_mat));
	desc.template_verts = fix.template_verts.data ();
	desc.num_template_verts = static_cast<uint32_t> (fix.template_verts.size ());
	desc.impulse_scale = 1.0f;
	desc.impulse.has_impulse = 1;
	desc.impulse.is_direct_hit = 1;
	desc.impulse.is_explosion = 1;
	desc.impulse.hit_pos_qu[0] = 200.0f;
	desc.impulse.hit_pos_qu[1] = -14.0f;
	desc.impulse.hit_pos_qu[2] = 68.0f;
	desc.impulse.hit_dir[0] = 1.0f;
	desc.impulse.hit_dir[2] = 0.05f;
	desc.impulse.damage = 110.0f;

	Check (QR_PhysicsCore_SpawnRagdoll (&desc) != 0,
	       "Instant live-pose SpawnRagdoll succeeds with direct shot trajectory + off-center spin");

	float init_torso[3] {}, init_arm_l[3] {}, init_arm_r[3] {};
	QR_PhysicsCore_GetRagdollPartWorldPos (22, 1u, init_torso);
	QR_PhysicsCore_GetRagdollPartWorldPos (22, 2u, init_arm_l);
	QR_PhysicsCore_GetRagdollPartWorldPos (22, 3u, init_arm_r);

	for (int f = 0; f < 10; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	float after_torso[3] {}, after_arm_l[3] {}, after_arm_r[3] {};
	QR_PhysicsCore_GetRagdollPartWorldPos (22, 1u, after_torso);
	QR_PhysicsCore_GetRagdollPartWorldPos (22, 2u, after_arm_l);
	QR_PhysicsCore_GetRagdollPartWorldPos (22, 3u, after_arm_r);

	Check (std::isfinite (after_torso[0]) && std::isfinite (after_torso[1]) && std::isfinite (after_torso[2]),
	       "Direct shot + lever spin keeps torso transform finite");
	Check ((after_torso[0] - init_torso[0]) > 0.5f &&
	           (after_arm_r[0] - init_arm_r[0]) > (after_arm_l[0] - init_arm_l[0]),
	       "Off-center direct hit pushes along shot vector and spins impacted shoulder faster");

	for (int f = 0; f < 30; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	qr_ragdoll_crush_t crush {};
	Check (QR_PhysicsCore_PopCrushedRagdoll (&crush) == 0 && QR_PhysicsCore_GetRagdollRender (22, fix.rig, nullptr) != 0,
	       "Strong shot slamming ragdoll into static wall/floor does NOT falsely crush or vanish");

	QR_PhysicsCore_RetireRagdoll (22);
	BuildFloor ();
}

void TestShotgunImpulseReduced25Percent (const TestMonsterFixture &fix)
{
	auto measure_dx = [&fix](int entnum, int weapon_class) {
		const float ent_pos[3] = {200.0f, 0.0f, 32.0f};
		const float ent_q[4] = {0.0f, 0.0f, 0.0f, 1.0f};
		float       ent_mat[12] {};
		QR_Rig_Mat34FromPosQuat (ent_pos, ent_q, ent_mat);

		qr_ragdoll_spawn_desc_t desc {};
		desc.entnum = entnum;
		desc.model_key = fix.rig;
		desc.rig = fix.rig;
		desc.total_mass_kg = 75.0f;
		desc.pose_dt = 0.05f;
		desc.entity_dt = 0.05f;
		std::memcpy (desc.curr_entity_mat12, ent_mat, sizeof (ent_mat));
		std::memcpy (desc.prev_entity_mat12, ent_mat, sizeof (ent_mat));
		desc.template_verts = fix.template_verts.data ();
		desc.num_template_verts = static_cast<uint32_t> (fix.template_verts.size ());
		desc.impulse_scale = 1.0f;
		desc.impulse.has_impulse = 1;
		desc.impulse.is_direct_hit = 1;
		desc.impulse.weapon_class = weapon_class;
		desc.impulse.hit_pos_qu[0] = 200.0f;
		desc.impulse.hit_pos_qu[1] = 0.0f;
		desc.impulse.hit_pos_qu[2] = 52.0f;
		desc.impulse.hit_dir[0] = 1.0f;
		desc.impulse.damage = 56.0f;

		if (!QR_PhysicsCore_SpawnRagdoll (&desc))
			return -1.0f;
		float p0[3] {}, p1[3] {};
		QR_PhysicsCore_GetRagdollPartWorldPos (entnum, 0u, p0);
		for (int f = 0; f < 5; f++)
			QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_GetRagdollPartWorldPos (entnum, 0u, p1);
		QR_PhysicsCore_RetireRagdoll (entnum);
		return p1[0] - p0[0];
	};

	const float dx_nail = measure_dx (30, QR_WEAPON_NAILGUN);
	const float dx_sg = measure_dx (31, QR_WEAPON_SHOTGUN);
	const float dx_ssg = measure_dx (32, QR_WEAPON_SUPER_SHOTGUN);

	Check (dx_nail > 0.5f && dx_sg > 0.1f && dx_ssg > 0.1f,
	       "Weapon impulse comparison produces finite forward knockback");
	Check (std::fabs (dx_sg - dx_nail * 0.375f) < dx_nail * 0.08f,
	       "QR_WEAPON_SHOTGUN knockback is reduced by 50% from 0.75x (0.375x baseline)");
	Check (std::fabs (dx_ssg - dx_nail * 0.75f) < dx_nail * 0.08f,
	       "QR_WEAPON_SUPER_SHOTGUN knockback is reduced by 25% vs baseline");
}

void TestWallPinEligibilityRules ()
{
	struct Case
	{
		const char *mdl;
		const char *cls;
		int         expected_allow;
	};
	static const Case kCases[] = {
		{"progs/soldier.mdl", "monster_army", 1},
		{"progs/dog.mdl", "monster_dog", 1},
		{"progs/enforcer.mdl", "monster_enforcer", 1},
		{"progs/knight.mdl", "monster_knight", 1},
		{"progs/wizard.mdl", "monster_wizard", 1},
		{"progs/fish.mdl", "monster_fish", 1},
		{"progs/ogre.mdl", "monster_ogre", 0},
		{"progs/demon1.mdl", "monster_demon1", 0},
		{"progs/hknight.mdl", "monster_hell_knight", 0},
		{"progs/shalrath.mdl", "monster_shalrath", 0},
		{"progs/shambler.mdl", "monster_shambler", 0},
		{"progs/boss.mdl", "monster_boss", 0},
		{"progs/oldone.mdl", "monster_oldone", 0},
	};

	for (const Case &c : kCases)
	{
		const qr_monster_tier_t tier = QR_Monster_GetTier (c.mdl, c.cls, nullptr);
		const int               got = QR_Monster_CanWallPin (c.mdl, c.cls, tier);
		Check (got == c.expected_allow, c.cls);
	}
}

void BuildWallPinTestArena ()
{
	std::vector<float>    v;
	std::vector<uint32_t> idx;
	BuildBoxMesh (260.0f, 260.0f, 6.0f, v, idx);
	for (size_t k = 0; k < v.size (); k += 3u)
		v[k + 2] -= 6.0f;

	const uint32_t b = static_cast<uint32_t> (v.size () / 3u);
	v.insert (v.end (), {
	                        40.0f,  256.0f, -16.0f, 40.0f, -256.0f, -16.0f,
	                        40.0f, -256.0f, 160.0f, 40.0f,  256.0f, 160.0f,
	                    });
	idx.insert (idx.end (), {b + 0u, b + 1u, b + 2u, b + 0u, b + 2u, b + 3u});
	const qr_mesh_desc_t mesh {v.data (), static_cast<uint32_t> (v.size () / 3u), idx.data (),
	                           static_cast<uint32_t> (idx.size ())};
	QR_PhysicsCore_SetWorldMesh (&mesh);
}

bool HasPinnedChunkAtWall (uint32_t frozen_before)
{
	const uint32_t fc_cnt = QR_PhysicsCore_GetFrozenChunkCount ();
	for (uint32_t i = frozen_before; i < fc_cnt; i++)
	{
		qr_chunk_render_t cr {};
		if (QR_PhysicsCore_GetFrozenChunkRender (i, &cr) && cr.active &&
		    cr.curr_pos_qu[0] > 28.0f && cr.curr_pos_qu[2] > 40.0f)
			return true;
	}
	return false;
}

void VerifyWallPinSurvivesBlast (const float anchor_qu[3], uint32_t frozen_before, int wake_box, const char *msg)
{
	if (wake_box != 0)
	{
		const float wake_min[3] = {anchor_qu[0] - 64.0f, anchor_qu[1] - 64.0f, anchor_qu[2] - 64.0f};
		const float wake_max[3] = {anchor_qu[0] + 64.0f, anchor_qu[1] + 64.0f, anchor_qu[2] + 64.0f};
		QR_PhysicsCore_WakeRagdollsInBox (wake_min, wake_max);
	}
	int                               retired_ents[4] {};
	const qr_physics_explosion_desc_t edesc {
		{anchor_qu[0], anchor_qu[1], anchor_qu[2]}, 200.0f, 140.0f, QR_WEAPON_ROCKET, 1, 1,
	};
	qr_physics_explosion_out_t eout {retired_ents, nullptr, nullptr, 4, 0};
	QR_PhysicsCore_ApplyExplosionEx (&edesc, &eout);
	const int steps = (wake_box != 0) ? 60 : 90;
	for (int f = 0; f < steps; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateChunks (1.0f / 60.0f, 96);
	}
	bool survived = false;
	if (QR_PhysicsCore_IsRagdollWallPinned (47) != 0)
	{
		float arm_l_p[3] {};
		QR_PhysicsCore_GetRagdollPartWorldPos (47, 2u, arm_l_p);
		survived = (arm_l_p[0] > 32.0f && arm_l_p[2] > 50.0f);
	}
	else
		survived = HasPinnedChunkAtWall (frozen_before);
	Check (survived, msg);
}

struct WallPinShotSpec
{
	float hit_dir[3];
	int   entnum;
	int   weapon_class;
	int   allow_wall_pin;
	int   tier_hint;
	int   sever_lim;
};

struct WallPinNegCase
{
	const char     *spawn_msg;
	const char     *reject_msg;
	WallPinShotSpec spec;
};

bool SpawnWallPinShot (const TestMonsterFixture &fix, const float ent_mat[12], const qr_cut_surf_in_t &cut_surf,
                       const WallPinShotSpec &spec)
{
	qr_ragdoll_spawn_desc_t d {};
	d.entnum = spec.entnum;
	d.model_key = fix.rig;
	d.rig = fix.rig;
	d.total_mass_kg = (spec.tier_hint == 2) ? 150.0f : 35.0f;
	d.tier_hint = spec.tier_hint;
	d.allow_wall_pin = spec.allow_wall_pin;
	d.pose_dt = 0.05f;
	d.entity_dt = 0.05f;
	std::memcpy (d.curr_entity_mat12, ent_mat, 12u * sizeof (float));
	std::memcpy (d.prev_entity_mat12, ent_mat, 12u * sizeof (float));
	d.template_verts = fix.template_verts.data ();
	d.num_template_verts = static_cast<uint32_t> (fix.template_verts.size ());
	d.surfaces = &cut_surf;
	d.num_surfaces = 1u;
	d.sever_closest_limb = spec.sever_lim;
	d.impulse_scale = 1.0f;
	d.impulse.has_impulse = 1;
	d.impulse.is_direct_hit = 1;
	d.impulse.weapon_class = spec.weapon_class;
	d.impulse.damage = 28.0f;
	d.impulse.hit_pos_qu[0] = 0.0f;
	d.impulse.hit_pos_qu[1] = 12.0f;
	d.impulse.hit_pos_qu[2] = 62.0f;
	d.impulse.hit_dir[0] = spec.hit_dir[0];
	d.impulse.hit_dir[1] = spec.hit_dir[1];
	d.impulse.hit_dir[2] = spec.hit_dir[2];
	return QR_PhysicsCore_SpawnRagdoll (&d) != 0;
}

void VerifyNegativeWallPinCases (const TestMonsterFixture &fix, const float ent_mat[12],
                                 const qr_cut_surf_in_t &cut_surf)
{
	const float          rad55 = 55.0f * (3.14159265f / 180.0f);
	const WallPinNegCase cases[6] = {
		{"Non-SNG test ragdoll spawns", "Non-SNG weapon does NOT pin ragdoll to wall",
		 {{1.0f, 0.0f, 0.0f}, 40, QR_WEAPON_NAILGUN, 1, 1, 0}},
		{"Non-SNG test ragdoll spawns", "Non-SNG weapon does NOT pin ragdoll to wall",
		 {{1.0f, 0.0f, 0.0f}, 41, QR_WEAPON_SHOTGUN, 1, 1, 0}},
		{"Non-SNG test ragdoll spawns", "Non-SNG weapon does NOT pin ragdoll to wall",
		 {{1.0f, 0.0f, 0.0f}, 42, QR_WEAPON_ROCKET, 1, 1, 0}},
		{"Large monster spawns", "Large monster with allow_wall_pin=0 does NOT pin to wall",
		 {{1.0f, 0.0f, 0.0f}, 43, QR_WEAPON_SUPER_NAILGUN, 0, 2, 0}},
		{"Oblique 55-degree SNG test ragdoll spawns", "Impact angle > 45 degrees does NOT pin ragdoll to wall",
		 {{std::cos (rad55), std::sin (rad55), 0.0f}, 44, QR_WEAPON_SUPER_NAILGUN, 1, 1, 0}},
		{"Downward floor SNG test ragdoll spawns", "Flat horizontal floor shot does NOT wall-pin ragdoll",
		 {{0.0f, 0.0f, -1.0f}, 45, QR_WEAPON_SUPER_NAILGUN, 1, 1, 0}},
	};

	qr_wall_pin_event_t ev {};
	for (const WallPinNegCase &nc : cases)
	{
		Check (SpawnWallPinShot (fix, ent_mat, cut_surf, nc.spec), nc.spawn_msg);
		for (int f = 0; f < 90; f++)
			QR_PhysicsCore_Step (1.0f / 60.0f);
		Check (QR_PhysicsCore_IsRagdollWallPinned (nc.spec.entnum) == 0 && !QR_PhysicsCore_PopWallPinEvent (&ev),
		       nc.reject_msg);
		QR_PhysicsCore_RetireRagdoll (nc.spec.entnum);
	}
}

void VerifyPositiveWallPinCases (const TestMonsterFixture &fix, const float ent_mat[12],
                                 const qr_cut_surf_in_t &cut_surf)
{
	const float           rad35 = 35.0f * (3.14159265f / 180.0f);
	const WallPinShotSpec shot35 {{std::cos (rad35), std::sin (rad35), 0.0f}, 46, QR_WEAPON_SUPER_NAILGUN, 1, 1, 0};
	Check (SpawnWallPinShot (fix, ent_mat, cut_surf, shot35), "35-degree SNG test ragdoll spawns");
	for (int f = 0; f < 90; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);
	qr_wall_pin_event_t ev {};
	Check (QR_PhysicsCore_IsRagdollWallPinned (46) == 1 && QR_PhysicsCore_PopWallPinEvent (&ev) != 0 &&
	           ev.part_idx == 2u,
	       "Impact angle <= 45 degrees (35 deg) pins struck arm_l to wall");
	QR_PhysicsCore_RetireRagdoll (46);

	const WallPinShotSpec shot0 {{1.0f, 0.0f, 0.0f}, 47, QR_WEAPON_SUPER_NAILGUN, 1, 1, 1};
	Check (SpawnWallPinShot (fix, ent_mat, cut_surf, shot0),
	       "0-degree SNG kill on arm_l (even with sever_closest_limb=1) spawns");
	int pop_count = 0;
	for (int f = 0; f < 120; f++)
	{
		QR_PhysicsCore_Step (1.0f / 60.0f);
		QR_PhysicsCore_UpdateRagdollsSkinning (32);
		qr_wall_pin_event_t tmp {};
		while (QR_PhysicsCore_PopWallPinEvent (&tmp))
		{
			ev = tmp;
			pop_count++;
		}
	}

	Check (pop_count == 1, "Exact one wall-pin event emitted for pinned SNG kill");
	Check (ev.entnum == 47 && ev.part_idx == 2u, "Wall-pin targets exact struck arm_l part (part_idx=2)");
	Check (std::fabs (ev.wall_pos_qu[0] - 40.0f) < 1.0f, "Wall hit X position is right on x=40 wall");
	Check (ev.bleed_duration_sec >= 1.0f && ev.bleed_duration_sec <= 3.0f,
	       "Bleed duration is within requested 1..3 second range");
	Check (QR_PhysicsCore_IsRagdollWallPinned (47) == 1, "Ragdoll reports active wall-pinned state");

	float pelvis_p[3] {}, arm_l_p[3] {}, leg_p[3] {};
	QR_PhysicsCore_GetRagdollPartWorldPos (47, 0u, pelvis_p);
	QR_PhysicsCore_GetRagdollPartWorldPos (47, 2u, arm_l_p);
	QR_PhysicsCore_GetRagdollPartWorldPos (47, 4u, leg_p);
	Check (arm_l_p[0] > 32.0f && arm_l_p[2] > 50.0f, "Pinned arm_l stays anchored high on the wall");
	Check (pelvis_p[2] < arm_l_p[2] - 6.0f && leg_p[2] < pelvis_p[2] - 4.0f,
	       "Rest of ragdoll hangs below the nailed arm_l under gravity");

	const uint32_t frozen_before = QR_PhysicsCore_GetFrozenChunkCount ();
	VerifyWallPinSurvivesBlast (ev.pin_anchor_qu, frozen_before, 0,
	                            "Pinned limb or torso remains permanently nailed at wall after rocket blast");
	VerifyWallPinSurvivesBlast (ev.pin_anchor_qu, frozen_before, 1,
	                            "Pinned flesh stays permanently anchored after second rocket blast + WakeInBox");
}

void TestSuperNailgunWallPinPhysics (const TestMonsterFixture &fix)
{
	BuildWallPinTestArena ();
	qr_wall_pin_event_t ev {};
	while (QR_PhysicsCore_PopWallPinEvent (&ev))
	{
	}

	const float ent_pos[3] = {0.0f, 0.0f, 24.0f};
	const float ent_q[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	float       ent_mat[12] {};
	QR_Rig_Mat34FromPosQuat (ent_pos, ent_q, ent_mat);

	qr_cut_surf_in_t cut_surf {
		0u,
		static_cast<uint32_t> (fix.template_verts.size ()),
		static_cast<uint32_t> (fix.indices.size ()),
		fix.indices.data (),
	};

	VerifyNegativeWallPinCases (fix, ent_mat, cut_surf);
	VerifyPositiveWallPinCases (fix, ent_mat, cut_surf);

	QR_PhysicsCore_ClearDynamic ();
	BuildFloor ();
}

} // namespace

int main ()
{
	qr_physics_config_t cfg;
	QR_PhysicsHost_FillCoreConfig (&cfg);
	QR_PhysicsCore_InitEx (&cfg);
	BuildFloor ();

	TestMonsterFixture fix = BuildTestMonster ();
	Check (fix.rig != nullptr, "BuildTestMonster rig created");
	if (fix.rig)
	{
		TestZeroPopContinuityAndSleep (fix);
		TestDirectionalImpulse (fix);
		TestShotgunKnockbackBounded (fix);
		TestLiftRideNoFalseCrushAndDoorCrushGibs (fix);
		TestDeathPoseVelocityAndPelletSpinImpulse (fix);
		TestShotgunImpulseReduced25Percent (fix);
		TestWallPinEligibilityRules ();
		TestSuperNailgunWallPinPhysics (fix);
		QR_Rig_Free (fix.rig);
	}

	OptionalRealPakSmokeTest ();

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();

	if (g_failures > 0)
	{
		std::cerr << g_failures << " check(s) failed\n";
		return 1;
	}
	std::cout << "ragdoll_runtime_tests PASSED\n";
	return 0;
}
