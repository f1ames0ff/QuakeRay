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

#include <Jolt/Geometry/AABox.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>
#include <unordered_map>

namespace qr_phys
{

namespace
{

constexpr float kPiF = 3.14159265358979323846f;
constexpr float kDegToRad = kPiF / 180.0f;

class QrBroadPhaseLayerInterface final : public JPH::BroadPhaseLayerInterface
{
public:
	QrBroadPhaseLayerInterface ()
	{
		mObjectToBroadPhase[Layers::NON_MOVING] = BroadPhaseLayers::NON_MOVING;
		mObjectToBroadPhase[Layers::KINEMATIC_BRUSH] = BroadPhaseLayers::MOVING;
		mObjectToBroadPhase[Layers::RAGDOLL] = BroadPhaseLayers::MOVING;
		mObjectToBroadPhase[Layers::CHUNKS] = BroadPhaseLayers::MOVING;
	}

	JPH::uint GetNumBroadPhaseLayers () const override
	{
		return BroadPhaseLayers::NUM_LAYERS;
	}

	JPH::BroadPhaseLayer GetBroadPhaseLayer (JPH::ObjectLayer inLayer) const override
	{
		return (inLayer < Layers::NUM_LAYERS) ? mObjectToBroadPhase[inLayer] : BroadPhaseLayers::MOVING;
	}

#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
	const char *GetBroadPhaseLayerName (JPH::BroadPhaseLayer inLayer) const override
	{
		if (inLayer == BroadPhaseLayers::NON_MOVING)
			return "NON_MOVING";
		if (inLayer == BroadPhaseLayers::MOVING)
			return "MOVING";
		return "INVALID";
	}
#endif

private:
	JPH::BroadPhaseLayer mObjectToBroadPhase[Layers::NUM_LAYERS];
};

class QrObjectVsBroadPhaseLayerFilter final : public JPH::ObjectVsBroadPhaseLayerFilter
{
public:
	bool ShouldCollide (JPH::ObjectLayer inLayer1, JPH::BroadPhaseLayer inLayer2) const override
	{
		if (inLayer1 == Layers::NON_MOVING)
			return inLayer2 == BroadPhaseLayers::MOVING;
		if (inLayer1 == Layers::KINEMATIC_BRUSH)
			return inLayer2 == BroadPhaseLayers::MOVING;
		return true;
	}
};

class QrObjectLayerPairFilter final : public JPH::ObjectLayerPairFilter
{
public:
	bool ShouldCollide (JPH::ObjectLayer inObject1, JPH::ObjectLayer inObject2) const override
	{
		if (inObject1 == Layers::NON_MOVING)
			return inObject2 == Layers::RAGDOLL || inObject2 == Layers::CHUNKS;
		if (inObject1 == Layers::KINEMATIC_BRUSH)
			return inObject2 == Layers::RAGDOLL || inObject2 == Layers::CHUNKS;
		return true;
	}
};

struct KinematicBrushEntry
{
	JPH::RefConst<JPH::Shape> shape;
	JPH::BodyID               body_id;
	JPH::RVec3                last_pos = JPH::RVec3::sZero ();
	JPH::Quat                 last_rot = JPH::Quat::sIdentity ();
	uint64_t                  last_sync = 0u;
	bool                      placed = false;
};

class QrContactListener final : public JPH::ContactListener
{
public:
	void OnContactAdded (const JPH::Body &inBody1, const JPH::Body &inBody2, const JPH::ContactManifold &inManifold,
	                     JPH::ContactSettings &ioSettings) override
	{
		(void)ioSettings;
		HandleContact (inBody1, inBody2, inManifold);
	}

	void OnContactPersisted (const JPH::Body &inBody1, const JPH::Body &inBody2,
	                         const JPH::ContactManifold &inManifold, JPH::ContactSettings &ioSettings) override
	{
		(void)ioSettings;
		HandleContact (inBody1, inBody2, inManifold);
	}

private:
	static void HandleContact (const JPH::Body &inBody1, const JPH::Body &inBody2,
	                           const JPH::ContactManifold &inManifold)
	{
		if (inManifold.mPenetrationDepth <= 0.0f)
			return;

		const JPH::ObjectLayer l1 = inBody1.GetObjectLayer ();
		const JPH::ObjectLayer l2 = inBody2.GetObjectLayer ();
		const bool             rag1 = (l1 == Layers::RAGDOLL);
		const bool             rag2 = (l2 == Layers::RAGDOLL);
		if (rag1 == rag2)
			return;

		const JPH::Body       &rag_body = rag1 ? inBody1 : inBody2;
		const JPH::Body       &env_body = rag1 ? inBody2 : inBody1;
		const JPH::ObjectLayer env_layer = env_body.GetObjectLayer ();
		if (env_layer != Layers::KINEMATIC_BRUSH && env_layer != Layers::NON_MOVING)
			return;

		const int entnum = static_cast<int> (rag_body.GetUserData ());
		if (entnum <= 0)
			return;

		const JPH::Vec3 n_raw = rag2 ? inManifold.mWorldSpaceNormal : -inManifold.mWorldSpaceNormal;
		const float     n_len = n_raw.Length ();
		if (n_len <= 1e-6f)
			return;
		const JPH::Vec3 n = n_raw / n_len;

		RagdollEnvContact c;
		c.entnum = entnum;
		c.rag_body_raw = rag_body.GetID ().GetIndexAndSequenceNumber ();
		c.other_body_raw = env_body.GetID ().GetIndexAndSequenceNumber ();
		c.normal_into_rag[0] = n.GetX ();
		c.normal_into_rag[1] = n.GetY ();
		c.normal_into_rag[2] = n.GetZ ();
		c.penetration_m = inManifold.mPenetrationDepth;
		c.other_is_kinematic = (env_layer == Layers::KINEMATIC_BRUSH);
		c.other_is_moving = c.other_is_kinematic &&
		                    (env_body.GetLinearVelocity ().LengthSq () > 0.01f ||
		                     env_body.GetAngularVelocity ().LengthSq () > 0.01f);
		RagdollInternal_RecordEnvContact (c);
	}
};

QrBroadPhaseLayerInterface     g_broadphase_layers;
QrObjectVsBroadPhaseLayerFilter g_obj_vs_bp_filter;
QrObjectLayerPairFilter        g_obj_pair_filter;
QrContactListener              g_contact_listener;
PhysicsWorldState              g_world;
std::unordered_map<uint64_t, KinematicBrushEntry> g_brushes;
uint64_t                       g_brush_sync_gen = 0u;

bool IsFloatTriangleValid (const JPH::VertexList &verts, const JPH::IndexedTriangle &tri)
{
	const JPH::Vec3 a (verts[tri.mIdx[0]]);
	const JPH::Vec3 b (verts[tri.mIdx[1]]);
	const JPH::Vec3 c (verts[tri.mIdx[2]]);
	const JPH::Vec3 ab = b - a;
	const JPH::Vec3 ac = c - a;
	const JPH::Vec3 bc = c - b;
	const float     area4_sq = ab.Cross (ac).LengthSq ();
	const float     max_edge_sq = std::max ({ab.LengthSq (), ac.LengthSq (), bc.LengthSq ()});
	return (area4_sq > 1.0e-6f) && (max_edge_sq > 1.0e-6f) && (area4_sq / max_edge_sq > 1.0e-6f);
}

bool IsQuantizedTriangleValid (const JPH::VertexList &verts, const JPH::IndexedTriangle &tri,
                               const JPH::Vec3 &bounds_min, const JPH::Vec3 &compress_scale,
                               const JPH::Vec3 &decompress_scale)
{
	JPH::UVec4      q[3];
	JPH::Vec3       dec[3];
	const JPH::Vec3 half = JPH::Vec3::sReplicate (0.5f);

	for (int k = 0; k < 3; k++)
	{
		const JPH::Vec3 p (verts[tri.mIdx[k]]);
		q[k] = ((p - bounds_min) * compress_scale + half).ToInt ();
		dec[k] = bounds_min + JPH::Vec3 (q[k].ToFloat ()) * decompress_scale;
	}
	if (q[0] == q[1] || q[1] == q[2] || q[0] == q[2])
		return false;

	const JPH::Vec3 cr = (dec[1] - dec[0]).Cross (dec[2] - dec[0]);
	return cr.LengthSq () > 1.0e-8f;
}

JPH::IndexedTriangleList FilterQuantizedNonDegenerateTriangles (const JPH::VertexList &verts,
                                                                 const JPH::IndexedTriangleList &raw_tris)
{
	constexpr float kCodecMask = static_cast<float> ((1u << 21) - 1u);

	JPH::IndexedTriangleList filtered;
	filtered.reserve (raw_tris.size ());
	for (const JPH::IndexedTriangle &tri : raw_tris)
	{
		if (IsFloatTriangleValid (verts, tri))
			filtered.push_back (tri);
	}

	for (int pass = 0; pass < 2 && !filtered.empty (); pass++)
	{
		JPH::AABox bounds;
		for (const JPH::IndexedTriangle &tri : filtered)
		{
			for (uint32_t idx : tri.mIdx)
				bounds.Encapsulate (JPH::Vec3 (verts[idx]));
		}
		const JPH::Vec3 size = JPH::Vec3::sMax (bounds.GetSize (), JPH::Vec3::sReplicate (1.0e-20f));
		const JPH::Vec3 compress_scale = JPH::Vec3::sReplicate (kCodecMask) / size;
		const JPH::Vec3 decompress_scale = size / JPH::Vec3::sReplicate (kCodecMask);

		size_t write = 0u;
		for (size_t i = 0u; i < filtered.size (); i++)
		{
			if (IsQuantizedTriangleValid (verts, filtered[i], bounds.mMin, compress_scale, decompress_scale))
				filtered[write++] = filtered[i];
		}
		if (write == filtered.size ())
			break;
		filtered.resize (write);
	}
	return filtered;
}

JPH::Quat BrushAnglesToQuat (const float angles_deg[3])
{
	const float pitch = angles_deg[0] * kDegToRad;
	const float yaw = angles_deg[1] * kDegToRad;
	const float roll = angles_deg[2] * kDegToRad;

	return JPH::Quat::sRotation (JPH::Vec3::sAxisZ (), yaw) *
	       JPH::Quat::sRotation (JPH::Vec3::sAxisY (), pitch) *
	       JPH::Quat::sRotation (JPH::Vec3::sAxisX (), roll);
}

JPH::RefConst<JPH::Shape> BuildMeshShapeFromDesc (const qr_mesh_desc_t &mesh)
{
	if (!mesh.vertices_xyz || mesh.num_vertices < 3u || !mesh.indices || mesh.num_indices < 3u)
		return nullptr;

	JPH::VertexList verts;
	verts.reserve (mesh.num_vertices);
	for (uint32_t i = 0u; i < mesh.num_vertices; i++)
	{
		const float x = mesh.vertices_xyz[i * 3u + 0u] * QR_PHYSICS_METERS_PER_QU;
		const float y = mesh.vertices_xyz[i * 3u + 1u] * QR_PHYSICS_METERS_PER_QU;
		const float z = mesh.vertices_xyz[i * 3u + 2u] * QR_PHYSICS_METERS_PER_QU;
		verts.emplace_back (x, y, z);
	}

	JPH::IndexedTriangleList tris;
	tris.reserve (mesh.num_indices / 3u);
	for (uint32_t i = 0u; i + 2u < mesh.num_indices; i += 3u)
	{
		const uint32_t a = mesh.indices[i + 0u];
		const uint32_t b = mesh.indices[i + 1u];
		const uint32_t c = mesh.indices[i + 2u];
		if (a < mesh.num_vertices && b < mesh.num_vertices && c < mesh.num_vertices)
			tris.emplace_back (a, b, c, 0u);
	}

	tris = FilterQuantizedNonDegenerateTriangles (verts, tris);
	if (tris.empty ())
		return nullptr;

	JPH::MeshShapeSettings settings (std::move (verts), std::move (tris));
	settings.Sanitize ();
	if (settings.mIndexedTriangles.empty ())
		return nullptr;
	JPH::Shape::ShapeResult result = settings.Create ();
	if (result.HasError ())
		return nullptr;

	return result.Get ();
}

void DestroyWorldBody ()
{
	if (!g_world.physics_system || g_world.world_body_id.IsInvalid ())
		return;

	JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
	if (bi.IsAdded (g_world.world_body_id))
		bi.RemoveBody (g_world.world_body_id);
	bi.DestroyBody (g_world.world_body_id);
	g_world.world_body_id = JPH::BodyID ();
}

void DestroyAllKinematicBrushes ()
{
	if (g_world.physics_system)
	{
		JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
		for (auto &kv : g_brushes)
		{
			if (!kv.second.body_id.IsInvalid ())
			{
				if (bi.IsAdded (kv.second.body_id))
					bi.RemoveBody (kv.second.body_id);
				bi.DestroyBody (kv.second.body_id);
			}
		}
	}
	g_brushes.clear ();
	g_brush_sync_gen = 0u;
}

void WakeBodiesAroundBrush (const JPH::BodyID &brush_id)
{
	const JPH::BodyLockInterface &bli = g_world.physics_system->GetBodyLockInterface ();
	JPH::AABox                    world_box;
	{
		JPH::BodyLockRead lock (bli, brush_id);
		if (!lock.Succeeded ())
			return;
		world_box = lock.GetBody ().GetWorldSpaceBounds ();
	}
	world_box.ExpandBy (JPH::Vec3::sReplicate (0.25f));
	JPH::SpecifiedBroadPhaseLayerFilter bp_filter (BroadPhaseLayers::MOVING);
	class RagdollOrChunkLayerFilter final : public JPH::ObjectLayerFilter
	{
	public:
		bool ShouldCollide (JPH::ObjectLayer inLayer) const override
		{
			return inLayer == Layers::RAGDOLL || inLayer == Layers::CHUNKS;
		}
	};
	RagdollOrChunkLayerFilter obj_filter;
	g_world.physics_system->GetBodyInterface ().ActivateBodiesInAABox (world_box, bp_filter, obj_filter);
}

void ReaddCulledBrush (JPH::BodyInterface &bi, KinematicBrushEntry &entry, const JPH::RVec3 &target_pos,
                       const JPH::Quat &target_rot, uint64_t sync_gen)
{
	bi.SetPositionAndRotation (entry.body_id, target_pos, target_rot, JPH::EActivation::DontActivate);
	bi.SetLinearAndAngularVelocity (entry.body_id, JPH::Vec3::sZero (), JPH::Vec3::sZero ());
	bi.AddBody (entry.body_id, JPH::EActivation::DontActivate);
	WakeBodiesAroundBrush (entry.body_id);
	entry.last_pos = target_pos;
	entry.last_rot = target_rot;
	entry.placed = true;
	entry.last_sync = sync_gen;
}

void SyncSingleBrush (const qr_kinematic_sync_t &src, float dt, uint64_t sync_gen)
{
	JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
	KinematicBrushEntry &entry = g_brushes[src.brush_key];

	if (!entry.shape)
		entry.shape = BuildMeshShapeFromDesc (src.mesh);
	if (!entry.shape)
		return;

	const JPH::RVec3 target_pos (src.origin_qu[0] * QR_PHYSICS_METERS_PER_QU,
	                             src.origin_qu[1] * QR_PHYSICS_METERS_PER_QU,
	                             src.origin_qu[2] * QR_PHYSICS_METERS_PER_QU);
	const JPH::Quat target_rot = BrushAnglesToQuat (src.angles_deg);

	if (entry.body_id.IsInvalid ())
	{
		JPH::BodyCreationSettings bcs (entry.shape, target_pos, target_rot,
		                               JPH::EMotionType::Kinematic, Layers::KINEMATIC_BRUSH);
		bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
		bcs.mMassPropertiesOverride.mMass = 1000.0f;
		bcs.mMassPropertiesOverride.mInertia = JPH::Mat44::sIdentity ();
		bcs.mFriction = 0.7f;
		bcs.mRestitution = 0.05f;
		entry.body_id = bi.CreateAndAddBody (bcs, JPH::EActivation::DontActivate);
		entry.last_pos = target_pos;
		entry.last_rot = target_rot;
		entry.placed = true;
		entry.last_sync = sync_gen;
		return;
	}

	if (!bi.IsAdded (entry.body_id))
	{
		ReaddCulledBrush (bi, entry, target_pos, target_rot, sync_gen);
		return;
	}

	const bool moved = !entry.placed ||
	                   !entry.last_pos.IsClose (target_pos, 1e-6f) ||
	                   !entry.last_rot.IsClose (target_rot, 1e-6f);
	if (moved)
	{
		const float safe_dt = (dt > 1e-4f) ? dt : (1.0f / 60.0f);
		bi.MoveKinematic (entry.body_id, target_pos, target_rot, safe_dt);
		WakeBodiesAroundBrush (entry.body_id);
		entry.last_pos = target_pos;
		entry.last_rot = target_rot;
	}
	else if (bi.IsActive (entry.body_id))
	{
		bi.SetLinearAndAngularVelocity (entry.body_id, JPH::Vec3::sZero (), JPH::Vec3::sZero ());
	}
	entry.placed = true;
	entry.last_sync = sync_gen;
}

} // namespace

PhysicsWorldState &GetWorldState ()
{
	return g_world;
}

} // namespace qr_phys

extern "C" {

void QR_PhysicsCore_Init (void)
{
	using namespace qr_phys;
	if (g_world.initialized)
		return;

	JPH::RegisterDefaultAllocator ();
	JPH::Factory::sInstance = new JPH::Factory ();
	JPH::RegisterTypes ();

	const unsigned int hw = std::thread::hardware_concurrency ();
	const unsigned int worker_threads = std::clamp (hw > 1u ? hw - 1u : 1u, 1u, 4u);

	g_world.temp_allocator = std::make_unique<JPH::TempAllocatorImpl> (16u * 1024u * 1024u);
	g_world.job_system = std::make_unique<JPH::JobSystemThreadPool> (
		JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, static_cast<int> (worker_threads));
	g_world.physics_system = std::make_unique<JPH::PhysicsSystem> ();

	g_world.physics_system->Init (4096, 0, 4096, 4096,
	                              g_broadphase_layers, g_obj_vs_bp_filter, g_obj_pair_filter);
	g_world.physics_system->SetContactListener (&g_contact_listener);
	g_world.physics_system->SetGravity (JPH::Vec3 (0.0f, 0.0f, -20.0f));

	JPH::PhysicsSettings settings = g_world.physics_system->GetPhysicsSettings ();
	settings.mNumVelocitySteps = 10;
	settings.mNumPositionSteps = 4;
	settings.mAllowSleeping = true;
	settings.mPointVelocitySleepThreshold = 0.03f;
	settings.mTimeBeforeSleep = 0.5f;
	g_world.physics_system->SetPhysicsSettings (settings);

	g_world.time_accum = 0.0;
	g_world.initialized = true;
}

void QR_PhysicsCore_Shutdown (void)
{
	using namespace qr_phys;
	if (!g_world.initialized)
		return;

	RagdollInternal_ClearAll ();
	ChunksInternal_ClearAll ();
	DestroyAllKinematicBrushes ();
	DestroyWorldBody ();

	if (g_world.physics_system)
		g_world.physics_system->SetContactListener (nullptr);
	g_world.physics_system.reset ();
	g_world.job_system.reset ();
	g_world.temp_allocator.reset ();

	JPH::UnregisterTypes ();
	delete JPH::Factory::sInstance;
	JPH::Factory::sInstance = nullptr;
	g_world.initialized = false;
}

void QR_PhysicsCore_ClearDynamic (void)
{
	using namespace qr_phys;
	if (!g_world.initialized)
		return;

	RagdollInternal_ClearAll ();
	ChunksInternal_ClearAll ();
	DestroyAllKinematicBrushes ();
	g_world.time_accum = 0.0;
}

void QR_PhysicsCore_SetWorldMesh (const qr_mesh_desc_t *world_mesh)
{
	using namespace qr_phys;
	if (!g_world.initialized)
		QR_PhysicsCore_Init ();

	RagdollInternal_ClearAll ();
	ChunksInternal_ClearAll ();
	DestroyAllKinematicBrushes ();
	DestroyWorldBody ();
	g_world.time_accum = 0.0;

	if (!world_mesh)
		return;

	JPH::RefConst<JPH::Shape> shape = BuildMeshShapeFromDesc (*world_mesh);
	if (!shape)
		return;

	JPH::BodyCreationSettings bcs (shape, JPH::RVec3::sZero (), JPH::Quat::sIdentity (),
	                               JPH::EMotionType::Static, Layers::NON_MOVING);
	bcs.mFriction = 0.68f;
	bcs.mRestitution = 0.08f;
	g_world.world_body_id = g_world.physics_system->GetBodyInterface ().CreateAndAddBody (
		bcs, JPH::EActivation::DontActivate);
	g_world.physics_system->OptimizeBroadPhase ();
}

void QR_PhysicsCore_SyncKinematicBrushes (const qr_kinematic_sync_t *brushes, uint32_t count, float dt)
{
	using namespace qr_phys;
	if (!g_world.initialized || !g_world.physics_system)
		return;

	g_brush_sync_gen++;
	for (uint32_t i = 0u; i < count; i++)
		SyncSingleBrush (brushes[i], dt, g_brush_sync_gen);

	JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
	for (auto &kv : g_brushes)
	{
		if (kv.second.last_sync != g_brush_sync_gen && !kv.second.body_id.IsInvalid ())
		{
			if (bi.IsAdded (kv.second.body_id))
				bi.RemoveBody (kv.second.body_id);
			kv.second.placed = false;
		}
	}
}

void QR_PhysicsCore_Step (float dt)
{
	using namespace qr_phys;
	if (!g_world.initialized || !g_world.physics_system || dt <= 0.0f)
		return;

	constexpr double kFixedStep = 1.0 / 60.0;
	const double     clamped = std::clamp (static_cast<double> (dt), 0.0, 0.05);
	g_world.time_accum += clamped;

	int substeps = 0;
	while (g_world.time_accum >= kFixedStep && substeps < 4)
	{
		RagdollInternal_BeginSubstepContacts ();
		RagdollInternal_ApplyLiquidForces (static_cast<float> (kFixedStep));
		ChunksInternal_ApplyLiquidForces (static_cast<float> (kFixedStep));
		g_world.physics_system->Update (static_cast<float> (kFixedStep), 1,
		                                g_world.temp_allocator.get (), g_world.job_system.get ());
		RagdollInternal_EvaluateCrushes ();
		g_world.time_accum -= kFixedStep;
		substeps++;
	}
}

void QR_PhysicsCore_GetStats (qr_physics_stats_t *out_stats)
{
	using namespace qr_phys;
	if (!out_stats)
		return;

	std::memset (out_stats, 0, sizeof (*out_stats));
	out_stats->active_ragdolls = RagdollInternal_CountActive (&out_stats->awake_ragdolls, &out_stats->sleeping_ragdolls);
	out_stats->active_chunks = ChunksInternal_CountActive (&out_stats->sleeping_chunks);
	for (const auto &kv : g_brushes)
	{
		if (kv.second.placed)
			out_stats->kinematic_brushes++;
	}
}

uint32_t QR_PhysicsCore_CreateTestBoxBody (const float center_qu[3], const float half_extents_qu[3], float mass_kg)
{
	using namespace qr_phys;
	if (!g_world.initialized)
		QR_PhysicsCore_Init ();

	const JPH::Vec3 half_ext (std::max (0.02f, half_extents_qu[0] * QR_PHYSICS_METERS_PER_QU),
	                          std::max (0.02f, half_extents_qu[1] * QR_PHYSICS_METERS_PER_QU),
	                          std::max (0.02f, half_extents_qu[2] * QR_PHYSICS_METERS_PER_QU));
	JPH::BoxShapeSettings shape_settings (half_ext);
	shape_settings.mConvexRadius = std::min ({0.015f, half_ext.GetX () * 0.25f, half_ext.GetY () * 0.25f, half_ext.GetZ () * 0.25f});
	JPH::Shape::ShapeResult shape_res = shape_settings.Create ();
	if (shape_res.HasError ())
		return JPH::BodyID::cInvalidBodyID;

	const JPH::RVec3 pos (center_qu[0] * QR_PHYSICS_METERS_PER_QU,
	                      center_qu[1] * QR_PHYSICS_METERS_PER_QU,
	                      center_qu[2] * QR_PHYSICS_METERS_PER_QU);
	JPH::BodyCreationSettings bcs (shape_res.Get (), pos, JPH::Quat::sIdentity (),
	                               JPH::EMotionType::Dynamic, Layers::RAGDOLL);
	bcs.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
	bcs.mMassPropertiesOverride.mMass = std::max (1.0f, mass_kg);
	bcs.mFriction = 0.65f;
	bcs.mRestitution = 0.05f;
	bcs.mAllowSleeping = true;

	JPH::BodyID id = g_world.physics_system->GetBodyInterface ().CreateAndAddBody (bcs, JPH::EActivation::Activate);
	return id.GetIndexAndSequenceNumber ();
}

int QR_PhysicsCore_GetTestBodyState (uint32_t body_id, float out_pos_qu[3], int *out_is_active)
{
	using namespace qr_phys;
	JPH::BodyID id (body_id);
	if (!g_world.initialized || id.IsInvalid ())
		return 0;

	const JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
	if (!bi.IsAdded (id))
		return 0;

	const JPH::RVec3 p = bi.GetPosition (id);
	if (out_pos_qu)
	{
		out_pos_qu[0] = static_cast<float> (p.GetX ()) * QR_PHYSICS_QU_PER_METER;
		out_pos_qu[1] = static_cast<float> (p.GetY ()) * QR_PHYSICS_QU_PER_METER;
		out_pos_qu[2] = static_cast<float> (p.GetZ ()) * QR_PHYSICS_QU_PER_METER;
	}
	if (out_is_active)
		*out_is_active = bi.IsActive (id) ? 1 : 0;
	return 1;
}

void QR_PhysicsCore_DestroyTestBody (uint32_t body_id)
{
	using namespace qr_phys;
	JPH::BodyID id (body_id);
	if (!g_world.initialized || id.IsInvalid ())
		return;

	JPH::BodyInterface &bi = g_world.physics_system->GetBodyInterface ();
	if (bi.IsAdded (id))
		bi.RemoveBody (id);
	bi.DestroyBody (id);
}

} // extern "C"
