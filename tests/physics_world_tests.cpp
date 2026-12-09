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

#include "qr_physics.h"

#include <cmath>
#include <cstdint>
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

void BuildTestWorldFloorAndStep ()
{
	// Large +Z floor at z = 0 plus a raised step at x in [64, 320], z = 16
	const float verts[] = {
		-512.0f, -512.0f, 0.0f, 512.0f, -512.0f, 0.0f, 512.0f, 512.0f, 0.0f, -512.0f, 512.0f, 0.0f,
		64.0f,   -256.0f, 16.0f, 320.0f, -256.0f, 16.0f, 320.0f, 256.0f, 16.0f, 64.0f, 256.0f, 16.0f,
	};
	const uint32_t indices[] = {
		0u, 1u, 2u, 0u, 2u, 3u,
		4u, 5u, 6u, 4u, 6u, 7u,
	};
	const qr_mesh_desc_t mesh = {verts, 8u, indices, 12u};
	QR_PhysicsCore_SetWorldMesh (&mesh);
}

void TestDropAndSleep ()
{
	const float start[3] = {-128.0f, 0.0f, 64.0f};
	const float half[3] = {8.0f, 8.0f, 8.0f};
	const uint32_t body = QR_PhysicsCore_CreateTestBoxBody (start, half, 40.0f);
	Check (body != 0u, "CreateTestBoxBody succeeds");

	for (int f = 0; f < 180; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	float pos[3] = {0.0f, 0.0f, 0.0f};
	int   active = 1;
	Check (QR_PhysicsCore_GetTestBodyState (body, pos, &active) != 0, "GetTestBodyState returns resting box");
	Check (pos[2] >= 7.2f && pos[2] <= 9.0f, "Box rests cleanly on z=0 floor");
	Check (active == 0, "Box automatically goes to sleep after settling");
	QR_PhysicsCore_DestroyTestBody (body);
}

void TestKinematicLiftWakeAndDoorPush ()
{
	std::vector<float>    plat_v, door_v;
	std::vector<uint32_t> plat_i, door_i;
	BuildBoxMesh (48.0f, 48.0f, 4.0f, plat_v, plat_i);
	BuildBoxMesh (8.0f, 48.0f, 32.0f, door_v, door_i);

	const float box_pos[3] = {-200.0f, -200.0f, 16.0f};
	const float box_half[3] = {8.0f, 8.0f, 8.0f};
	const uint32_t plat_box = QR_PhysicsCore_CreateTestBoxBody (box_pos, box_half, 40.0f);

	qr_kinematic_sync_t sync[2] = {};
	sync[0].brush_key = 101ull;
	sync[0].mesh = {plat_v.data (), static_cast<uint32_t> (plat_v.size () / 3u), plat_i.data (), static_cast<uint32_t> (plat_i.size ())};
	sync[0].origin_qu[0] = -200.0f;
	sync[0].origin_qu[1] = -200.0f;
	sync[0].origin_qu[2] = 4.0f;

	sync[1].brush_key = 102ull;
	sync[1].mesh = {door_v.data (), static_cast<uint32_t> (door_v.size () / 3u), door_i.data (), static_cast<uint32_t> (door_i.size ())};
	sync[1].origin_qu[0] = 160.0f;
	sync[1].origin_qu[1] = 0.0f;
	sync[1].origin_qu[2] = 32.0f;

	const float door_box_start[3] = {190.0f, 0.0f, 24.0f};
	const uint32_t door_box = QR_PhysicsCore_CreateTestBoxBody (door_box_start, box_half, 35.0f);

	for (int f = 0; f < 150; f++)
	{
		QR_PhysicsCore_SyncKinematicBrushes (sync, 2u, 1.0f / 60.0f);
		QR_PhysicsCore_Step (1.0f / 60.0f);
	}

	float p_plat[3] = {};
	int   a_plat = 1;
	QR_PhysicsCore_GetTestBodyState (plat_box, p_plat, &a_plat);
	Check (a_plat == 0 && p_plat[2] >= 15.0f && p_plat[2] <= 17.5f, "Box settled and sleeps on stationary lift");

	// Move lift +48 QU up and push door +80 QU along +X
	for (int f = 0; f < 90; f++)
	{
		if (f < 60)
		{
			sync[0].origin_qu[2] += 0.8f;
			sync[1].origin_qu[0] += 1.33f;
		}
		QR_PhysicsCore_SyncKinematicBrushes (sync, 2u, 1.0f / 60.0f);
		QR_PhysicsCore_Step (1.0f / 60.0f);
	}

	float p_door[3] = {};
	QR_PhysicsCore_GetTestBodyState (plat_box, p_plat, &a_plat);
	QR_PhysicsCore_GetTestBodyState (door_box, p_door, nullptr);
	Check (p_plat[2] >= 60.0f, "Sleeping box wakes up and rides moving kinematic lift upward");
	Check (p_door[0] >= 225.0f, "Moving kinematic door pushes dynamic body forward along +X");

	QR_PhysicsCore_DestroyTestBody (plat_box);
	QR_PhysicsCore_DestroyTestBody (door_box);
}

void TestKinematicBrushPvsCullReentryAndClear ()
{
	std::vector<float>    verts;
	std::vector<uint32_t> indices;
	BuildBoxMesh (16.0f, 16.0f, 16.0f, verts, indices);

	qr_kinematic_sync_t sync = {};
	sync.brush_key = 201ull;
	sync.mesh = {verts.data (), static_cast<uint32_t> (verts.size () / 3u),
	             indices.data (), static_cast<uint32_t> (indices.size ())};
	sync.origin_qu[0] = 64.0f;
	sync.origin_qu[1] = 64.0f;
	sync.origin_qu[2] = 24.0f;

	QR_PhysicsCore_SyncKinematicBrushes (&sync, 1u, 1.0f / 60.0f);
	QR_PhysicsCore_Step (1.0f / 60.0f);

	// Cull brush out of PVS -> removed from broadphase
	QR_PhysicsCore_SyncKinematicBrushes (nullptr, 0u, 1.0f / 60.0f);
	QR_PhysicsCore_Step (1.0f / 60.0f);

	qr_physics_stats_t stats = {};
	QR_PhysicsCore_GetStats (&stats);
	Check (stats.kinematic_brushes == 0u, "Culled kinematic brush is unmarked as placed");

	// Re-enter PVS shifted, then move on subsequent frame (must re-add before MoveKinematic)
	sync.origin_qu[0] = 96.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&sync, 1u, 1.0f / 60.0f);
	sync.origin_qu[0] = 104.0f;
	QR_PhysicsCore_SyncKinematicBrushes (&sync, 1u, 1.0f / 60.0f);
	QR_PhysicsCore_Step (1.0f / 60.0f);

	QR_PhysicsCore_GetStats (&stats);
	Check (stats.kinematic_brushes == 1u, "Re-entering kinematic brush resumes tracking without asserting");

	// Leave brush culled and clear dynamic state (DestroyAllKinematicBrushes must skip RemoveBody if !IsAdded)
	QR_PhysicsCore_SyncKinematicBrushes (nullptr, 0u, 1.0f / 60.0f);
	QR_PhysicsCore_ClearDynamic ();
}

void TestTjunctionSliverMeshDoesNotAssertOnCollide ()
{
	// Large 4096-QU bounds to match real BSP quantization step (~0.002 QU), plus valid floor and
	// T-junction/near-collinear sliver triangles along a diagonal whose quantized coords collapse.
	const std::vector<float> verts = {
		-2048.0f, -2048.0f, 0.0f,
		 2048.0f, -2048.0f, 0.0f,
		 2048.0f,  2048.0f, 0.0f,
		-2048.0f,  2048.0f, 0.0f,
		// Diagonal edge with intermediate T-junction vertices
		0.0f,    0.0f,   8.0f,
		64.0f,   64.0f,  8.0f,
		128.0f,  128.0f, 8.0f,
		// Tiny transverse perturbation that passes float cross > 1e-12 but collapses in 21-bit codec
		64.0f + 0.002f, 64.0f - 0.002f, 8.001f,
		// Exact collinear T-junction
		32.0f,   32.0f,  8.0f,
	};
	const std::vector<uint32_t> indices = {
		0u, 1u, 2u, 0u, 2u, 3u, // Valid z=0 floor
		4u, 5u, 6u,             // Exact diagonal degenerate
		4u, 7u, 6u,             // Near-collinear sliver
		4u, 8u, 5u,             // Sub-segment collinear
	};
	const qr_mesh_desc_t mesh = {
		verts.data (), static_cast<uint32_t> (verts.size () / 3u),
		indices.data (), static_cast<uint32_t> (indices.size ()),
	};
	QR_PhysicsCore_SetWorldMesh (&mesh);

	const float    start[3] = {64.0f, 64.0f, 18.0f};
	const float    half[3] = {12.0f, 12.0f, 12.0f};
	const uint32_t body = QR_PhysicsCore_CreateTestBoxBody (start, half, 40.0f);
	Check (body != 0u, "TestTjunctionSliverMesh body created");

	for (int f = 0; f < 90; f++)
		QR_PhysicsCore_Step (1.0f / 60.0f);

	float pos[3] = {};
	Check (QR_PhysicsCore_GetTestBodyState (body, pos, nullptr) != 0,
	       "Box settles without Jolt EPA degenerate-triangle SIGTRAP");
	Check (pos[2] >= 10.5f && pos[2] <= 13.5f, "Box rests on valid floor after sliver filtering");

	QR_PhysicsCore_DestroyTestBody (body);
	BuildTestWorldFloorAndStep ();
}

void TestHighFpsKinematicLiftExactTracking ()
{
	std::vector<float>    plat_v;
	std::vector<uint32_t> plat_i;
	BuildBoxMesh (48.0f, 48.0f, 4.0f, plat_v, plat_i);

	const float    box_pos[3] = {-160.0f, -160.0f, 16.0f};
	const float    box_half[3] = {8.0f, 8.0f, 8.0f};
	const uint32_t plat_box = QR_PhysicsCore_CreateTestBoxBody (box_pos, box_half, 40.0f);
	Check (plat_box != 0u, "High-FPS lift test box created");

	qr_kinematic_sync_t sync = {};
	sync.brush_key = 301ull;
	sync.mesh = {plat_v.data (), static_cast<uint32_t> (plat_v.size () / 3u),
	             plat_i.data (), static_cast<uint32_t> (plat_i.size ())};
	sync.origin_qu[0] = -160.0f;
	sync.origin_qu[1] = -160.0f;
	sync.origin_qu[2] = 4.0f;

	QR_PhysicsCore_SyncKinematicBrushes (&sync, 1u, 1.0f / 120.0f);
	Check (QR_PhysicsCore_HasKinematicBrush (sync.brush_key) == 1,
	       "Registered kinematic brush is reported cached by HasKinematicBrush");
	sync.mesh = {};

	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_SyncKinematicBrushes (&sync, 1u, 1.0f / 120.0f);
		QR_PhysicsCore_Step (1.0f / 120.0f);
	}

	float p_plat[3] = {};
	int   a_plat = 1;
	QR_PhysicsCore_GetTestBodyState (plat_box, p_plat, &a_plat);
	Check (a_plat == 0 && p_plat[2] >= 15.0f && p_plat[2] <= 17.5f,
	       "Box settles to sleep on stationary lift at 120 FPS");

	// Rise +48 QU at 120 FPS (dt = 1/120)
	for (int f = 0; f < 120; f++)
	{
		sync.origin_qu[2] += 0.4f;
		QR_PhysicsCore_SyncKinematicBrushes (&sync, 1u, 1.0f / 120.0f);
		QR_PhysicsCore_Step (1.0f / 120.0f);
	}
	for (int f = 0; f < 240; f++)
	{
		QR_PhysicsCore_SyncKinematicBrushes (&sync, 1u, 1.0f / 120.0f);
		QR_PhysicsCore_Step (1.0f / 120.0f);
	}

	QR_PhysicsCore_GetTestBodyState (plat_box, p_plat, &a_plat);
	Check (a_plat == 0 && p_plat[2] >= 62.5f && p_plat[2] <= 66.0f,
	       "Box tracks exact raised lift height (+48 QU) at 120 FPS and sleeps again");

	// Drop -48 QU at 240 FPS (dt = 1/240)
	for (int f = 0; f < 240; f++)
	{
		sync.origin_qu[2] -= 0.2f;
		QR_PhysicsCore_SyncKinematicBrushes (&sync, 1u, 1.0f / 240.0f);
		QR_PhysicsCore_Step (1.0f / 240.0f);
	}
	for (int f = 0; f < 360; f++)
	{
		QR_PhysicsCore_SyncKinematicBrushes (&sync, 1u, 1.0f / 240.0f);
		QR_PhysicsCore_Step (1.0f / 240.0f);
	}

	QR_PhysicsCore_GetTestBodyState (plat_box, p_plat, &a_plat);
	Check (p_plat[2] >= 14.5f && p_plat[2] <= 18.0f,
	       "Box wakes up and tracks lift back down to z=16 QU at 240 FPS");

	QR_PhysicsCore_DestroyTestBody (plat_box);
	QR_PhysicsCore_SyncKinematicBrushes (nullptr, 0u, 1.0f / 60.0f);
}

} // namespace

int main ()
{
	QR_PhysicsCore_Init ();
	BuildTestWorldFloorAndStep ();

	TestDropAndSleep ();
	TestKinematicLiftWakeAndDoorPush ();
	TestKinematicBrushPvsCullReentryAndClear ();
	TestTjunctionSliverMeshDoesNotAssertOnCollide ();
	TestHighFpsKinematicLiftExactTracking ();

	QR_PhysicsCore_ClearDynamic ();
	QR_PhysicsCore_Shutdown ();

	if (g_failures > 0)
	{
		std::cerr << g_failures << " check(s) failed\n";
		return 1;
	}
	std::cout << "physics_world_tests PASSED\n";
	return 0;
}
