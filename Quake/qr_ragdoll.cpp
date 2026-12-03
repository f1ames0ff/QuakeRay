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

#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/Skeleton/Skeleton.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace qr_phys
{

namespace
{

struct RagdollSlot
{
	bool                                active = false;
	int                                 entnum = -1;
	const void                         *model_key = nullptr;
	const qr_rig_t                     *rig = nullptr;
	std::unique_ptr<JPH::Ragdoll>       ragdoll;
	std::vector<QrVertex>               skinned_verts;
	QrTransform                         render_transform {};
	float                               pelvis_world_qu[3] {};
	int                                 cluster = 0;
	int                                 in_liquid = 0;
	bool                                sleeping = false;
	bool                                skinned_at_rest = false;
	int                                 crush_ticks = 0;
	uint64_t                            skin_eval_count = 0u;
	uint64_t                            spawn_seq = 0u;
	bool                                is_severed = false;
	bool                                limb_severed = false;
	uint64_t                            disabled_part_mask = 0ull;
	std::vector<int>                    part_to_body;
	qr_cut_piece_t                      severed_body {};
	std::vector<std::vector<QrVertex>>  severed_surf_verts;
	std::vector<qr_chunk_surf_render_t> severed_surf_views;
	std::vector<QrVertex>               severed_cap_verts;
	qr_chunk_surf_render_t              severed_cap_view {};
	std::vector<QrVertex>               tpl_verts;
	std::vector<qr_cut_surf_in_t>       surf_slices;
	std::vector<std::vector<uint32_t>>  surf_indices_owned;
	int                                 skinnum = 0;
	float                               meat_uv_box[4] {0.14f, 0.25f, 0.36f, 0.75f};
	float                               total_mass_kg = 75.0f;
};

std::array<RagdollSlot, QR_MAX_ACTIVE_RAGDOLLS> g_slots;
bool                                            g_dismember_enabled = true;
uint64_t                                        g_next_spawn_seq = 1u;
JPH::CollisionGroup::GroupID                    g_next_group_id = 1u;
std::mutex                                      g_contact_mutex;
std::vector<RagdollEnvContact>                  g_substep_contacts;
std::vector<qr_ragdoll_crush_t>                 g_crushed_queue;

void DestroyCachedRagdollSettings (void *ptr)
{
	delete static_cast<JPH::Ref<JPH::RagdollSettings> *> (ptr);
}

JPH::Quat QuatFromArray (const float q[4])
{
	JPH::Quat out (q[0], q[1], q[2], q[3]);
	const float len_sq = out.LengthSq ();
	return (len_sq > 1e-8f) ? out.Normalized () : JPH::Quat::sIdentity ();
}

JPH::Quat NlerpShortest (const float q1_in[4], const float q2_in[4], float t)
{
	JPH::Quat q1 = QuatFromArray (q1_in);
	JPH::Quat q2 = QuatFromArray (q2_in);
	if (q1.Dot (q2) < 0.0f)
		q2 = -q2;
	return JPH::Quat (q1.GetXYZW () * (1.0f - t) + q2.GetXYZW () * t).Normalized ();
}

void BuildOrthonormalFrame (const float t_in[3], const float p_in[3], const float t_fallback[3],
                             const float p_fallback[3], JPH::Vec3 &out_t, JPH::Vec3 &out_p)
{
	out_t = JPH::Vec3 (t_in[0], t_in[1], t_in[2]);
	if (out_t.LengthSq () <= 1e-6f)
		out_t = JPH::Vec3 (t_fallback[0], t_fallback[1], t_fallback[2]);
	out_t = (out_t.LengthSq () > 1e-6f) ? out_t.Normalized () : JPH::Vec3::sAxisZ ();

	out_p = JPH::Vec3 (p_in[0], p_in[1], p_in[2]);
	if (out_p.LengthSq () <= 1e-6f)
		out_p = JPH::Vec3 (p_fallback[0], p_fallback[1], p_fallback[2]);
	out_p -= out_t * out_t.Dot (out_p);
	out_p = (out_p.LengthSq () > 1e-6f) ? out_p.Normalized () : out_t.GetNormalizedPerpendicular ();
}

void BuildSwingTwistForPart (const qr_phys_part_t &src, float mass_scale, JPH::RagdollSettings::Part &dst)
{
	JPH::Vec3 parent_twist, parent_plane, child_twist, child_plane;
	BuildOrthonormalFrame (src.parent_twist_axis_model, src.parent_plane_axis_model,
	                       src.twist_axis_model, src.plane_axis_model, parent_twist, parent_plane);
	BuildOrthonormalFrame (src.twist_axis_model, src.plane_axis_model,
	                       src.twist_axis_model, src.plane_axis_model, child_twist, child_plane);

	auto *st = new JPH::SwingTwistConstraintSettings ();
	st->mSpace = JPH::EConstraintSpace::WorldSpace;
	const JPH::RVec3 pivot (src.pivot_model[0] * QR_PHYSICS_METERS_PER_QU,
	                        src.pivot_model[1] * QR_PHYSICS_METERS_PER_QU,
	                        src.pivot_model[2] * QR_PHYSICS_METERS_PER_QU);
	st->mPosition1 = pivot;
	st->mPosition2 = pivot;
	st->mTwistAxis1 = parent_twist;
	st->mTwistAxis2 = child_twist;
	st->mPlaneAxis1 = parent_plane;
	st->mPlaneAxis2 = child_plane;
	st->mNormalHalfConeAngle = std::clamp (src.normal_half_cone_rad, 0.05f, 1.0f);
	st->mPlaneHalfConeAngle = std::clamp (src.plane_half_cone_rad, 0.05f, 1.0f);
	st->mTwistMinAngle = std::clamp (src.twist_min_rad, -0.5f, 0.0f);
	st->mTwistMaxAngle = std::clamp (src.twist_max_rad, 0.0f, 0.5f);
	st->mMaxFrictionTorque = std::max (1.5f, src.max_friction_torque * mass_scale);
	dst.mToParent = st;
}

JPH::RefConst<JPH::Shape> BuildPartShape (const qr_phys_part_t &src)
{
	const float half_h = src.half_height * QR_PHYSICS_METERS_PER_QU;
	const float radius = std::max (0.025f, src.radius * QR_PHYSICS_METERS_PER_QU);

	JPH::Ref<JPH::ShapeSettings> inner;
	if (half_h >= 0.005f)
		inner = new JPH::CapsuleShapeSettings (half_h, radius);
	else
		inner = new JPH::SphereShapeSettings (std::max (radius, 0.03f));

	const JPH::Vec3 offset (src.shape_offset[0] * QR_PHYSICS_METERS_PER_QU,
	                        src.shape_offset[1] * QR_PHYSICS_METERS_PER_QU,
	                        src.shape_offset[2] * QR_PHYSICS_METERS_PER_QU);
	const JPH::Quat rot = QuatFromArray (src.shape_quat);
	JPH::RotatedTranslatedShapeSettings rt_settings (offset, rot, inner);
	JPH::Shape::ShapeResult             res = rt_settings.Create ();
	if (res.HasError ())
		return nullptr;
	return res.Get ();
}

JPH::Ref<JPH::RagdollSettings> BuildFilteredRagdollSettings (const qr_rig_t *rig, float total_mass_kg,
                                                            uint64_t disabled_mask, std::vector<int> &out_part_to_body)
{
	out_part_to_body.assign (rig->num_parts, -1);
	std::vector<uint32_t> kept;
	for (uint32_t p = 0u; p < rig->num_parts; p++)
	{
		if (p == 0u || (disabled_mask & (1ull << p)) == 0ull)
		{
			out_part_to_body[p] = static_cast<int> (kept.size ());
			kept.push_back (p);
		}
	}

	auto *skel = new JPH::Skeleton ();
	for (uint32_t p : kept)
	{
		const qr_bone_t &bone = rig->bones[rig->parts[p].bone_index];
		int              par_part = rig->parts[p].parent_part;
		while (par_part >= 0 && out_part_to_body[par_part] < 0)
			par_part = rig->parts[par_part].parent_part;
		skel->AddJoint (bone.name, (par_part >= 0) ? out_part_to_body[par_part] : -1);
	}
	skel->CalculateParentJointIndices ();

	JPH::Ref<JPH::RagdollSettings> settings = new JPH::RagdollSettings ();
	settings->mSkeleton = skel;
	settings->mParts.resize (kept.size ());

	std::vector<JPH::Mat44> bind_mats (kept.size ());
	const float             mass_total = std::clamp (total_mass_kg, 15.0f, 500.0f);

	for (size_t i = 0u; i < kept.size (); i++)
	{
		const qr_phys_part_t       &src = rig->parts[kept[i]];
		const qr_bone_t            &bone = rig->bones[src.bone_index];
		JPH::RagdollSettings::Part &dst = settings->mParts[i];
		JPH::RefConst<JPH::Shape>   shape = BuildPartShape (src);
		if (!shape)
			return nullptr;

		dst.SetShape (shape);
		const JPH::RVec3 pos (bone.bind_pos[0] * QR_PHYSICS_METERS_PER_QU,
		                      bone.bind_pos[1] * QR_PHYSICS_METERS_PER_QU,
		                      bone.bind_pos[2] * QR_PHYSICS_METERS_PER_QU);
		const JPH::Quat  rot = QuatFromArray (bone.bind_quat);
		dst.mPosition = pos;
		dst.mRotation = rot;
		dst.mObjectLayer = Layers::RAGDOLL;
		dst.mMotionType = JPH::EMotionType::Dynamic;
		dst.mLinearDamping = 0.45f;
		dst.mAngularDamping = 2.4f;
		dst.mFriction = 0.65f;
		dst.mRestitution = 0.08f;
		dst.mAllowSleeping = true;
		dst.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
		dst.mMassPropertiesOverride.mMass = std::max (1.2f, mass_total * src.mass_fraction);
		bind_mats[i] = JPH::Mat44::sRotationTranslation (rot, JPH::Vec3 (pos));

		if (src.parent_part >= 0 && out_part_to_body[src.parent_part] >= 0)
			BuildSwingTwistForPart (src, mass_total / 75.0f, dst);
	}

	settings->Stabilize ();
	settings->DisableParentChildCollisions (bind_mats.data (), 0.015f);
	return settings;
}

JPH::RagdollSettings *GetOrBuildSettings (qr_rig_t *rig, float total_mass_kg, std::vector<int> &out_part_to_body)
{
	if (rig->physics_cache)
	{
		out_part_to_body.resize (rig->num_parts);
		for (uint32_t p = 0u; p < rig->num_parts; p++)
			out_part_to_body[p] = static_cast<int> (p);
		return static_cast<JPH::Ref<JPH::RagdollSettings> *> (rig->physics_cache)->GetPtr ();
	}

	JPH::Ref<JPH::RagdollSettings> built = BuildFilteredRagdollSettings (rig, total_mass_kg, 0ull, out_part_to_body);
	if (!built)
		return nullptr;

	auto *holder = new JPH::Ref<JPH::RagdollSettings> (std::move (built));
	rig->physics_cache = holder;
	rig->free_physics_cache = DestroyCachedRagdollSettings;
	return holder->GetPtr ();
}

void RetireSlot (RagdollSlot &slot)
{
	if (slot.ragdoll)
	{
		slot.ragdoll->RemoveFromPhysicsSystem (true);
		slot.ragdoll.reset ();
	}
	QR_MeshCut_FreePiece (&slot.severed_body);
	slot.severed_surf_verts.clear ();
	slot.severed_surf_views.clear ();
	slot.severed_cap_verts.clear ();
	slot.severed_cap_view = {};
	slot.tpl_verts.clear ();
	slot.surf_slices.clear ();
	slot.surf_indices_owned.clear ();
	slot.part_to_body.clear ();
	slot.skinned_verts.clear ();
	slot.active = false;
	slot.is_severed = false;
	slot.limb_severed = false;
	slot.disabled_part_mask = 0ull;
	slot.entnum = -1;
	slot.model_key = nullptr;
	slot.rig = nullptr;
	slot.crush_ticks = 0;
}

RagdollSlot *FindSlotByEnt (int entnum)
{
	for (auto &slot : g_slots)
	{
		if (slot.active && slot.entnum == entnum)
			return &slot;
	}
	return nullptr;
}

RagdollSlot *AllocateRagdollSlot (int entnum)
{
	if (RagdollSlot *existing = FindSlotByEnt (entnum))
	{
		RetireSlot (*existing);
		return existing;
	}

	RagdollSlot *oldest_sleep = nullptr;
	RagdollSlot *oldest_any = &g_slots[0];
	for (auto &slot : g_slots)
	{
		if (!slot.active)
			return &slot;
		if (slot.sleeping && (!oldest_sleep || slot.spawn_seq < oldest_sleep->spawn_seq))
			oldest_sleep = &slot;
		if (slot.spawn_seq < oldest_any->spawn_seq)
			oldest_any = &slot;
	}

	RagdollSlot *victim = oldest_sleep ? oldest_sleep : oldest_any;
	RetireSlot (*victim);
	return victim;
}

void EvalInterpolatedBoneWorld (const qr_rig_t &rig, int b, int p1, int p2, float blend,
                                const float ent_mat12[12], JPH::RVec3 &out_pos_m, JPH::Quat &out_rot)
{
	const uint32_t c1 = static_cast<uint32_t> (std::clamp (p1, 0, static_cast<int> (rig.num_poses) - 1));
	const uint32_t c2 = static_cast<uint32_t> (std::clamp (p2, 0, static_cast<int> (rig.num_poses) - 1));
	const qr_pose_bone_t &pb1 = rig.anim_poses[c1 * rig.num_bones + static_cast<uint32_t> (b)];
	const qr_pose_bone_t &pb2 = rig.anim_poses[c2 * rig.num_bones + static_cast<uint32_t> (b)];

	const float     t = std::clamp (blend, 0.0f, 1.0f);
	const float     mpos[3] = {
		pb1.pos[0] + (pb2.pos[0] - pb1.pos[0]) * t,
		pb1.pos[1] + (pb2.pos[1] - pb1.pos[1]) * t,
		pb1.pos[2] + (pb2.pos[2] - pb1.pos[2]) * t,
	};
	const JPH::Quat mrot = NlerpShortest (pb1.quat, pb2.quat, t);
	float           mmat[12], mq[4] = {mrot.GetX (), mrot.GetY (), mrot.GetZ (), mrot.GetW ()};
	float           wmat[12], wpos[3], wq[4];

	QR_Rig_Mat34FromPosQuat (mpos, mq, mmat);
	QR_Rig_Mat34Mul (ent_mat12, mmat, wmat);
	QR_Rig_PosQuatFromMat34 (wmat, wpos, wq);

	out_pos_m = JPH::RVec3 (wpos[0] * QR_PHYSICS_METERS_PER_QU,
	                        wpos[1] * QR_PHYSICS_METERS_PER_QU,
	                        wpos[2] * QR_PHYSICS_METERS_PER_QU);
	out_rot = QuatFromArray (wq);
}

void ApplySpawnImpulse (JPH::BodyInterface &bi, const RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc,
                        const std::vector<JPH::Mat44> &body_mats, float total_mass_kg)
{
	if (!desc.impulse.has_impulse || desc.impulse_scale <= 0.0f)
		return;

	const qr_rig_t  &rig = *desc.rig;
	JPH::Ragdoll    *ragdoll = slot.ragdoll.get ();
	const JPH::RVec3 hit_m (desc.impulse.hit_pos_qu[0] * QR_PHYSICS_METERS_PER_QU,
	                        desc.impulse.hit_pos_qu[1] * QR_PHYSICS_METERS_PER_QU,
	                        desc.impulse.hit_pos_qu[2] * QR_PHYSICS_METERS_PER_QU);

	if (desc.impulse.is_explosion)
	{
		const float dv = std::clamp (0.9f + 0.022f * desc.impulse.damage, 1.2f, 3.6f) * desc.impulse_scale;
		const float total_j = total_mass_kg * dv;
		for (uint32_t p = 0u; p < rig.num_parts; p++)
		{
			const int bi_idx = slot.part_to_body[p];
			if (bi_idx < 0)
				continue;
			const JPH::Vec3 body_p = body_mats[static_cast<size_t> (bi_idx)].GetTranslation ();
			JPH::Vec3       dir = body_p - JPH::Vec3 (hit_m);
			const float     dist = dir.Length ();
			dir = (dist > 1e-4f) ? (dir / dist) : JPH::Vec3::sAxisZ ();
			dir.SetZ (dir.GetZ () + 0.25f);
			dir = dir.Normalized ();
			const float falloff = 1.0f / (1.0f + 0.55f * dist);
			bi.AddImpulse (ragdoll->GetBodyID (bi_idx), dir * (total_j * falloff * rig.parts[p].mass_fraction));
		}
		return;
	}

	uint32_t best_p = 0u;
	float    best_d2 = 1e30f;
	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		const int bi_idx = slot.part_to_body[p];
		if (bi_idx < 0)
			continue;
		const float d2 = (body_mats[static_cast<size_t> (bi_idx)].GetTranslation () - JPH::Vec3 (hit_m)).LengthSq ();
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best_p = p;
		}
	}

	const float dv = std::clamp (0.35f + 0.016f * desc.impulse.damage, 0.45f, 1.85f) * desc.impulse_scale;
	const float total_j = total_mass_kg * dv;
	JPH::Vec3   dir (desc.impulse.hit_dir[0], desc.impulse.hit_dir[1], desc.impulse.hit_dir[2]);
	dir = (dir.LengthSq () > 1e-6f) ? dir.Normalized () : JPH::Vec3::sAxisX ();
	dir.SetZ (dir.GetZ () + 0.08f);
	dir = dir.Normalized ();

	const float part_mass = std::max (1.2f, total_mass_kg * rig.parts[best_p].mass_fraction);
	const float local_j = std::min (0.45f * total_j, part_mass * 3.2f);
	bi.AddImpulse (ragdoll->GetBodyID (slot.part_to_body[best_p]), dir * local_j, hit_m);

	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		if (slot.part_to_body[p] >= 0)
			bi.AddImpulse (ragdoll->GetBodyID (slot.part_to_body[p]),
			               dir * (0.55f * total_j * rig.parts[p].mass_fraction));
	}
}

void ApplyInitialPoseAndVelocities (RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc, float total_mass_kg)
{
	const qr_rig_t         &rig = *desc.rig;
	const size_t            num_bodies = slot.ragdoll->GetBodyCount ();
	std::vector<JPH::Mat44> curr_mats (num_bodies);
	const float             ent_dt = std::clamp (desc.entity_dt > 1e-4f ? desc.entity_dt : 0.05f, 0.016f, 0.1f);

	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		const int bi_idx = slot.part_to_body[p];
		if (bi_idx < 0)
			continue;
		const int  b = rig.parts[p].bone_index;
		JPH::RVec3 cpos;
		JPH::Quat  crot;

		EvalInterpolatedBoneWorld (rig, b, desc.pose1, desc.pose2, desc.blend, desc.curr_entity_mat12, cpos, crot);
		curr_mats[static_cast<size_t> (bi_idx)] = JPH::Mat44::sRotationTranslation (crot, JPH::Vec3 (cpos));
	}

	JPH::Vec3 root_vel (
		(desc.curr_entity_mat12[3] - desc.prev_entity_mat12[3]) * QR_PHYSICS_METERS_PER_QU,
		(desc.curr_entity_mat12[7] - desc.prev_entity_mat12[7]) * QR_PHYSICS_METERS_PER_QU,
		(desc.curr_entity_mat12[11] - desc.prev_entity_mat12[11]) * QR_PHYSICS_METERS_PER_QU);
	root_vel = (root_vel / ent_dt) * 0.45f;
	if (root_vel.LengthSq () > 6.25f)
		root_vel = root_vel.Normalized () * 2.5f;

	slot.ragdoll->SetPose (JPH::RVec3::sZero (), curr_mats.data (), true);
	slot.ragdoll->AddToPhysicsSystem (JPH::EActivation::Activate, true);
	slot.ragdoll->ResetWarmStart ();

	JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	for (size_t i = 0u; i < num_bodies; i++)
		bi.SetLinearAndAngularVelocity (slot.ragdoll->GetBodyID (static_cast<int> (i)), root_vel, JPH::Vec3::sZero ());

	ApplySpawnImpulse (bi, slot, desc, curr_mats, total_mass_kg);
}

void SkinVertexLBS (const qr_vert_skin_t &vs, const QrVertex &tpl, const std::vector<float> &skin_mats12,
                    int cluster, QrVertex &out)
{
	float pos[3] = {0.0f, 0.0f, 0.0f};
	float nrm[3] = {0.0f, 0.0f, 0.0f};

	for (int k = 0; k < static_cast<int> (QR_RIG_MAX_WEIGHTS); k++)
	{
		const float w = vs.weight[k];
		if (w <= 0.0f)
			continue;

		const float *m = &skin_mats12[static_cast<size_t> (vs.bone_idx[k]) * 12u];
		pos[0] += w * (m[0] * vs.bind_pos[0] + m[1] * vs.bind_pos[1] + m[2] * vs.bind_pos[2] + m[3]);
		pos[1] += w * (m[4] * vs.bind_pos[0] + m[5] * vs.bind_pos[1] + m[6] * vs.bind_pos[2] + m[7]);
		pos[2] += w * (m[8] * vs.bind_pos[0] + m[9] * vs.bind_pos[1] + m[10] * vs.bind_pos[2] + m[11]);

		nrm[0] += w * (m[0] * vs.bind_normal[0] + m[1] * vs.bind_normal[1] + m[2] * vs.bind_normal[2]);
		nrm[1] += w * (m[4] * vs.bind_normal[0] + m[5] * vs.bind_normal[1] + m[6] * vs.bind_normal[2]);
		nrm[2] += w * (m[8] * vs.bind_normal[0] + m[9] * vs.bind_normal[1] + m[10] * vs.bind_normal[2]);
	}

	const float len2 = nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2];
	if (len2 > 1e-10f)
	{
		const float inv = 1.0f / std::sqrt (len2);
		nrm[0] *= inv;
		nrm[1] *= inv;
		nrm[2] *= inv;
	}
	else
	{
		nrm[0] = 0.0f;
		nrm[1] = 0.0f;
		nrm[2] = 1.0f;
	}

	out = tpl;
	out.position[0] = pos[0];
	out.position[1] = pos[1];
	out.position[2] = pos[2];
	out.normal[0] = nrm[0];
	out.normal[1] = nrm[1];
	out.normal[2] = nrm[2];
	out.cluster = (cluster > 0) ? static_cast<uint32_t> (cluster) : 0u;
}

void ExtractSlotWorldAndSkinMats (const RagdollSlot &slot, std::vector<float> &world_mats,
                                   std::vector<float> &skin_mats, float out_pelvis_qu[3], bool pelvis_relative)
{
	const qr_rig_t           &rig = *slot.rig;
	const JPH::BodyInterface &bi = GetWorldState ().physics_system->GetBodyInterface ();
	world_mats.assign (rig.num_bones * 12u, 0.0f);
	skin_mats.assign (rig.num_bones * 12u, 0.0f);

	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		const int bi_idx = slot.part_to_body[p];
		if (bi_idx < 0)
			continue;
		const JPH::RMat44 m = bi.GetWorldTransform (slot.ragdoll->GetBodyID (bi_idx));
		const JPH::RVec3  t = m.GetTranslation ();
		float            *dst = &world_mats[static_cast<size_t> (rig.parts[p].bone_index) * 12u];

		for (int c = 0; c < 3; c++)
		{
			const JPH::Vec4 col = m.GetColumn4 (c);
			dst[0 * 4 + c] = col.GetX ();
			dst[1 * 4 + c] = col.GetY ();
			dst[2 * 4 + c] = col.GetZ ();
		}
		dst[3] = static_cast<float> (t.GetX ()) * QR_PHYSICS_QU_PER_METER;
		dst[7] = static_cast<float> (t.GetY ()) * QR_PHYSICS_QU_PER_METER;
		dst[11] = static_cast<float> (t.GetZ ()) * QR_PHYSICS_QU_PER_METER;

		if (p == 0u && out_pelvis_qu)
		{
			out_pelvis_qu[0] = dst[3];
			out_pelvis_qu[1] = dst[7];
			out_pelvis_qu[2] = dst[11];
		}
	}

	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		if (slot.part_to_body[p] >= 0)
			continue;
		int par = rig.parts[p].parent_part;
		while (par >= 0 && slot.part_to_body[par] < 0)
			par = rig.parts[par].parent_part;
		const uint8_t pb = (par >= 0) ? rig.parts[par].bone_index : rig.parts[0].bone_index;
		std::memcpy (&world_mats[static_cast<size_t> (rig.parts[p].bone_index) * 12u],
		             &world_mats[static_cast<size_t> (pb) * 12u], 12u * sizeof (float));
	}

	for (uint32_t b = 0u; b < rig.num_bones; b++)
	{
		if (rig.bones[b].phys_part < 0)
		{
			const int16_t fb = rig.bones[b].follow_bone;
			QR_Rig_Mat34Mul (&world_mats[static_cast<size_t> (fb) * 12u],
			                 rig.bones[b].follow_rel_mat,
			                 &world_mats[static_cast<size_t> (b) * 12u]);
		}

		float rel_world[12];
		std::memcpy (rel_world, &world_mats[static_cast<size_t> (b) * 12u], sizeof (rel_world));
		if (pelvis_relative && out_pelvis_qu)
		{
			rel_world[3] -= out_pelvis_qu[0];
			rel_world[7] -= out_pelvis_qu[1];
			rel_world[11] -= out_pelvis_qu[2];
		}
		QR_Rig_Mat34Mul (rel_world, rig.bones[b].inv_bind_mat, &skin_mats[static_cast<size_t> (b) * 12u]);
	}
}

void UpdateSlotSkinning (RagdollSlot &slot)
{
	const qr_rig_t    &rig = *slot.rig;
	std::vector<float> world_mats, skin_mats;
	ExtractSlotWorldAndSkinMats (slot, world_mats, skin_mats, slot.pelvis_world_qu, true);

	std::memset (&slot.render_transform, 0, sizeof (slot.render_transform));
	slot.render_transform.matrix[0][0] = 1.0f;
	slot.render_transform.matrix[1][1] = 1.0f;
	slot.render_transform.matrix[2][2] = 1.0f;
	slot.render_transform.matrix[0][3] = slot.pelvis_world_qu[0];
	slot.render_transform.matrix[1][3] = slot.pelvis_world_qu[1];
	slot.render_transform.matrix[2][3] = slot.pelvis_world_qu[2];

	if (slot.is_severed)
	{
		const uint32_t cl_u = (slot.cluster > 0) ? static_cast<uint32_t> (slot.cluster) : 0u;
		for (uint32_t s = 0u; s < slot.severed_body.num_surfaces; s++)
		{
			if (slot.severed_surf_verts[s].empty ())
				continue;
			QR_MeshCut_EvalSurface (&slot.severed_body.surfaces[s], skin_mats.data (), rig.num_bones,
			                        nullptr, slot.severed_surf_verts[s].data ());
			for (QrVertex &qv : slot.severed_surf_verts[s])
				qv.cluster = cl_u;
		}
		if (!slot.severed_cap_verts.empty ())
		{
			QR_MeshCut_EvalSurface (&slot.severed_body.meat_cap, skin_mats.data (), rig.num_bones,
			                        nullptr, slot.severed_cap_verts.data ());
			for (QrVertex &qv : slot.severed_cap_verts)
				qv.cluster = cl_u;
		}
	}
	if (!slot.limb_severed && !slot.skinned_verts.empty ())
	{
		for (uint32_t v = 0u; v < rig.num_vbo_verts && v < slot.skinned_verts.size (); v++)
			SkinVertexLBS (rig.vert_skins[v], slot.skinned_verts[v], skin_mats, slot.cluster, slot.skinned_verts[v]);
	}

	slot.skin_eval_count++;
}

float ComputeMaxJointSeparationMeters (const JPH::Ragdoll &rag, const JPH::BodyInterface &bi)
{
	float        max_sep = 0.0f;
	const size_t n = rag.GetConstraintCount ();

	for (size_t i = 0u; i < n; i++)
	{
		const JPH::TwoBodyConstraint *tc = rag.GetConstraint (static_cast<int> (i));
		if (!tc || !tc->GetBody1 () || !tc->GetBody2 ())
			continue;

		const JPH::RVec3 p1 = bi.GetCenterOfMassTransform (tc->GetBody1 ()->GetID ()) *
		                      tc->GetConstraintToBody1Matrix ().GetTranslation ();
		const JPH::RVec3 p2 = bi.GetCenterOfMassTransform (tc->GetBody2 ()->GetID ()) *
		                      tc->GetConstraintToBody2Matrix ().GetTranslation ();
		const float sep = static_cast<float> ((p1 - p2).Length ());
		if (sep > max_sep)
			max_sep = sep;
	}
	return max_sep;
}

int EvaluateContactPinchDelta (const std::vector<RagdollEnvContact> &contacts, int entnum, bool &out_touches_kinematic,
                               bool &out_touches_moving, float &out_max_pen)
{
	int delta = 0;
	out_touches_kinematic = false;
	out_touches_moving = false;
	out_max_pen = 0.0f;

	for (size_t i = 0u; i < contacts.size (); i++)
	{
		const RagdollEnvContact &a = contacts[i];
		if (a.entnum != entnum)
			continue;

		if (a.other_is_kinematic)
			out_touches_kinematic = true;
		if (a.other_is_moving)
			out_touches_moving = true;
		if (a.penetration_m > out_max_pen)
			out_max_pen = a.penetration_m;

		for (size_t j = i + 1u; j < contacts.size (); j++)
		{
			const RagdollEnvContact &b = contacts[j];
			if (b.entnum != entnum || (!a.other_is_moving && !b.other_is_moving))
				continue;

			const float dot = a.normal_into_rag[0] * b.normal_into_rag[0] +
			                  a.normal_into_rag[1] * b.normal_into_rag[1] +
			                  a.normal_into_rag[2] * b.normal_into_rag[2];
			if (a.other_body_raw == b.other_body_raw && dot > -0.55f)
				continue;
			if (dot >= -0.35f)
				continue;

			const float pen_sum = a.penetration_m + b.penetration_m;
			if (pen_sum > 0.075f)
				delta = std::max (delta, 3);
			else if (pen_sum > 0.025f)
				delta = std::max (delta, 1);
		}
	}
	return delta;
}

int EvaluateSlotCrushDelta (const RagdollSlot &slot, const std::vector<RagdollEnvContact> &contacts,
                            const JPH::BodyInterface &bi)
{
	bool  touches_kinematic = false;
	bool  touches_moving = false;
	float max_pen = 0.0f;
	int   delta = EvaluateContactPinchDelta (contacts, slot.entnum, touches_kinematic, touches_moving, max_pen);

	const float max_sep = ComputeMaxJointSeparationMeters (*slot.ragdoll, bi);
	if (max_sep > 0.24f)
		delta = std::max (delta, 3);
	else if ((touches_kinematic && max_sep > 0.09f) || max_sep > 0.16f)
		delta = std::max (delta, 1);
	else if ((touches_moving && max_pen > 0.08f) || max_pen > 0.12f)
		delta = std::max (delta, 1);

	return delta;
}

void InitSeveredRenderBuffers (RagdollSlot &slot)
{
	const qr_cut_piece_t &body = slot.severed_body;
	slot.severed_surf_verts.assign (body.num_surfaces, {});
	slot.severed_surf_views.assign (body.num_surfaces, {});
	for (uint32_t s = 0u; s < body.num_surfaces; s++)
	{
		if (body.surfaces[s].num_verts > 0u && body.surfaces[s].num_indices > 0u)
		{
			slot.severed_surf_verts[s].resize (body.surfaces[s].num_verts);
			slot.severed_surf_views[s] = {
				slot.severed_surf_verts[s].data (),
				body.surfaces[s].num_verts,
				body.surfaces[s].indices,
				body.surfaces[s].num_indices,
			};
		}
	}
	if (body.meat_cap.num_verts > 0u && body.meat_cap.num_indices > 0u)
	{
		slot.severed_cap_verts.resize (body.meat_cap.num_verts);
		slot.severed_cap_view = {
			slot.severed_cap_verts.data (),
			body.meat_cap.num_verts,
			body.meat_cap.indices,
			body.meat_cap.num_indices,
		};
	}
	else
	{
		slot.severed_cap_verts.clear ();
		slot.severed_cap_view = {};
	}
}

void SaveSlotMeshMeta (RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc)
{
	slot.rig = desc.rig;
	slot.model_key = desc.model_key;
	slot.skinnum = desc.skinnum;
	slot.total_mass_kg = desc.total_mass_kg;
	const bool has_uv = (desc.meat_uv_box[2] > desc.meat_uv_box[0] && desc.meat_uv_box[3] > desc.meat_uv_box[1]);
	const float def_uv[4] = {0.14f, 0.25f, 0.36f, 0.75f};
	for (int k = 0; k < 4; k++)
		slot.meat_uv_box[k] = has_uv ? desc.meat_uv_box[k] : def_uv[k];

	slot.tpl_verts.assign (desc.template_verts, desc.template_verts + desc.num_template_verts);
	slot.surf_slices.clear ();
	slot.surf_indices_owned.clear ();
	if (!desc.surfaces || desc.num_surfaces == 0u)
		return;

	slot.surf_slices.resize (desc.num_surfaces);
	slot.surf_indices_owned.resize (desc.num_surfaces);
	for (uint32_t s = 0u; s < desc.num_surfaces; s++)
	{
		const qr_cut_surf_in_t &in_s = desc.surfaces[s];
		slot.surf_indices_owned[s].assign (in_s.local_indices, in_s.local_indices + in_s.num_indices);
		slot.surf_slices[s] = {
			in_s.first_vert,
			in_s.num_verts,
			in_s.num_indices,
			slot.surf_indices_owned[s].data (),
		};
	}
}

int PickClosestSeverablePart (const qr_rig_t &rig, const float *world_mats12, const float hit_pos_qu[3])
{
	int   best_p = -1;
	float best_d2 = 1e30f;
	for (uint32_t p = 1u; p < rig.num_parts; p++)
	{
		if (!rig.parts[p].severable)
			continue;
		const float *m = world_mats12 + static_cast<size_t> (rig.parts[p].bone_index) * 12u;
		const float  dx = m[3] - hit_pos_qu[0];
		const float  dy = m[7] - hit_pos_qu[1];
		const float  dz = m[11] - hit_pos_qu[2];
		const float  d2 = dx * dx + dy * dy + dz * dz;
		if (d2 < best_d2)
		{
			best_d2 = d2;
			best_p = static_cast<int> (p);
		}
	}
	return best_p;
}

bool TryBuildSlotCutInput (const RagdollSlot &slot, qr_cut_mesh_in_t &out_cin)
{
	if (!slot.rig || slot.tpl_verts.empty () || slot.surf_slices.empty ())
		return false;
	out_cin.rig = slot.rig;
	out_cin.template_verts = slot.tpl_verts.data ();
	out_cin.num_template_verts = static_cast<uint32_t> (slot.tpl_verts.size ());
	out_cin.surfaces = slot.surf_slices.data ();
	out_cin.num_surfaces = static_cast<uint32_t> (slot.surf_slices.size ());
	for (int k = 0; k < 4; k++)
		out_cin.meat_uv_box[k] = slot.meat_uv_box[k];
	return true;
}

struct WeaponSpawnCtx
{
	const qr_rig_t             *rig;
	const float                *skin_mats12;
	const void                 *model_key;
	int                         skinnum;
	const float                *base_vel_qu;
	const qr_ragdoll_impulse_t *imp;
	float                       impulse_scale;
};

int SpawnExtractedWeaponsForBody (const WeaponSpawnCtx &ctx, qr_cut_piece_t &io_body)
{
	std::array<qr_cut_piece_t, 4> weapons {};
	int                           body_mod = 0;
	const int w_count = QR_MeshCut_ExtractDetachedWeapons (ctx.rig, &io_body, weapons.data (), 4u, &body_mod);
	for (int i = 0; i < w_count; i++)
	{
		const ChunkSpawnReq wreq {&weapons[i], ctx.skin_mats12, ctx.rig->num_bones, ctx.model_key, ctx.skinnum,
		                          4.5f,        ctx.base_vel_qu, ctx.imp,            ctx.impulse_scale, true};
		ChunksInternal_SpawnPiece (wreq);
	}
	QR_MeshCut_FreePieces (weapons.data (), static_cast<uint32_t> (w_count));
	return body_mod;
}

void DismemberActiveSlotToChunks (RagdollSlot &slot, const qr_ragdoll_impulse_t &imp, float impulse_scale)
{
	qr_cut_mesh_in_t cin {};
	if (!TryBuildSlotCutInput (slot, cin))
		return;

	std::vector<float> world_mats, skin_mats;
	ExtractSlotWorldAndSkinMats (slot, world_mats, skin_mats, nullptr, false);

	const qr_rig_t       &rig = *slot.rig;
	const float           zero_vel[3] {};
	const qr_cut_piece_t *src_torso = nullptr;
	qr_cut_piece_t        built_body {};
	if (slot.is_severed && slot.severed_body.num_surfaces > 0u)
	{
		src_torso = &slot.severed_body;
	}
	else if (QR_MeshCut_BuildInitialPiece (&cin, &built_body))
	{
		const WeaponSpawnCtx wctx {slot.rig, skin_mats.data (), slot.model_key, slot.skinnum, zero_vel, &imp,
		                           impulse_scale};
		SpawnExtractedWeaponsForBody (wctx, built_body);
		src_torso = &built_body;
	}
	else
		return;

	std::array<qr_cut_piece_t, QR_CUT_MAX_PIECES> pieces {};
	const int count = QR_MeshCut_DismemberPiece (slot.rig, src_torso, slot.meat_uv_box, pieces.data (), QR_CUT_MAX_PIECES);
	if (src_torso == &built_body)
		QR_MeshCut_FreePiece (&built_body);
	const float mass_each = std::max (2.0f, slot.total_mass_kg / std::max (1, count));
	for (int i = 0; i < count; i++)
	{
		const ChunkSpawnReq req {&pieces[i], skin_mats.data (), rig.num_bones, slot.model_key, slot.skinnum,
		                         mass_each,  zero_vel,          &imp,          impulse_scale, false};
		ChunksInternal_SpawnPiece (req);
	}
	QR_MeshCut_FreePieces (pieces.data (), static_cast<uint32_t> (count));
}

bool CutClosestLimbFromSlotBody (RagdollSlot &slot, int target_part, const qr_ragdoll_impulse_t &imp,
                                 const std::vector<float> &skin_mats, qr_cut_piece_t &out_body, qr_cut_piece_t &out_limb)
{
	if (slot.is_severed && slot.severed_body.num_surfaces > 0u)
		return QR_MeshCut_SeverPieceByPart (slot.rig, &slot.severed_body, target_part, slot.meat_uv_box, &out_body,
		                                    &out_limb) != 0;

	qr_cut_mesh_in_t cin {};
	qr_cut_piece_t   init {};
	if (!TryBuildSlotCutInput (slot, cin) || !QR_MeshCut_BuildInitialPiece (&cin, &init))
		return false;

	const WeaponSpawnCtx wctx {slot.rig, skin_mats.data (), slot.model_key, slot.skinnum, nullptr, &imp, 1.2f};
	SpawnExtractedWeaponsForBody (wctx, init);
	const int ok = QR_MeshCut_SeverPieceByPart (slot.rig, &init, target_part, slot.meat_uv_box, &out_body, &out_limb);
	QR_MeshCut_FreePiece (&init);
	return ok != 0;
}

void SeverClosestLimbOnActiveLargeSlot (RagdollSlot &slot, const qr_ragdoll_impulse_t &imp)
{
	if (slot.limb_severed)
		return;

	const qr_rig_t    &rig = *slot.rig;
	std::vector<float> world_mats, skin_mats;
	ExtractSlotWorldAndSkinMats (slot, world_mats, skin_mats, nullptr, false);

	const int target_part = PickClosestSeverablePart (rig, world_mats.data (), imp.hit_pos_qu);
	if (target_part <= 0)
		return;

	qr_cut_piece_t body {}, limb {};
	if (!CutClosestLimbFromSlotBody (slot, target_part, imp, skin_mats, body, limb))
	{
		QR_MeshCut_FreePiece (&body);
		QR_MeshCut_FreePiece (&limb);
		return;
	}

	const ChunkSpawnReq req {&limb, skin_mats.data (), rig.num_bones, slot.model_key, slot.skinnum, 8.0f, nullptr,
	                         &imp,  1.2f, false};
	ChunksInternal_SpawnPiece (req);
	QR_MeshCut_FreePiece (&limb);

	const uint64_t new_mask = rig.parts[target_part].subtree_part_mask;
	std::vector<int> new_p2b;
	JPH::Ref<JPH::RagdollSettings> settings = BuildFilteredRagdollSettings (
		const_cast<qr_rig_t *> (slot.rig), slot.total_mass_kg, new_mask, new_p2b);
	if (!settings)
	{
		QR_MeshCut_FreePiece (&body);
		return;
	}

	PhysicsWorldState &w = GetWorldState ();
	std::unique_ptr<JPH::Ragdoll> new_rag (
		settings->CreateRagdoll (g_next_group_id++, static_cast<uint64_t> (slot.entnum), w.physics_system.get ()));
	if (!new_rag)
	{
		QR_MeshCut_FreePiece (&body);
		return;
	}

	const JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	std::vector<JPH::Mat44>   mats (new_rag->GetBodyCount ());
	for (uint32_t p = 0u; p < rig.num_parts; p++)
	{
		if (new_p2b[p] < 0 || slot.part_to_body[p] < 0)
			continue;
		const JPH::RMat44 m = bi.GetWorldTransform (slot.ragdoll->GetBodyID (slot.part_to_body[p]));
		mats[static_cast<size_t> (new_p2b[p])] = m.ToMat44 ();
	}

	slot.ragdoll->RemoveFromPhysicsSystem (true);
	slot.ragdoll = std::move (new_rag);
	slot.part_to_body = std::move (new_p2b);
	slot.disabled_part_mask = new_mask;
	slot.is_severed = true;
	slot.limb_severed = true;
	QR_MeshCut_FreePiece (&slot.severed_body);
	slot.severed_body = body;
	InitSeveredRenderBuffers (slot);

	slot.ragdoll->SetPose (JPH::RVec3::sZero (), mats.data (), true);
	slot.ragdoll->AddToPhysicsSystem (JPH::EActivation::Activate, true);
	slot.sleeping = false;
	slot.skinned_at_rest = false;
	UpdateSlotSkinning (slot);
}

} // namespace

void RagdollInternal_EvalPoseSkinMats (const qr_rig_t &rig, int p1, int p2, float blend, const float ent_mat12[12],
                                       float *out_world_mats, float *out_skin_mats)
{
	for (uint32_t b = 0u; b < rig.num_bones; b++)
	{
		JPH::RVec3 pos_m;
		JPH::Quat  rot;
		EvalInterpolatedBoneWorld (rig, static_cast<int> (b), p1, p2, blend, ent_mat12, pos_m, rot);
		const float pos_qu[3] = {
			static_cast<float> (pos_m.GetX ()) * QR_PHYSICS_QU_PER_METER,
			static_cast<float> (pos_m.GetY ()) * QR_PHYSICS_QU_PER_METER,
			static_cast<float> (pos_m.GetZ ()) * QR_PHYSICS_QU_PER_METER,
		};
		const float q[4] = {rot.GetX (), rot.GetY (), rot.GetZ (), rot.GetW ()};
		float      *wm = out_world_mats + static_cast<size_t> (b) * 12u;
		QR_Rig_Mat34FromPosQuat (pos_qu, q, wm);
		QR_Rig_Mat34Mul (wm, rig.bones[b].inv_bind_mat, out_skin_mats + static_cast<size_t> (b) * 12u);
	}
}

void RagdollInternal_ClearAll ()
{
	for (auto &slot : g_slots)
	{
		if (slot.active)
			RetireSlot (slot);
	}
	{
		std::lock_guard<std::mutex> lock (g_contact_mutex);
		g_substep_contacts.clear ();
	}
	g_crushed_queue.clear ();
	g_next_spawn_seq = 1u;
}

void RagdollInternal_BeginSubstepContacts ()
{
	std::lock_guard<std::mutex> lock (g_contact_mutex);
	g_substep_contacts.clear ();
}

void RagdollInternal_RecordEnvContact (const RagdollEnvContact &c)
{
	std::lock_guard<std::mutex> lock (g_contact_mutex);
	g_substep_contacts.push_back (c);
}

void RagdollInternal_EvaluateCrushes ()
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;

	std::vector<RagdollEnvContact> contacts;
	{
		std::lock_guard<std::mutex> lock (g_contact_mutex);
		contacts.swap (g_substep_contacts);
	}

	const JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();
	for (auto &slot : g_slots)
	{
		if (!slot.active || !slot.ragdoll || slot.sleeping)
			continue;

		const int delta = EvaluateSlotCrushDelta (slot, contacts, bi);
		if (delta > 0)
			slot.crush_ticks += delta;
		else if (slot.crush_ticks > 0)
			slot.crush_ticks--;

		if (slot.crush_ticks >= 3)
		{
			const JPH::RVec3 p = bi.GetPosition (slot.ragdoll->GetBodyID (0));
			qr_ragdoll_crush_t crush {};
			crush.entnum = slot.entnum;
			crush.pos_qu[0] = static_cast<float> (p.GetX ()) * QR_PHYSICS_QU_PER_METER;
			crush.pos_qu[1] = static_cast<float> (p.GetY ()) * QR_PHYSICS_QU_PER_METER;
			crush.pos_qu[2] = static_cast<float> (p.GetZ ()) * QR_PHYSICS_QU_PER_METER;
			if (g_dismember_enabled && !slot.surf_slices.empty ())
			{
				qr_ragdoll_impulse_t imp {};
				imp.has_impulse = 1;
				imp.is_explosion = 1;
				imp.damage = 70.0f;
				imp.hit_pos_qu[0] = crush.pos_qu[0];
				imp.hit_pos_qu[1] = crush.pos_qu[1];
				imp.hit_pos_qu[2] = crush.pos_qu[2] - 8.0f;
				DismemberActiveSlotToChunks (slot, imp, 0.85f);
			}
			g_crushed_queue.push_back (crush);
			RetireSlot (slot);
		}
	}
}

void RagdollInternal_ApplyLiquidForces (float dt)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;

	const float         damp = std::exp (-3.5f * dt);
	const JPH::Vec3     buoyancy (0.0f, 0.0f, 13.0f * dt);
	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();

	for (const auto &slot : g_slots)
	{
		if (!slot.active || !slot.ragdoll || !slot.in_liquid || slot.sleeping)
			continue;

		const size_t n = slot.ragdoll->GetBodyCount ();
		for (size_t i = 0u; i < n; i++)
		{
			const JPH::BodyID id = slot.ragdoll->GetBodyID (static_cast<int> (i));
			if (!bi.IsActive (id))
				continue;
			JPH::Vec3 v = bi.GetLinearVelocity (id) * damp + buoyancy;
			JPH::Vec3 wvel = bi.GetAngularVelocity (id) * damp;
			bi.SetLinearAndAngularVelocity (id, v, wvel);
		}
	}
}

bool TryBlastDismemberSlot (RagdollSlot &slot, const float pos_qu[3], float damage, float dist_m, float rad_m,
                           int *out_retired_ents, int max_retired, int *io_retired_count)
{
	if (damage < 55.0f || dist_m > 0.72f * rad_m || slot.surf_slices.empty ())
		return false;

	qr_ragdoll_impulse_t imp {};
	imp.has_impulse = 1;
	imp.is_explosion = 1;
	imp.damage = damage;
	for (int k = 0; k < 3; k++)
		imp.hit_pos_qu[k] = pos_qu[k];

	if (slot.total_mass_kg < 110.0f)
	{
		const int ent = slot.entnum;
		DismemberActiveSlotToChunks (slot, imp, 1.15f);
		RetireSlot (slot);
		if (out_retired_ents && io_retired_count && *io_retired_count < max_retired)
			out_retired_ents[(*io_retired_count)++] = ent;
		return true;
	}
	if (!slot.limb_severed)
		SeverClosestLimbOnActiveLargeSlot (slot, imp);
	return false;
}

void ApplyBlastImpulseToSlot (RagdollSlot &slot, JPH::BodyInterface &bi, const JPH::Vec3 &org_m,
                              const JPH::Vec3 &p_m, float dist_m, float rad_m, float damage)
{
	slot.ragdoll->Activate (true);
	slot.sleeping = false;
	slot.skinned_at_rest = false;
	JPH::Vec3 dir = p_m - org_m;
	dir = (dist_m > 1e-4f) ? (dir / dist_m) : JPH::Vec3::sAxisZ ();
	dir.SetZ (dir.GetZ () + 0.35f);
	dir = dir.Normalized ();
	const float  falloff = 1.0f - (dist_m / rad_m);
	const float  dv = std::clamp (1.6f + 0.03f * damage, 1.8f, 6.0f) * falloff;
	const size_t nb = slot.ragdoll->GetBodyCount ();
	for (size_t i = 0u; i < nb; i++)
		bi.AddImpulse (slot.ragdoll->GetBodyID (static_cast<int> (i)), dir * (8.0f * dv));
}

void RagdollInternal_ApplyBlast (const float pos_qu[3], float radius_qu, float damage, int allow_dismember,
                                 int *out_retired_ents, int max_retired, int *io_retired_count)
{
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !pos_qu || radius_qu <= 1.0f)
		return;

	const JPH::Vec3 org_m (pos_qu[0] * QR_PHYSICS_METERS_PER_QU, pos_qu[1] * QR_PHYSICS_METERS_PER_QU,
	                       pos_qu[2] * QR_PHYSICS_METERS_PER_QU);
	const float         rad_m = radius_qu * QR_PHYSICS_METERS_PER_QU;
	JPH::BodyInterface &bi = w.physics_system->GetBodyInterface ();

	for (auto &slot : g_slots)
	{
		if (!slot.active || !slot.ragdoll)
			continue;
		const JPH::Vec3 p_m (bi.GetPosition (slot.ragdoll->GetBodyID (0)));
		const float     dist_m = (p_m - org_m).Length ();
		if (dist_m > rad_m)
			continue;
		if (allow_dismember && g_dismember_enabled &&
		    TryBlastDismemberSlot (slot, pos_qu, damage, dist_m, rad_m, out_retired_ents, max_retired, io_retired_count))
			continue;
		ApplyBlastImpulseToSlot (slot, bi, org_m, p_m, dist_m, rad_m, damage);
	}
}

uint32_t RagdollInternal_CountActive (uint32_t *out_awake, uint32_t *out_sleeping)
{
	uint32_t total = 0u, awake = 0u, sleep = 0u;
	for (const auto &slot : g_slots)
	{
		if (!slot.active)
			continue;
		total++;
		if (slot.sleeping)
			sleep++;
		else
			awake++;
	}
	if (out_awake)
		*out_awake = awake;
	if (out_sleeping)
		*out_sleeping = sleep;
	return total;
}

void ComputeSpawnBaseVelQu (const qr_ragdoll_spawn_desc_t &desc, float out_vel_qu[3])
{
	const float dt = std::clamp (desc.entity_dt > 1e-4f ? desc.entity_dt : 0.05f, 0.016f, 0.1f);
	for (int a = 0; a < 3; a++)
	{
		const size_t idx = static_cast<size_t> (a) * 4u + 3u;
		out_vel_qu[a] = ((desc.curr_entity_mat12[idx] - desc.prev_entity_mat12[idx]) / dt) * 0.45f;
	}
	const float l2 = out_vel_qu[0] * out_vel_qu[0] + out_vel_qu[1] * out_vel_qu[1] + out_vel_qu[2] * out_vel_qu[2];
	const float max_qu = 2.5f * QR_PHYSICS_QU_PER_METER;
	if (l2 > max_qu * max_qu)
	{
		const float sc = max_qu / std::sqrt (l2);
		for (int a = 0; a < 3; a++)
			out_vel_qu[a] *= sc;
	}
}

void PrepareSpawnMeshState (RagdollSlot &slot, const qr_ragdoll_spawn_desc_t &desc, qr_cut_piece_t &out_body,
                            uint64_t &out_disabled_mask, bool &out_has_cut_mesh, bool &out_limb_severed)
{
	out_disabled_mask = 0ull;
	out_has_cut_mesh = false;
	out_limb_severed = false;
	out_body = {};

	qr_cut_mesh_in_t cin {};
	if (!desc.surfaces || desc.num_surfaces == 0u || !TryBuildSlotCutInput (slot, cin))
		return;

	qr_cut_piece_t init {};
	if (!QR_MeshCut_BuildInitialPiece (&cin, &init))
		return;

	const qr_rig_t    &rig = *desc.rig;
	std::vector<float> wm (rig.num_bones * 12u, 0.0f), sm (rig.num_bones * 12u, 0.0f);
	RagdollInternal_EvalPoseSkinMats (rig, desc.pose1, desc.pose2, desc.blend, desc.curr_entity_mat12, wm.data (),
	                                  sm.data ());

	float base_vel_qu[3] {};
	ComputeSpawnBaseVelQu (desc, base_vel_qu);
	const WeaponSpawnCtx wctx {desc.rig,   sm.data (),    desc.model_key, desc.skinnum,
	                           base_vel_qu, &desc.impulse, desc.impulse_scale};
	const int            body_mod = SpawnExtractedWeaponsForBody (wctx, init);

	if (desc.sever_closest_limb)
	{
		const int      best_p = PickClosestSeverablePart (rig, wm.data (), desc.impulse.hit_pos_qu);
		qr_cut_piece_t body {}, limb {};
		if (best_p > 0 && QR_MeshCut_SeverPieceByPart (desc.rig, &init, best_p, slot.meat_uv_box, &body, &limb))
		{
			const ChunkSpawnReq req {&limb, sm.data (), rig.num_bones, desc.model_key, desc.skinnum, 8.0f, base_vel_qu,
			                         &desc.impulse, desc.impulse_scale, false};
			ChunksInternal_SpawnPiece (req);
			QR_MeshCut_FreePiece (&limb);
			QR_MeshCut_FreePiece (&init);
			out_disabled_mask = rig.parts[best_p].subtree_part_mask;
			out_body = body;
			out_has_cut_mesh = true;
			out_limb_severed = true;
			return;
		}
		QR_MeshCut_FreePiece (&body);
		QR_MeshCut_FreePiece (&limb);
	}

	if (body_mod != 0)
	{
		out_body = init;
		out_has_cut_mesh = true;
	}
	else
		QR_MeshCut_FreePiece (&init);
}

} // namespace qr_phys

extern "C" {

int QR_PhysicsCore_SpawnRagdoll (const qr_ragdoll_spawn_desc_t *desc)
{
	using namespace qr_phys;
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !desc || !desc->rig || !desc->template_verts)
		return 0;
	if (desc->num_template_verts != desc->rig->num_vbo_verts)
		return 0;

	RagdollSlot *slot = AllocateRagdollSlot (desc->entnum);
	if (!slot)
		return 0;

	SaveSlotMeshMeta (*slot, *desc);
	uint64_t       disabled_mask = 0ull;
	qr_cut_piece_t severed_body {};
	bool           has_cut_mesh = false;
	bool           limb_severed = false;
	PrepareSpawnMeshState (*slot, *desc, severed_body, disabled_mask, has_cut_mesh, limb_severed);

	std::vector<int>               part_to_body;
	JPH::Ref<JPH::RagdollSettings> filtered_holder;
	JPH::RagdollSettings          *settings = nullptr;
	if (limb_severed)
	{
		filtered_holder = BuildFilteredRagdollSettings (desc->rig, desc->total_mass_kg, disabled_mask, part_to_body);
		settings = filtered_holder.GetPtr ();
	}
	else
	{
		settings = GetOrBuildSettings (desc->rig, desc->total_mass_kg, part_to_body);
	}
	if (!settings)
	{
		QR_MeshCut_FreePiece (&severed_body);
		RetireSlot (*slot);
		return 0;
	}

	std::unique_ptr<JPH::Ragdoll> rag (
		settings->CreateRagdoll (g_next_group_id++, static_cast<uint64_t> (desc->entnum), w.physics_system.get ()));
	if (!rag)
	{
		QR_MeshCut_FreePiece (&severed_body);
		RetireSlot (*slot);
		return 0;
	}

	slot->active = true;
	slot->entnum = desc->entnum;
	slot->model_key = desc->model_key;
	slot->rig = desc->rig;
	slot->ragdoll = std::move (rag);
	slot->part_to_body = std::move (part_to_body);
	slot->disabled_part_mask = disabled_mask;
	slot->is_severed = has_cut_mesh;
	slot->limb_severed = limb_severed;
	slot->severed_body = severed_body;
	if (has_cut_mesh)
		InitSeveredRenderBuffers (*slot);
	if (!limb_severed)
		slot->skinned_verts.assign (desc->template_verts, desc->template_verts + desc->num_template_verts);

	slot->cluster = 0;
	slot->in_liquid = 0;
	slot->sleeping = false;
	slot->skinned_at_rest = false;
	slot->crush_ticks = 0;
	slot->skin_eval_count = 0u;
	slot->spawn_seq = g_next_spawn_seq++;

	ApplyInitialPoseAndVelocities (*slot, *desc, desc->total_mass_kg);
	UpdateSlotSkinning (*slot);
	return 1;
}

void QR_PhysicsCore_RetireRagdoll (int entnum)
{
	using namespace qr_phys;
	if (RagdollSlot *slot = FindSlotByEnt (entnum))
		RetireSlot (*slot);
}

void QR_PhysicsCore_SetRagdollLiquid (int entnum, int in_liquid)
{
	using namespace qr_phys;
	if (RagdollSlot *slot = FindSlotByEnt (entnum))
		slot->in_liquid = in_liquid ? 1 : 0;
}

void QR_PhysicsCore_SetRagdollCluster (int entnum, int cluster)
{
	using namespace qr_phys;
	if (RagdollSlot *slot = FindSlotByEnt (entnum))
	{
		if (slot->cluster != cluster)
		{
			slot->cluster = cluster;
			if (!slot->sleeping)
				slot->skinned_at_rest = false;
		}
	}
}

static void EnforceActiveRagdollLimit (uint32_t limit)
{
	using namespace qr_phys;
	while (RagdollInternal_CountActive (nullptr, nullptr) > limit)
	{
		RagdollSlot *victim = nullptr;
		for (auto &slot : g_slots)
		{
			if (!slot.active)
				continue;
			if (!victim || (slot.sleeping && !victim->sleeping) ||
			    (slot.sleeping == victim->sleeping && slot.spawn_seq < victim->spawn_seq))
				victim = &slot;
		}
		if (!victim)
			break;
		RetireSlot (*victim);
	}
}

void QR_PhysicsCore_UpdateRagdollsSkinning (int max_active_limit)
{
	using namespace qr_phys;
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system)
		return;

	const uint32_t limit = static_cast<uint32_t> (std::clamp (max_active_limit, 1, QR_MAX_ACTIVE_RAGDOLLS));
	EnforceActiveRagdollLimit (limit);

	for (auto &slot : g_slots)
	{
		if (!slot.active || !slot.ragdoll)
			continue;

		const bool awake = slot.ragdoll->IsActive (true);
		slot.sleeping = !awake;
		if (!awake && slot.skinned_at_rest && slot.skin_eval_count > 0u)
			continue;

		UpdateSlotSkinning (slot);
		slot.skinned_at_rest = !awake;
	}
}

void QR_PhysicsCore_SetDismemberEnabled (int enabled)
{
	qr_phys::g_dismember_enabled = (enabled != 0);
}

int QR_PhysicsCore_GetRagdollRender (int entnum, const void *model_key, qr_ragdoll_render_t *out_render)
{
	using namespace qr_phys;
	const RagdollSlot *slot = FindSlotByEnt (entnum);
	if (!slot || !slot->active || slot->model_key != model_key || (!slot->is_severed && slot->skinned_verts.empty ()))
		return 0;

	if (out_render)
	{
		out_render->active = 1;
		out_render->model_key = slot->model_key;
		const bool expose_full = !slot->limb_severed && !slot->skinned_verts.empty ();
		out_render->vertices = expose_full ? slot->skinned_verts.data () : nullptr;
		out_render->num_vertices = expose_full ? static_cast<uint32_t> (slot->skinned_verts.size ()) : 0u;
		out_render->transform = slot->render_transform;
		out_render->pelvis_world_qu[0] = slot->pelvis_world_qu[0];
		out_render->pelvis_world_qu[1] = slot->pelvis_world_qu[1];
		out_render->pelvis_world_qu[2] = slot->pelvis_world_qu[2];
		out_render->cluster = slot->cluster;
		out_render->sleeping = slot->sleeping ? 1 : 0;
		out_render->is_severed = slot->is_severed ? 1 : 0;
		out_render->skin_eval_count = slot->skin_eval_count;
	}
	return 1;
}

int QR_PhysicsCore_GetSeveredRagdollSurface (int entnum, const void *model_key, uint32_t surf_idx,
                                             qr_chunk_surf_render_t *out_surf)
{
	using namespace qr_phys;
	const RagdollSlot *slot = FindSlotByEnt (entnum);
	if (!slot || !slot->active || !slot->is_severed || slot->model_key != model_key ||
	    surf_idx >= slot->severed_surf_views.size ())
		return 0;
	if (out_surf)
		*out_surf = slot->severed_surf_views[surf_idx];
	return 1;
}

int QR_PhysicsCore_GetSeveredRagdollCap (int entnum, const void *model_key, qr_chunk_surf_render_t *out_cap)
{
	using namespace qr_phys;
	const RagdollSlot *slot = FindSlotByEnt (entnum);
	if (!slot || !slot->active || !slot->is_severed || slot->model_key != model_key ||
	    slot->severed_cap_view.num_indices == 0u)
		return 0;
	if (out_cap)
		*out_cap = slot->severed_cap_view;
	return 1;
}

int QR_PhysicsCore_GetRagdollPartWorldPos (int entnum, uint32_t part_idx, float out_pos_qu[3])
{
	using namespace qr_phys;
	const RagdollSlot *slot = FindSlotByEnt (entnum);
	if (!slot || !slot->active || !slot->ragdoll || !slot->rig || part_idx >= slot->rig->num_parts)
		return 0;
	int bi_idx = slot->part_to_body[part_idx];
	if (bi_idx < 0)
		bi_idx = 0;

	const JPH::RVec3 p = GetWorldState ().physics_system->GetBodyInterface ().GetPosition (
		slot->ragdoll->GetBodyID (bi_idx));
	if (out_pos_qu)
	{
		out_pos_qu[0] = static_cast<float> (p.GetX ()) * QR_PHYSICS_QU_PER_METER;
		out_pos_qu[1] = static_cast<float> (p.GetY ()) * QR_PHYSICS_QU_PER_METER;
		out_pos_qu[2] = static_cast<float> (p.GetZ ()) * QR_PHYSICS_QU_PER_METER;
	}
	return 1;
}

void QR_PhysicsCore_WakeRagdollsInBox (const float mins_qu[3], const float maxs_qu[3])
{
	using namespace qr_phys;
	PhysicsWorldState &w = GetWorldState ();
	if (!w.initialized || !w.physics_system || !mins_qu || !maxs_qu)
		return;

	const JPH::AABox box (JPH::Vec3 (mins_qu[0] * QR_PHYSICS_METERS_PER_QU,
	                                 mins_qu[1] * QR_PHYSICS_METERS_PER_QU,
	                                 mins_qu[2] * QR_PHYSICS_METERS_PER_QU),
	                      JPH::Vec3 (maxs_qu[0] * QR_PHYSICS_METERS_PER_QU,
	                                 maxs_qu[1] * QR_PHYSICS_METERS_PER_QU,
	                                 maxs_qu[2] * QR_PHYSICS_METERS_PER_QU));
	JPH::SpecifiedBroadPhaseLayerFilter bp (BroadPhaseLayers::MOVING);
	class RagdollOrChunkLayerFilter final : public JPH::ObjectLayerFilter
	{
	public:
		bool ShouldCollide (JPH::ObjectLayer inLayer) const override
		{
			return inLayer == Layers::RAGDOLL || inLayer == Layers::CHUNKS;
		}
	};
	RagdollOrChunkLayerFilter obj;
	w.physics_system->GetBodyInterface ().ActivateBodiesInAABox (box, bp, obj);
}

int QR_PhysicsCore_PopCrushedRagdoll (qr_ragdoll_crush_t *out_crush)
{
	using namespace qr_phys;
	if (g_crushed_queue.empty ())
		return 0;

	const qr_ragdoll_crush_t front = g_crushed_queue.front ();
	g_crushed_queue.erase (g_crushed_queue.begin ());
	if (out_crush)
		*out_crush = front;
	return 1;
}

} // extern "C"
