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

#include "qr_physics_internal.hpp"

#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

namespace qr_phys
{

namespace
{

constexpr double kChunkMaxAgeSec = 45.0;

struct ChunkSlot
{
	bool                                active = false;
	JPH::BodyID                         body_id;
	const void                         *model_key = nullptr;
	int                                 skinnum = 0;
	std::vector<std::vector<QrVertex>>  surf_verts;
	std::vector<std::vector<uint32_t>>  surf_indices;
	std::vector<QrVertex>               cap_verts;
	std::vector<uint32_t>               cap_indices;
	std::vector<qr_chunk_surf_render_t> surf_views;
	qr_chunk_surf_render_t              cap_view {};
	QrTransform                         render_transform {};
	float                               prev_pos_qu[3] {};
	float                               curr_pos_qu[3] {};
	double                              age_sec = 0.0;
	bool                                sleeping = false;
	bool                                synced_at_rest = false;
	int                                 in_liquid = 0;
	int                                 cluster = 0;
	bool                                is_weapon_prop = false;
	uint64_t                            spawn_seq = 0u;
};

std::array<ChunkSlot, QR_MAX_ACTIVE_CHUNKS> g_chunks;
uint64_t                                    g_chunk_seq = 1u;

void RetireChunkSlot (ChunkSlot &slot)
{
	PhysicsWorldState &w = GetWorldState ();
	if (w.initialized && w.physics_system && !slot.body_id.IsInvalid ())
	{
		JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
		if (bi.IsAdded (slot.body_id))
			bi.RemoveBody (slot.body_id);
		bi.DestroyBody (slot.body_id);
	}
	slot.body_id = JPH::BodyID ();
	slot.surf_verts.clear ();
	slot.surf_indices.clear ();
	slot.cap_verts.clear ();
	slot.cap_indices.clear ();
	slot.surf_views.clear ();
	slot.cap_view = {};
	slot.active = false;
	slot.is_weapon_prop = false;
	slot.model_key = nullptr;
}

ChunkSlot *AllocateChunkSlot ()
{
	ChunkSlot *oldest_sleep = nullptr;
	ChunkSlot *oldest_any = &g_chunks[0];
	for (auto &s : g_chunks)
	{
		if (!s.active)
			return &s;
		if (s.sleeping && (!oldest_sleep || s.spawn_seq < oldest_sleep->spawn_seq))
			oldest_sleep = &s;
		if (s.spawn_seq < oldest_any->spawn_seq)
			oldest_any = &s;
	}
	ChunkSlot *victim = oldest_sleep ? oldest_sleep : oldest_any;
	RetireChunkSlot (*victim);
	return victim;
}

void UpdateChunkTransformFromJolt (ChunkSlot &slot, const JPH::BodyInterface &bi)
{
	const JPH::RMat44 m = bi.GetWorldTransform (slot.body_id);
	const JPH::RVec3  t = m.GetTranslation ();
	slot.prev_pos_qu[0] = slot.curr_pos_qu[0];
	slot.prev_pos_qu[1] = slot.curr_pos_qu[1];
	slot.prev_pos_qu[2] = slot.curr_pos_qu[2];

	for (int c = 0; c < 3; c++)
	{
		const JPH::Vec4 col = m.GetColumn4 (c);
		slot.render_transform.matrix[0][c] = col.GetX ();
		slot.render_transform.matrix[1][c] = col.GetY ();
		slot.render_transform.matrix[2][c] = col.GetZ ();
	}
	slot.curr_pos_qu[0] = static_cast<float> (t.GetX ()) * QR_PHYSICS_QU_PER_METER;
	slot.curr_pos_qu[1] = static_cast<float> (t.GetY ()) * QR_PHYSICS_QU_PER_METER;
	slot.curr_pos_qu[2] = static_cast<float> (t.GetZ ()) * QR_PHYSICS_QU_PER_METER;
	slot.render_transform.matrix[0][3] = slot.curr_pos_qu[0];
	slot.render_transform.matrix[1][3] = slot.curr_pos_qu[1];
	slot.render_transform.matrix[2][3] = slot.curr_pos_qu[2];
}

JPH::RefConst<JPH::Shape> BuildChunkShape (const std::vector<JPH::Vec3> &hull_pts_m, const float half_ext_qu[3])
{
	if (hull_pts_m.size () >= 4u)
	{
		JPH::ConvexHullShapeSettings chs (hull_pts_m.data (), static_cast<int> (hull_pts_m.size ()), 0.015f);
		JPH::Shape::ShapeResult      res = chs.Create ();
		if (!res.HasError ())
			return res.Get ();
	}

	const JPH::Vec3 he (std::max (0.04f, half_ext_qu[0] * QR_PHYSICS_METERS_PER_QU),
	                    std::max (0.04f, half_ext_qu[1] * QR_PHYSICS_METERS_PER_QU),
	                    std::max (0.04f, half_ext_qu[2] * QR_PHYSICS_METERS_PER_QU));
	JPH::BoxShapeSettings bss (he);
	bss.mConvexRadius = std::min ({0.015f, he.GetX () * 0.25f, he.GetY () * 0.25f, he.GetZ () * 0.25f});
	JPH::Shape::ShapeResult bres = bss.Create ();
	return bres.HasError () ? nullptr : bres.Get ();
}

void AccumulateCutSurface (const qr_cut_surface_t &src, const float *skin_mats12, uint32_t num_bones,
                           std::vector<QrVertex> &dst_v, std::vector<uint32_t> &dst_i, double sum_p[3],
                           float min_p[3], float max_p[3], size_t &total_v)
{
	if (src.num_verts == 0u || src.num_indices == 0u || !src.verts || !src.indices)
		return;
	dst_v.resize (src.num_verts);
	dst_i.assign (src.indices, src.indices + src.num_indices);
	QR_MeshCut_EvalSurface (&src, skin_mats12, num_bones, nullptr, dst_v.data ());
	for (const QrVertex &qv : dst_v)
	{
		for (int a = 0; a < 3; a++)
		{
			sum_p[a] += qv.position[a];
			min_p[a] = std::min (min_p[a], qv.position[a]);
			max_p[a] = std::max (max_p[a], qv.position[a]);
		}
		total_v++;
	}
}

void CenterAndSampleSurface (const float com_qu[3], size_t step, std::vector<QrVertex> &verts,
                             const std::vector<uint32_t> &idx, qr_chunk_surf_render_t &view,
                             std::vector<JPH::Vec3> &out_hull_m, size_t &cursor)
{
	for (QrVertex &qv : verts)
	{
		qv.position[0] -= com_qu[0];
		qv.position[1] -= com_qu[1];
		qv.position[2] -= com_qu[2];
		if ((cursor % step) == 0u && out_hull_m.size () < QR_CUT_MAX_HULL_POINTS)
		{
			out_hull_m.emplace_back (qv.position[0] * QR_PHYSICS_METERS_PER_QU,
			                         qv.position[1] * QR_PHYSICS_METERS_PER_QU,
			                         qv.position[2] * QR_PHYSICS_METERS_PER_QU);
		}
		cursor++;
	}
	if (!verts.empty () && !idx.empty ())
		view = {verts.data (), static_cast<uint32_t> (verts.size ()), idx.data (),
		        static_cast<uint32_t> (idx.size ())};
}

bool ComputePosedChunkGeometry (const qr_cut_piece_t &piece, const float *skin_mats12, uint32_t num_bones,
                                ChunkSlot &slot, float out_com_qu[3], float out_he_qu[3],
                                std::vector<JPH::Vec3> &out_hull_m)
{
	slot.surf_verts.assign (piece.num_surfaces, {});
	slot.surf_indices.assign (piece.num_surfaces, {});
	slot.surf_views.assign (piece.num_surfaces, {});

	double sum_p[3] {};
	size_t total_v = 0u;
	float  min_p[3] {1e30f, 1e30f, 1e30f}, max_p[3] {-1e30f, -1e30f, -1e30f};

	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
		AccumulateCutSurface (piece.surfaces[s], skin_mats12, num_bones, slot.surf_verts[s], slot.surf_indices[s],
		                      sum_p, min_p, max_p, total_v);
	AccumulateCutSurface (piece.meat_cap, skin_mats12, num_bones, slot.cap_verts, slot.cap_indices, sum_p, min_p,
	                      max_p, total_v);
	if (total_v == 0u)
		return false;

	for (int a = 0; a < 3; a++)
	{
		out_com_qu[a] = static_cast<float> (sum_p[a] / static_cast<double> (total_v));
		out_he_qu[a] = std::max (2.0f, 0.5f * (max_p[a] - min_p[a]));
	}

	out_hull_m.clear ();
	const size_t step = std::max<size_t> (1u, total_v / QR_CUT_MAX_HULL_POINTS);
	size_t       cursor = 0u;
	for (uint32_t s = 0u; s < piece.num_surfaces; s++)
		CenterAndSampleSurface (out_com_qu, step, slot.surf_verts[s], slot.surf_indices[s], slot.surf_views[s],
		                        out_hull_m, cursor);
	CenterAndSampleSurface (out_com_qu, step, slot.cap_verts, slot.cap_indices, slot.cap_view, out_hull_m, cursor);
	return true;
}

void ApplyInitialChunkVelocity (JPH::BodyInterface &bi, const JPH::BodyID &bid, const ChunkSpawnReq &req,
                                const float com_qu[3], uint64_t seq)
{
	const qr_ragdoll_impulse_t zero_imp {};
	const qr_ragdoll_impulse_t &imp = req.imp ? *req.imp : zero_imp;
	JPH::Vec3                   dir (com_qu[0] - imp.hit_pos_qu[0], com_qu[1] - imp.hit_pos_qu[1],
	                                 com_qu[2] - imp.hit_pos_qu[2]);
	if (dir.LengthSq () < 1e-4f)
		dir = JPH::Vec3 (std::cos (static_cast<float> (seq) * 1.7f), std::sin (static_cast<float> (seq) * 2.3f), 0.5f);
	dir = dir.Normalized ();

	float lin_speed_qu = std::clamp (210.0f + imp.damage * 2.1f, 220.0f, 580.0f) * std::clamp (req.impulse_scale, 0.25f, 3.0f);
	float lift_qu = 135.0f + static_cast<float> ((seq * 37u) % 105u);
	float spin_rate = 4.5f + static_cast<float> ((seq * 19u) % 60u) * 0.11f;
	if (req.is_weapon_prop)
	{
		if (imp.is_explosion)
		{
			lin_speed_qu = std::clamp (120.0f + imp.damage * 1.1f, 120.0f, 320.0f);
			lift_qu = 75.0f + static_cast<float> ((seq * 23u) % 45u);
			spin_rate = 3.2f + static_cast<float> ((seq * 17u) % 30u) * 0.08f;
		}
		else
		{
			lin_speed_qu = 38.0f * std::clamp (req.impulse_scale, 0.5f, 1.5f);
			lift_qu = 22.0f + static_cast<float> ((seq * 13u) % 22u);
			spin_rate = 1.6f + static_cast<float> ((seq * 11u) % 25u) * 0.05f;
		}
	}

	JPH::Vec3 vel_m = dir * (lin_speed_qu * QR_PHYSICS_METERS_PER_QU);
	vel_m.SetZ (vel_m.GetZ () + lift_qu * QR_PHYSICS_METERS_PER_QU);
	if (req.base_vel_qu)
	{
		vel_m += JPH::Vec3 (req.base_vel_qu[0] * QR_PHYSICS_METERS_PER_QU,
		                    req.base_vel_qu[1] * QR_PHYSICS_METERS_PER_QU,
		                    req.base_vel_qu[2] * QR_PHYSICS_METERS_PER_QU);
	}

	const JPH::Vec3 spin_axis = dir.Cross (JPH::Vec3::sAxisZ ()).NormalizedOr (JPH::Vec3::sAxisX ());
	const JPH::Vec3 ang_vel = spin_axis * spin_rate + JPH::Vec3 (0.0f, 0.0f, (seq & 1u) ? 2.0f : -2.0f);
	bi.SetLinearAndAngularVelocity (bid, vel_m, ang_vel);
}

void EnforceMaxChunkLimit (int max_chunks)
{
	const uint32_t limit = static_cast<uint32_t> (std::clamp (max_chunks, 1, QR_MAX_ACTIVE_CHUNKS));
	while (ChunksInternal_CountActive (nullptr) > limit)
	{
		ChunkSlot *victim = nullptr;
		for (auto &s : g_chunks)
		{
			if (!s.active)
				continue;
			if (!victim || (s.sleeping && !victim->sleeping) ||
			    (s.sleeping == victim->sleeping && s.spawn_seq < victim->spawn_seq))
				victim = &s;
		}
		if (!victim)
			break;
		RetireChunkSlot (*victim);
	}
}

} // namespace

void ChunksInternal_ClearAll ()
{
	for (auto &s : g_chunks)
	{
		if (s.active)
			RetireChunkSlot (s);
	}
	g_chunk_seq = 1u;
}

void ChunksInternal_ApplyLiquidForces (float dt)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;
	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	const float         damp = std::exp (-3.8f * dt);
	const JPH::Vec3     buoyancy (0.0f, 0.0f, 12.0f * dt);

	for (const auto &s : g_chunks)
	{
		if (!s.active || !s.in_liquid || s.sleeping || s.body_id.IsInvalid ())
			continue;
		if (!bi.IsActive (s.body_id))
			continue;
		bi.SetLinearAndAngularVelocity (s.body_id, bi.GetLinearVelocity (s.body_id) * damp + buoyancy,
		                                bi.GetAngularVelocity (s.body_id) * damp);
	}
}

uint32_t ChunksInternal_CountActive (uint32_t *out_sleeping)
{
	uint32_t active = 0u, sleep = 0u;
	for (const auto &s : g_chunks)
	{
		if (!s.active)
			continue;
		active++;
		if (s.sleeping)
			sleep++;
	}
	if (out_sleeping)
		*out_sleeping = sleep;
	return active;
}

void ChunksInternal_ApplyBlast (const float pos_qu[3], float radius_qu, float damage)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !pos_qu || radius_qu <= 1.0f)
		return;

	const JPH::Vec3 org_m (pos_qu[0] * QR_PHYSICS_METERS_PER_QU, pos_qu[1] * QR_PHYSICS_METERS_PER_QU,
	                       pos_qu[2] * QR_PHYSICS_METERS_PER_QU);
	const float     rad_m = radius_qu * QR_PHYSICS_METERS_PER_QU;
	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();

	for (auto &s : g_chunks)
	{
		if (!s.active || s.body_id.IsInvalid ())
			continue;
		const JPH::Vec3 p_m (bi.GetPosition (s.body_id));
		JPH::Vec3       dir = p_m - org_m;
		const float     dist = dir.Length ();
		if (dist > rad_m)
			continue;
		dir = (dist > 1e-4f) ? (dir / dist) : JPH::Vec3::sAxisZ ();
		dir.SetZ (dir.GetZ () + 0.45f);
		dir = dir.Normalized ();
		const float falloff = 1.0f - (dist / rad_m);
		const float dv = std::clamp (2.0f + 0.04f * damage, 2.5f, 8.5f) * falloff;
		bi.ActivateBody (s.body_id);
		bi.AddImpulse (s.body_id, dir * (5.5f * dv));
		bi.AddAngularImpulse (s.body_id, dir.Cross (JPH::Vec3::sAxisZ ()).NormalizedOr (JPH::Vec3::sAxisX ()) * (0.4f * dv));
		s.sleeping = false;
		s.synced_at_rest = false;
	}
}

int ChunksInternal_SpawnPiece (const ChunkSpawnReq &req)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !req.piece || !req.skin_mats12 || req.num_bones == 0u)
		return 0;

	ChunkSlot *slot = AllocateChunkSlot ();
	if (!slot)
		return 0;

	float                  com_qu[3] {}, he_qu[3] {};
	std::vector<JPH::Vec3> hull_pts_m;
	if (!ComputePosedChunkGeometry (*req.piece, req.skin_mats12, req.num_bones, *slot, com_qu, he_qu, hull_pts_m))
	{
		RetireChunkSlot (*slot);
		return 0;
	}

	JPH::RefConst<JPH::Shape> shape = BuildChunkShape (hull_pts_m, he_qu);
	if (!shape)
	{
		RetireChunkSlot (*slot);
		return 0;
	}

	const JPH::RVec3 start_m (com_qu[0] * QR_PHYSICS_METERS_PER_QU, com_qu[1] * QR_PHYSICS_METERS_PER_QU,
	                          com_qu[2] * QR_PHYSICS_METERS_PER_QU);
	JPH::BodyCreationSettings bcs (shape, start_m, JPH::Quat::sIdentity (), JPH::EMotionType::Dynamic, Layers::CHUNKS);
	bcs.mMotionQuality = JPH::EMotionQuality::LinearCast;
	bcs.mFriction = 0.65f;
	bcs.mRestitution = 0.22f;
	bcs.mLinearDamping = 0.25f;
	bcs.mAngularDamping = 0.35f;
	bcs.mAllowSleeping = true;
	bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
	bcs.mMassPropertiesOverride.mMass = std::clamp (req.mass_kg, 1.2f, 35.0f);

	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	slot->body_id = bi.CreateAndAddBody (bcs, JPH::EActivation::Activate);
	if (slot->body_id.IsInvalid ())
	{
		RetireChunkSlot (*slot);
		return 0;
	}

	slot->active = true;
	slot->is_weapon_prop = req.is_weapon_prop;
	slot->model_key = req.model_key;
	slot->skinnum = req.skinnum;
	slot->age_sec = 0.0;
	slot->sleeping = false;
	slot->synced_at_rest = false;
	slot->in_liquid = 0;
	slot->cluster = 0;
	slot->spawn_seq = g_chunk_seq++;
	slot->curr_pos_qu[0] = com_qu[0];
	slot->curr_pos_qu[1] = com_qu[1];
	slot->curr_pos_qu[2] = com_qu[2];

	ApplyInitialChunkVelocity (bi, slot->body_id, req, com_qu, slot->spawn_seq);
	UpdateChunkTransformFromJolt (*slot, bi);
	slot->prev_pos_qu[0] = slot->curr_pos_qu[0];
	slot->prev_pos_qu[1] = slot->curr_pos_qu[1];
	slot->prev_pos_qu[2] = slot->curr_pos_qu[2];
	return 1;
}

} // namespace qr_phys

extern "C" {

int QR_PhysicsCore_SpawnDismemberedChunks (const qr_ragdoll_spawn_desc_t *desc)
{
	using namespace qr_phys;
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !desc || !desc->rig || !desc->surfaces || desc->num_surfaces == 0u)
		return 0;

	const qr_rig_t    &rig = *desc->rig;
	std::vector<float> world_mats (static_cast<size_t> (rig.num_bones) * 12u, 0.0f);
	std::vector<float> skin_mats (static_cast<size_t> (rig.num_bones) * 12u, 0.0f);
	RagdollInternal_EvalPoseSkinMats (rig, desc->pose1, desc->pose2, desc->blend, desc->curr_entity_mat12,
	                                  world_mats.data (), skin_mats.data ());

	const float dt = std::clamp (desc->entity_dt > 1e-4f ? desc->entity_dt : 0.05f, 0.016f, 0.1f);
	const float base_vel_qu[3] = {
		((desc->curr_entity_mat12[3] - desc->prev_entity_mat12[3]) / dt) * 0.45f,
		((desc->curr_entity_mat12[7] - desc->prev_entity_mat12[7]) / dt) * 0.45f,
		((desc->curr_entity_mat12[11] - desc->prev_entity_mat12[11]) / dt) * 0.45f,
	};

	qr_cut_mesh_in_t cin {};
	cin.rig = desc->rig;
	cin.template_verts = desc->template_verts;
	cin.num_template_verts = desc->num_template_verts;
	cin.surfaces = desc->surfaces;
	cin.num_surfaces = desc->num_surfaces;
	for (int k = 0; k < 4; k++)
		cin.meat_uv_box[k] = desc->meat_uv_box[k];

	qr_cut_piece_t init {};
	if (!QR_MeshCut_BuildInitialPiece (&cin, &init))
		return 0;

	int                                            spawned = 0;
	std::array<qr_cut_piece_t, 4>                  weapons {};
	int                                            body_mod = 0;
	const int w_count = QR_MeshCut_ExtractDetachedWeapons (desc->rig, &init, weapons.data (), 4u, &body_mod);
	for (int i = 0; i < w_count; i++)
	{
		const ChunkSpawnReq wreq {&weapons[i], skin_mats.data (), rig.num_bones, desc->model_key, desc->skinnum,
		                          4.5f,        base_vel_qu,       &desc->impulse, desc->impulse_scale, true};
		spawned += ChunksInternal_SpawnPiece (wreq);
	}
	QR_MeshCut_FreePieces (weapons.data (), static_cast<uint32_t> (w_count));

	std::array<qr_cut_piece_t, QR_CUT_MAX_PIECES> pieces {};
	const int count = QR_MeshCut_DismemberPiece (desc->rig, &init, desc->meat_uv_box, pieces.data (), QR_CUT_MAX_PIECES);
	QR_MeshCut_FreePiece (&init);
	const float mass_each = std::max (2.0f, desc->total_mass_kg / std::max (1, count));
	for (int i = 0; i < count; i++)
	{
		const ChunkSpawnReq req {&pieces[i], skin_mats.data (), rig.num_bones, desc->model_key, desc->skinnum,
		                         mass_each,  base_vel_qu,      &desc->impulse, desc->impulse_scale, false};
		spawned += ChunksInternal_SpawnPiece (req);
	}
	QR_MeshCut_FreePieces (pieces.data (), static_cast<uint32_t> (count));
	return spawned;
}

void QR_PhysicsCore_UpdateChunks (float dt, int max_chunks)
{
	using namespace qr_phys;
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;

	EnforceMaxChunkLimit (max_chunks);
	const JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	for (auto &s : g_chunks)
	{
		if (!s.active || s.body_id.IsInvalid ())
			continue;
		if (dt > 0.0f)
			s.age_sec += static_cast<double> (dt);
		if (s.age_sec > kChunkMaxAgeSec)
		{
			RetireChunkSlot (s);
			continue;
		}
		const bool awake = bi.IsActive (s.body_id);
		s.sleeping = !awake;
		if (!awake && s.synced_at_rest)
			continue;
		UpdateChunkTransformFromJolt (s, bi);
		s.synced_at_rest = !awake;
	}
}

int QR_PhysicsCore_GetChunkRender (uint32_t slot_idx, qr_chunk_render_t *out_render)
{
	using namespace qr_phys;
	if (slot_idx >= QR_MAX_ACTIVE_CHUNKS || !out_render)
		return 0;
	const ChunkSlot &s = g_chunks[slot_idx];
	if (!s.active)
	{
		*out_render = {};
		return 0;
	}

	out_render->active = 1;
	out_render->slot_id = slot_idx;
	out_render->model_key = s.model_key;
	out_render->skinnum = s.skinnum;
	out_render->transform = s.render_transform;
	for (int k = 0; k < 3; k++)
	{
		out_render->prev_pos_qu[k] = s.prev_pos_qu[k];
		out_render->curr_pos_qu[k] = s.curr_pos_qu[k];
	}
	out_render->age_sec = s.age_sec;
	out_render->sleeping = s.sleeping ? 1 : 0;
	out_render->cluster = s.cluster;
	out_render->num_surfaces = static_cast<uint32_t> (s.surf_views.size ());
	out_render->surfaces = s.surf_views.data ();
	out_render->meat_cap = s.cap_view;
	out_render->is_weapon_prop = s.is_weapon_prop ? 1 : 0;
	return 1;
}

void QR_PhysicsCore_SetChunkEnv (uint32_t slot_idx, int in_liquid, int cluster)
{
	using namespace qr_phys;
	if (slot_idx >= QR_MAX_ACTIVE_CHUNKS)
		return;
	ChunkSlot &s = g_chunks[slot_idx];
	if (!s.active)
		return;
	s.in_liquid = in_liquid ? 1 : 0;
	s.cluster = cluster;
}

int QR_PhysicsCore_ApplyExplosion (const float pos_qu[3], float radius_qu, float damage, int allow_dismember,
                                   int *out_retired_ents, int max_retired)
{
	using namespace qr_phys;
	if (!pos_qu || radius_qu <= 1.0f)
		return 0;

	const float mins_qu[3] = {pos_qu[0] - radius_qu, pos_qu[1] - radius_qu, pos_qu[2] - radius_qu};
	const float maxs_qu[3] = {pos_qu[0] + radius_qu, pos_qu[1] + radius_qu, pos_qu[2] + radius_qu};
	QR_PhysicsCore_WakeRagdollsInBox (mins_qu, maxs_qu);

	int retired = 0;
	ChunksInternal_ApplyBlast (pos_qu, radius_qu, damage);
	RagdollInternal_ApplyBlast (pos_qu, radius_qu, damage, allow_dismember, out_retired_ents, max_retired, &retired);
	return retired;
}

} // extern "C"
