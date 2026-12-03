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

#ifndef QR_PHYSICS_INTERNAL_HPP
#define QR_PHYSICS_INTERNAL_HPP

#include "qr_physics.h"

#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayer.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <memory>

namespace qr_phys
{

namespace Layers
{
static constexpr JPH::ObjectLayer NON_MOVING = 0;
static constexpr JPH::ObjectLayer KINEMATIC_BRUSH = 1;
static constexpr JPH::ObjectLayer RAGDOLL = 2;
static constexpr JPH::ObjectLayer CHUNKS = 3; /* Phase 2 dismembered chunk layer */
static constexpr JPH::ObjectLayer NUM_LAYERS = 4;
} // namespace Layers

namespace BroadPhaseLayers
{
static constexpr JPH::BroadPhaseLayer NON_MOVING (0);
static constexpr JPH::BroadPhaseLayer MOVING (1);
static constexpr JPH::uint NUM_LAYERS = 2;
} // namespace BroadPhaseLayers

struct PhysicsWorldState
{
	bool                               initialized = false;
	std::unique_ptr<JPH::TempAllocatorImpl> temp_allocator;
	std::unique_ptr<JPH::JobSystemThreadPool> job_system;
	std::unique_ptr<JPH::PhysicsSystem> physics_system;
	JPH::BodyID                        world_body_id;
	double                             time_accum = 0.0;
};

struct RagdollEnvContact
{
	int      entnum = -1;
	uint32_t rag_body_raw = 0u;
	uint32_t other_body_raw = 0u;
	float    normal_into_rag[3] {};
	float    penetration_m = 0.0f;
	bool     other_is_kinematic = false;
	bool     other_is_moving = false;
};

PhysicsWorldState &GetWorldState ();
void               RagdollInternal_ClearAll ();
void               RagdollInternal_ApplyLiquidForces (float dt);
uint32_t           RagdollInternal_CountActive (uint32_t *out_awake, uint32_t *out_sleeping);
void               RagdollInternal_BeginSubstepContacts ();
void               RagdollInternal_RecordEnvContact (const RagdollEnvContact &c);
void               RagdollInternal_EvaluateCrushes ();
void               RagdollInternal_ApplyBlast (const float pos_qu[3], float radius_qu, float damage,
                                               int allow_dismember, int *out_retired_ents, int max_retired,
                                               int *io_retired_count);
void               RagdollInternal_EvalPoseSkinMats (const qr_rig_t &rig, int p1, int p2, float blend,
                                                     const float ent_mat12[12], float *out_world_mats,
                                                     float *out_skin_mats);

struct ChunkSpawnReq
{
	const qr_cut_piece_t       *piece = nullptr;
	const float                *skin_mats12 = nullptr;
	uint32_t                    num_bones = 0u;
	const void                 *model_key = nullptr;
	int                         skinnum = 0;
	float                       mass_kg = 5.0f;
	const float                *base_vel_qu = nullptr;
	const qr_ragdoll_impulse_t *imp = nullptr;
	float                       impulse_scale = 1.0f;
	bool                        is_weapon_prop = false;
};

void               ChunksInternal_ClearAll ();
void               ChunksInternal_ApplyLiquidForces (float dt);
uint32_t           ChunksInternal_CountActive (uint32_t *out_sleeping);
void               ChunksInternal_ApplyBlast (const float pos_qu[3], float radius_qu, float damage);
int                ChunksInternal_SpawnPiece (const ChunkSpawnReq &req);

} // namespace qr_phys

#endif // QR_PHYSICS_INTERNAL_HPP
