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
#include <qray/rig.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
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

bool Near (float a, float b, float eps = 1e-4f)
{
	return std::fabs (a - b) <= eps;
}

struct BoxSpec
{
	float    cx, cy, cz, rx, ry, rz;
	uint32_t joint;
};

struct TestMeshData
{
	std::vector<qr_md5_vert_in_t>   verts;
	std::vector<qr_md5_weight_in_t> weights;
	std::vector<uint32_t>           indices;
};

void MakeBoxForBone (const BoxSpec &b, TestMeshData &mesh)
{
	const float cx = b.cx, cy = b.cy, cz = b.cz, rx = b.rx, ry = b.ry, rz = b.rz;
	const float c[8][3] = {
		{cx - rx, cy - ry, cz - rz}, {cx + rx, cy - ry, cz - rz},
		{cx + rx, cy + ry, cz - rz}, {cx - rx, cy + ry, cz - rz},
		{cx - rx, cy - ry, cz + rz}, {cx + rx, cy - ry, cz + rz},
		{cx + rx, cy + ry, cz + rz}, {cx - rx, cy + ry, cz + rz},
	};
	const uint32_t base = static_cast<uint32_t> (mesh.verts.size ());

	for (int k = 0; k < 8; k++)
	{
		qr_md5_vert_in_t v {};
		v.first_weight = static_cast<uint32_t> (mesh.weights.size ());
		v.num_weights = 2u;
		v.bind_pos[0] = c[k][0];
		v.bind_pos[1] = c[k][1];
		v.bind_pos[2] = c[k][2];
		mesh.verts.push_back (v);

		mesh.weights.push_back ({b.joint, 0.9f});
		mesh.weights.push_back ({b.joint, 0.3f}); // unnormalized pair to verify normalization
	}

	// Duplicate vertex 4 to simulate a UV seam split sharing identical XYZ!
	qr_md5_vert_in_t seam_dup = mesh.verts[base + 4u];
	seam_dup.first_weight = static_cast<uint32_t> (mesh.weights.size ());
	seam_dup.num_weights = 1u;
	mesh.verts.push_back (seam_dup);
	mesh.weights.push_back ({b.joint, 1.0f});
	const uint32_t seam_idx = static_cast<uint32_t> (mesh.verts.size () - 1u);

	const uint32_t f[12][3] = {
		{0, 2, 1}, {0, 3, 2},
		{4, 5, 6}, {4, 6, 7},
		{0, 1, 5}, {0, 5, 4},
		{3, 7, 6}, {3, 6, 2},
		{0, 4, 7}, {0, 7, 3},
		{1, 2, 6}, {1, 6, 5},
	};
	for (const auto &tri : f)
	{
		for (int t = 0; t < 3; t++)
		{
			const uint32_t vi = (tri[t] == 4u && t == 0) ? seam_idx : (base + tri[t]);
			mesh.indices.push_back (vi);
		}
	}
}

void TestMat34AndQuatRoundTrip ()
{
	const float pos[3] = {12.5f, -4.0f, 33.25f};
	const float q_raw[4] = {0.2f, -0.35f, 0.45f, 0.79f};
	const float len = std::sqrt (q_raw[0] * q_raw[0] + q_raw[1] * q_raw[1] + q_raw[2] * q_raw[2] + q_raw[3] * q_raw[3]);
	const float q[4] = {q_raw[0] / len, q_raw[1] / len, q_raw[2] / len, q_raw[3] / len};

	float m[12] {}, inv[12] {}, prod[12] {};
	float out_pos[3] {}, out_q[4] {};

	QR_Rig_Mat34FromPosQuat (pos, q, m);
	QR_Rig_PosQuatFromMat34 (m, out_pos, out_q);
	Check (Near (out_pos[0], pos[0]) && Near (out_pos[1], pos[1]) && Near (out_pos[2], pos[2]),
	       "Mat34 <-> PosQuat preserves translation");
	const float qdot = std::fabs (q[0] * out_q[0] + q[1] * out_q[1] + q[2] * out_q[2] + q[3] * out_q[3]);
	Check (Near (qdot, 1.0f, 1e-4f), "Mat34 <-> PosQuat preserves rotation");

	QR_Rig_Mat34InvertRigid (m, inv);
	QR_Rig_Mat34Mul (m, inv, prod);
	Check (Near (prod[0], 1.0f) && Near (prod[5], 1.0f) && Near (prod[10], 1.0f) &&
	       Near (prod[3], 0.0f) && Near (prod[7], 0.0f) && Near (prod[11], 0.0f),
	       "Mat34InvertRigid produces exact inverse");
}

qr_rig_t *BuildSyntheticHumanoidRig ()
{
	const float q_id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	const float jpos[8][3] = {
		{0, 0, 0},     // 0: origin (helper, 0 weights)
		{0, 0, 20},    // 1: pelvis
		{0, 0, 34},    // 2: spine
		{0, 0, 48},    // 3: head
		{0, 12, 40},   // 4: upperarm_l
		{0, -12, 40},  // 5: upperarm_r
		{0, 6, 4},     // 6: thigh_l
		{0, -6, 4},    // 7: thigh_r
	};
	const char *jnames[8] = {"origin", "pelvis", "spine", "head", "upperarm_l", "upperarm_r", "thigh_l", "thigh_r"};
	const int   jpar[8] = {-1, 0, 1, 2, 2, 2, 1, 1};

	float             bind_mats[8 * 12] {};
	qr_md5_joint_in_t joints[8] {};
	for (int j = 0; j < 8; j++)
	{
		QR_Rig_Mat34FromPosQuat (jpos[j], q_id, bind_mats + j * 12);
		joints[j] = {jnames[j], jpar[j], bind_mats + j * 12};
	}

	TestMeshData mesh;
	MakeBoxForBone ({0, 0, 26, 5, 6, 7, 1u}, mesh);
	MakeBoxForBone ({0, 0, 40, 5, 6, 7, 2u}, mesh);
	MakeBoxForBone ({0, 0, 52, 4, 4, 5, 3u}, mesh);
	MakeBoxForBone ({0, 14, 34, 3, 3, 7, 4u}, mesh);
	MakeBoxForBone ({0, -14, 34, 3, 3, 7, 5u}, mesh);
	MakeBoxForBone ({0, 6, 10, 3, 3, 8, 6u}, mesh);
	MakeBoxForBone ({0, -6, 10, 3, 3, 8, 7u}, mesh);

	float pose_mats[2 * 8 * 12] {};
	std::memcpy (pose_mats, bind_mats, sizeof (bind_mats));
	const float q_tilted[4] = {0.258819f, 0.0f, 0.0f, 0.965926f}; // ~30 deg X tilt
	for (int j = 0; j < 8; j++)
		QR_Rig_Mat34FromPosQuat (jpos[j], (j == 4 || j == 5) ? q_tilted : q_id, pose_mats + 8 * 12 + j * 12);

	const char *pnames[2] = {"stand1", "death1"};
	qr_md5_surf_in_t surf = {0u, static_cast<uint32_t> (mesh.verts.size ()), static_cast<uint32_t> (mesh.indices.size ()),
	                         mesh.indices.data (), mesh.verts.data (), static_cast<uint32_t> (mesh.weights.size ()),
	                         mesh.weights.data ()};
	qr_md5_build_desc_t desc = {8u, joints, 1u, &surf, static_cast<uint32_t> (mesh.verts.size ()), 2u, pose_mats, pnames};
	return QR_Rig_BuildFromMD5 (&desc);
}

void VerifySyntheticHumanoidRig (const qr_rig_t *rig)
{
	Check (rig->bones[0].phys_part == -1 && rig->bones[0].follow_bone == 1,
	       "Zero-weight helper joint 'origin' is collapsed and follows pelvis");
	Check (rig->num_parts == 7u, "All 7 weighted humanoid bones became physical parts");

	bool weights_ok = true;
	for (uint32_t v = 0u; v < rig->num_vbo_verts; v++)
	{
		float s = 0.0f;
		for (int k = 0; k < 4; k++)
			s += rig->vert_skins[v].weight[k];
		if (!Near (s, 1.0f, 1e-4f))
			weights_ok = false;
	}
	Check (weights_ok, "All vertex skin weights normalize to 1.0");

	Check (Near (rig->vert_skins[4].bind_normal[0], rig->vert_skins[8].bind_normal[0], 1e-4f) &&
	       Near (rig->vert_skins[4].bind_normal[1], rig->vert_skins[8].bind_normal[1], 1e-4f) &&
	       Near (rig->vert_skins[4].bind_normal[2], rig->vert_skins[8].bind_normal[2], 1e-4f),
	       "Seam-welded bind normals match across UV split vertex");

	Check (rig->pose_is_death[0] == 0u && rig->pose_is_death[1] == 1u && !QR_Rig_IsDeathFrameName ("paine1"),
	       "Death frame classifier marks death1 and ignores paine1");

	Check (rig->parts[2].severable == 1u && rig->parts[3].severable == 1u && rig->parts[0].subtree_part_mask == 0x7Full,
	       "Phase 2 limb severable flags and subtree bitmasks populated");
}

void VerifyQrigRoundTrip (const qr_rig_t *rig)
{
	uint8_t *blob = nullptr;
	size_t   blob_sz = 0u;
	Check (QR_Rig_Serialize (rig, &blob, &blob_sz) != 0 && blob != nullptr, "QR_Rig_Serialize succeeds");

	qr_rig_t *loaded = QR_Rig_Deserialize (blob, blob_sz, rig->mesh_topology_hash, rig->num_vbo_verts);
	Check (loaded != nullptr && loaded->num_bones == rig->num_bones && loaded->num_parts == rig->num_parts,
	       "QR_Rig_Deserialize succeeds with matching topology hash");

	qr_rig_t *rejected = QR_Rig_Deserialize (blob, blob_sz, rig->mesh_topology_hash ^ 1ull, rig->num_vbo_verts);
	Check (rejected == nullptr, "QR_Rig_Deserialize rejects mismatched topology hash");

	QR_Rig_Free (loaded);
	QR_Rig_FreeBuffer (blob);
}

void TestMD5RigBuildAndQrigSerialization ()
{
	qr_rig_t *rig = BuildSyntheticHumanoidRig ();
	Check (rig != nullptr, "QR_Rig_BuildFromMD5 builds synthetic humanoid rig");
	if (!rig)
		return;

	VerifySyntheticHumanoidRig (rig);
	VerifyQrigRoundTrip (rig);
	QR_Rig_Free (rig);
}

void TestBossExclusionsAndTiers ()
{
	QR_MonsterRules_InitDefaults ();

	Check (QR_Monster_IsExcludedBoss ("progs/boss.mdl", "monster_boss", 0) == 1, "Excludes Chthon");
	Check (QR_Monster_IsExcludedBoss ("progs/oldone.mdl", "monster_oldone", 0) == 1, "Excludes Shub-Niggurath");
	Check (QR_Monster_IsExcludedBoss ("progs/armabody.mdl", "monster_armagon", 0) == 1, "Excludes Armagon");
	Check (QR_Monster_IsExcludedBoss ("progs/dragon.mdl", "monster_dragon", 0) == 1, "Excludes Rogue Dragon");
	Check (QR_Monster_IsExcludedBoss ("progs/overlord.mdl", "monster_overlord", 0) == 1, "Excludes Rogue Overlord");
	Check (QR_Monster_IsExcludedBoss ("progs/custom.mdl", "monster_custom", 1) == 1, "Excludes AD bossflag");
	Check (QR_Monster_IsExcludedBoss ("progs/soldier.mdl", "monster_army", 0) == 0, "Allows regular Grunt");

	Check (QR_Model_CanUseRagdoll ("progs/v_rock.mdl", 0) == 0, "Rejects viewmodel");
	Check (QR_Model_CanUseRagdoll ("progs/h_guard.mdl", 4) == 0, "Rejects gib head");
	Check (QR_Model_CanUseRagdoll ("progs/soldier.mdl", 0) == 1, "Allows soldier model");

	float mass = 0.0f;
	Check (QR_Monster_GetTier ("progs/shambler.mdl", "monster_shambler", &mass) == QR_MONSTER_TIER_LARGE &&
	       mass > 140.0f,
	       "Shambler maps to LARGE tier (~150 kg)");
	Check (QR_Monster_GetTier ("progs/soldier.mdl", "monster_army", &mass) == QR_MONSTER_TIER_SMALL &&
	       mass < 40.0f,
	       "Soldier maps to SMALL tier (~35 kg)");

	const char *custom_yaml = "excluded_classnames:\n  - \"monster_super_custom_boss\"\n";
	Check (QR_MonsterRules_LoadYamlBuffer (custom_yaml, std::strlen (custom_yaml)) == 1, "Loads custom YAML override");
	Check (QR_Monster_IsExcludedBoss ("progs/x.mdl", "monster_super_custom_boss", 0) == 1,
	       "Custom YAML excluded classname respected");

	QR_MonsterRules_Shutdown ();
}

void VerifyAnatomicalClavicleRig (const qr_rig_t *rig)
{
	Check (rig->bones[3].phys_part == -1 && rig->bones[3].follow_bone == 2,
	       "Clavicle 'shoulder_l' collapses into 'chest'");
	Check (rig->bones[6].phys_part == -1 && rig->bones[6].follow_bone == 5,
	       "Excluded 'hand_l' follows 'lower_arm_l'");
	Check (rig->bones[7].phys_part == -1 && rig->bones[7].follow_bone == 5,
	       "Held prop 'gun' attaches to nearest bone 'lower_arm_l' instead of pelvis");

	const int up_p = rig->bones[4].phys_part;
	const int lo_p = rig->bones[5].phys_part;
	Check (up_p >= 0 && lo_p >= 0, "UpperArm_L and LowerArm_L kept as physical parts");
	if (up_p >= 0 && lo_p >= 0)
	{
		Check (rig->parts[up_p].parent_part == rig->bones[2].phys_part &&
		       rig->parts[up_p].twist_max_rad <= 0.25f,
		       "UpperArm_L attaches to chest with tight <=14 deg twist");
		Check (rig->parts[lo_p].plane_half_cone_rad <= 0.15f &&
		       rig->parts[lo_p].twist_max_rad <= 0.12f &&
		       rig->parts[lo_p].normal_half_cone_rad <= 0.55f,
		       "LowerArm_L gets strict anatomical hinge limits");
	}
}

void TestAnatomicalClavicleAndHingeLimits ()
{
	const float q_id[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	const float jpos[8][3] = {
		{0, 0, 0},   // 0: origin
		{0, 0, 20},  // 1: pelvis
		{0, 0, 34},  // 2: chest
		{0, 4, 38},  // 3: shoulder_l (clavicle -> must collapse)
		{0, 10, 38}, // 4: upperarm_l
		{0, 18, 38}, // 5: lower_arm_l (hinge)
		{0, 26, 38}, // 6: hand_l (excluded extremity -> follows lower_arm_l)
		{0, 28, 36}, // 7: gun (prop under origin -> follows nearest lower_arm_l)
	};
	const char *jnames[8] = {"origin", "pelvis", "chest", "shoulder_l", "upperarm_l", "lower_arm_l", "hand_l", "gun"};
	const int   jpar[8] = {-1, 0, 1, 2, 3, 4, 5, 0};

	float             bind_mats[8 * 12] {};
	qr_md5_joint_in_t joints[8] {};
	for (int j = 0; j < 8; j++)
	{
		QR_Rig_Mat34FromPosQuat (jpos[j], q_id, bind_mats + j * 12);
		joints[j] = {jnames[j], jpar[j], bind_mats + j * 12};
	}

	TestMeshData mesh;
	MakeBoxForBone ({0, 0, 24, 5, 6, 7, 1u}, mesh);
	MakeBoxForBone ({0, 0, 36, 5, 6, 7, 2u}, mesh);
	MakeBoxForBone ({0, 6, 38, 3, 3, 4, 3u}, mesh);
	MakeBoxForBone ({0, 14, 38, 3, 4, 3, 4u}, mesh);
	MakeBoxForBone ({0, 22, 38, 3, 4, 3, 5u}, mesh);
	MakeBoxForBone ({0, 27, 38, 2, 2, 2, 6u}, mesh);

	float pose_mats[2 * 8 * 12] {};
	std::memcpy (pose_mats, bind_mats, sizeof (bind_mats));
	const float q_elbow[4] = {0.0f, 0.0f, 0.342020f, 0.939693f}; // 40 deg Z bend
	for (int j = 0; j < 8; j++)
		QR_Rig_Mat34FromPosQuat (jpos[j], (j == 5) ? q_elbow : q_id, pose_mats + 8 * 12 + j * 12);

	const char *pnames[2] = {"stand1", "death1"};
	qr_md5_surf_in_t surf = {0u, static_cast<uint32_t> (mesh.verts.size ()), static_cast<uint32_t> (mesh.indices.size ()),
	                         mesh.indices.data (), mesh.verts.data (), static_cast<uint32_t> (mesh.weights.size ()),
	                         mesh.weights.data ()};
	qr_md5_build_desc_t desc = {8u, joints, 1u, &surf, static_cast<uint32_t> (mesh.verts.size ()), 2u, pose_mats, pnames};
	qr_rig_t           *rig = QR_Rig_BuildFromMD5 (&desc);
	Check (rig != nullptr, "Anatomical clavicle/hinge rig built");
	if (rig)
	{
		VerifyAnatomicalClavicleRig (rig);
		QR_Rig_Free (rig);
	}
}

bool PrefixMatchesAny (const std::string &fname, const std::initializer_list<const char *> &prefixes)
{
	for (const char *p : prefixes)
	{
		if (fname.rfind (p, 0) == 0u)
			return true;
	}
	return false;
}

uint32_t CollectSeverableInfo (const qr_rig_t *rig, uint32_t &out_tag_mask)
{
	out_tag_mask = 0u;
	uint32_t sev_count = 0u;
	for (uint32_t p = 0u; p < rig->num_parts; p++)
	{
		if (rig->parts[p].severable != 0u)
		{
			sev_count++;
			out_tag_mask |= (1u << rig->bones[rig->parts[p].bone_index].semantic_tag);
		}
	}
	return sev_count;
}

void ValidateBakedMonsterAnatomy (const std::string &fname, const qr_rig_t *rig)
{
	const uint32_t kAllLimbs = (1u << QR_BONE_HEAD) | (1u << QR_BONE_ARM_L) | (1u << QR_BONE_ARM_R) |
	                           (1u << QR_BONE_LEG_L) | (1u << QR_BONE_LEG_R);
	uint32_t       tag_mask = 0u;
	const uint32_t sev_count = CollectSeverableInfo (rig, tag_mask);

	if (PrefixMatchesAny (fname, {"knight_", "soldier_", "enforcer_", "ogre_", "hknight_", "zombie_",
	                              "demon_", "grem_", "morph_az_", "mon_golem_"}))
	{
		Check (sev_count >= 5u && (tag_mask & kAllLimbs) == kAllLimbs,
		       ("Humanoid rig has all 5 severable limbs (head, 2 arms, 2 legs): " + fname).c_str ());
		uint32_t torso_verts = 0u;
		for (uint32_t v = 0u; v < rig->num_vbo_verts; v++)
		{
			const uint8_t tag = rig->bones[rig->vert_skins[v].bone_idx[0]].semantic_tag;
			if (tag == QR_BONE_ROOT || tag == QR_BONE_SPINE)
				torso_verts++;
		}
		Check (torso_verts * 100u <= rig->num_vbo_verts * 60u,
		       ("Humanoid torso does not swallow limbs (<60% verts): " + fname).c_str ());
	}
	else if (PrefixMatchesAny (fname, {"shambler_", "mon_shambler_"}))
	{
		const uint32_t kShamblerLimbs =
		    (1u << QR_BONE_ARM_L) | (1u << QR_BONE_ARM_R) | (1u << QR_BONE_LEG_L) | (1u << QR_BONE_LEG_R);
		Check (sev_count == 4u && (tag_mask & kShamblerLimbs) == kShamblerLimbs &&
		           (tag_mask & (1u << QR_BONE_HEAD)) == 0u,
		       ("Shambler rig has 4 severable limbs (2 arms, 2 legs) and no severable head: " + fname).c_str ());
	}
	else if (PrefixMatchesAny (fname, {"dog_", "mon_dog_"}))
	{
		const uint32_t kDogAll = kAllLimbs | (1u << QR_BONE_TAIL);
		Check (sev_count >= 6u && (tag_mask & kDogAll) == kDogAll,
		       ("Quadruped dog rig has head, 4 legs, and tail severable: " + fname).c_str ());
	}
	else if (PrefixMatchesAny (fname, {"shalrath_", "mon_steelclaw_", "mon_spiderb_"}))
		Check (sev_count >= 5u, ("Multi-limbed rig has >= 5 severable parts: " + fname).c_str ());
	else if (fname.rfind ("wizard_", 0) == 0u)
		Check (sev_count >= 4u, ("Wizard rig has >= 4 severable parts: " + fname).c_str ());
	else if (fname.rfind ("fish_", 0) == 0u)
		Check (sev_count >= 2u, ("Fish rig has >= 2 severable parts: " + fname).c_str ());
}

void ValidateSingleBakedQrig (const std::filesystem::path &path)
{
	const std::string fname = path.filename ().string ();
	static const char *const kForbidden[] = {"boss", "oldone", "armabody", "armalegs", "dragon",
	                                          "lavaman", "s_wrath", "tarbaby", "boil", "youngone"};
	for (const char *tok : kForbidden)
		Check (fname.find (tok) == std::string::npos, ("No excluded boss/exploder in gfx/rigs: " + fname).c_str ());

	std::ifstream f (path, std::ios::binary | std::ios::ate);
	Check (f.good (), ("Readable baked rig " + fname).c_str ());
	const std::streamsize sz = f.tellg ();
	f.seekg (0);
	std::vector<uint8_t> bytes (static_cast<size_t> (sz > 0 ? sz : 0));
	if (sz > 0)
		f.read (reinterpret_cast<char *> (bytes.data ()), sz);

	qr_rig_t *rig = QR_Rig_Deserialize (bytes.data (), bytes.size (), 0ull, 0u);
	Check (rig != nullptr, ("Deserialize baked rig " + fname).c_str ());
	if (!rig)
		return;

	Check (rig->num_parts >= 4u, ("Baked rig >= 4 parts: " + fname).c_str ());
	bool weights_ok = true;
	for (uint32_t v = 0u; v < rig->num_vbo_verts; v++)
	{
		float sum = 0.0f;
		for (int k = 0; k < 4; k++)
			sum += rig->vert_skins[v].weight[k];
		if (!std::isfinite (sum) || std::fabs (sum - 1.0f) > 0.02f)
		{
			weights_ok = false;
			break;
		}
	}
	Check (weights_ok, ("Normalized weights in " + fname).c_str ());

	bool poses_ok = true;
	const size_t nbp = static_cast<size_t> (rig->num_poses) * rig->num_bones;
	for (size_t i = 0u; i < nbp; i++)
	{
		const float *q = rig->anim_poses[i].quat;
		const float  ql = std::sqrt (q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
		if (!std::isfinite (ql) || std::fabs (ql - 1.0f) > 0.02f)
		{
			poses_ok = false;
			break;
		}
	}
	Check (poses_ok, ("Unit quaternions in " + fname).c_str ());
	ValidateBakedMonsterAnatomy (fname, rig);
	QR_Rig_Free (rig);
}

void TestBakedQrigDatabase ()
{
#ifdef QR_SOURCE_DIR
	const std::filesystem::path rigs_dir = std::filesystem::path (QR_SOURCE_DIR) / "gfx" / "rigs";
	Check (std::filesystem::is_directory (rigs_dir), "gfx/rigs directory exists");
	if (!std::filesystem::is_directory (rigs_dir))
		return;

	int count = 0;
	for (const auto &entry : std::filesystem::directory_iterator (rigs_dir))
	{
		if (entry.is_regular_file () && entry.path ().extension () == ".qrig")
		{
			ValidateSingleBakedQrig (entry.path ());
			count++;
		}
	}
	Check (count >= 50, "gfx/rigs contains >= 50 baked monster rigs");
#endif
}

} // namespace

int main ()
{
	TestMat34AndQuatRoundTrip ();
	TestMD5RigBuildAndQrigSerialization ();
	TestBossExclusionsAndTiers ();
	TestAnatomicalClavicleAndHingeLimits ();
	TestBakedQrigDatabase ();

	if (g_failures > 0)
	{
		std::cerr << g_failures << " check(s) failed\n";
		return 1;
	}
	std::cout << "rig_loader_tests PASSED\n";
	return 0;
}
