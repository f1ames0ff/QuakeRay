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

#include <stdio.h>
#include <stdint.h>

#include "rt_alias_instancing.h"

#define STR_HELPER(x) #x
#define STR(x) STR_HELPER(x)
#define REQUIRE(cond) \
	do { \
		if (!(cond)) \
		{ \
			fputs("FAIL line " STR(__LINE__) ": " #cond "\n", stderr); \
			return 1; \
		} \
	} while (0)

int main(void)
{
	/* Rigid pose resolution: only non-interpolating single-pose frames settled >= 0.5s or freshly spawned (lerpStart == 0) */
	REQUIRE(RT_AliasResolveRigidPose(3, 3, 1, 0.0, 1.0) == 3);
	REQUIRE(RT_AliasResolveRigidPose(3, 3, 1, 10.0, 10.5) == 3);
	REQUIRE(RT_AliasResolveRigidPose(3, 7, 1, 0.0, 1.0) == -1);
	REQUIRE(RT_AliasResolveRigidPose(3, 7, 1, 10.0, 10.0) == -1);
	REQUIRE(RT_AliasResolveRigidPose(3, 7, 1, 10.0, 10.1) == -1);
	REQUIRE(RT_AliasResolveRigidPose(3, 3, 4, 0.0, 1.0) == -1);
	REQUIRE(RT_AliasResolveRigidPose(3, 3, 1, 10.0, 10.2) == -1);
	REQUIRE(RT_AliasResolveRigidPose(-1, -1, 1, 0.0, 1.0) == -1);

	/* Pass-through mapping */
	REQUIRE(RT_AliasResolvePassThrough(1, 0, 0, 0) == QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT);
	REQUIRE(RT_AliasResolvePassThrough(0, 1, 0, 0) == QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT);
	REQUIRE(RT_AliasResolvePassThrough(0, 0, 1, 0) == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT);
	REQUIRE(RT_AliasResolvePassThrough(0, 0, 0, 1) == QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED);
	REQUIRE(RT_AliasResolvePassThrough(0, 0, 0, 0) == QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE);

	/* Key uniqueness & baked vs non-baked flags */
	const uint64_t baseKey = RT_AliasInstancedMeshKey(
		"progs/pot1.mdl", 0u, 2, 128u, 360u, QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
		QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE);
	REQUIRE(baseKey != 0ULL);

	const uint64_t sameBakedKey = RT_AliasInstancedMeshKey(
		"progs/pot1.mdl", 0u, 2, 128u, 360u,
		QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT | QR_GEOMETRY_UPLOAD_ALPHA_TRANSMISSION_BIT,
		QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE);
	REQUIRE(sameBakedKey == baseKey);

	REQUIRE(RT_AliasInstancedMeshKey("progs/pot2.mdl", 0u, 2, 128u, 360u,
		QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE) != baseKey);
	REQUIRE(RT_AliasInstancedMeshKey("progs/pot1.mdl", 1u, 2, 128u, 360u,
		QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE) != baseKey);
	REQUIRE(RT_AliasInstancedMeshKey("progs/pot1.mdl", 0u, 4, 128u, 360u,
		QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE) != baseKey);
	REQUIRE(RT_AliasInstancedMeshKey("progs/pot1.mdl", 0u, 2, 130u, 360u,
		QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE) != baseKey);
	REQUIRE(RT_AliasInstancedMeshKey("progs/pot1.mdl", 0u, 2, 128u, 366u,
		QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE) != baseKey);
	REQUIRE(RT_AliasInstancedMeshKey("progs/pot1.mdl", 0u, 2, 128u, 360u,
		QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE) != baseKey);
	REQUIRE(RT_AliasInstancedMeshKey("progs/pot1.mdl", 0u, 2, 128u, 360u,
		QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT, QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED) != baseKey);

	/* Eligibility & combined resolver */
	{
		const rt_alias_instance_query_t q = {1, 0, 0, "progs/pot1.mdl", 0u, 2, 128u, 360u,
		                                     QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
		                                     QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE};
		REQUIRE(RT_AliasResolveInstancedMeshKey(&q) == baseKey);
	}
	{
		const rt_alias_instance_query_t q = {0, 0, 0, "progs/pot1.mdl", 0u, 2, 128u, 360u,
		                                     QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
		                                     QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE};
		REQUIRE(RT_AliasResolveInstancedMeshKey(&q) == 0ULL);
	}
	{
		const rt_alias_instance_query_t q = {1, 1, 0, "progs/pot1.mdl", 0u, 2, 128u, 360u,
		                                     QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
		                                     QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE};
		REQUIRE(RT_AliasResolveInstancedMeshKey(&q) == 0ULL);
	}
	{
		const rt_alias_instance_query_t q = {1, 0, 1, "progs/pot1.mdl", 0u, 2, 128u, 360u,
		                                     QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
		                                     QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE};
		REQUIRE(RT_AliasResolveInstancedMeshKey(&q) == 0ULL);
	}
	{
		const rt_alias_instance_query_t q = {1, 0, 0, "progs/pot1.mdl", 0u, -1, 128u, 360u,
		                                     QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
		                                     QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE};
		REQUIRE(RT_AliasResolveInstancedMeshKey(&q) == 0ULL);
	}
	{
		const rt_alias_instance_query_t q = {1, 0, 0, "progs/pot1.mdl", 0u, 2, 128u, 360u,
		                                     QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT,
		                                     QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE};
		REQUIRE(RT_AliasResolveInstancedMeshKey(&q) == 0ULL);
	}
	{
		const rt_alias_instance_query_t q = {1, 0, 0, "progs/pot1.mdl", 0u, 2, 128u, 360u,
		                                     0u, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT};
		REQUIRE(RT_AliasResolveInstancedMeshKey(&q) == 0ULL);
	}
	REQUIRE(RT_AliasResolveInstancedMeshKey(NULL) == 0ULL);

	/* Frozen physics chunk instanced mesh key contract */
	{
		QrGeometryUploadInfo info = {
			.flags = 0u,
			.geomType = QR_GEOMETRY_TYPE_DYNAMIC,
			.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
			.vertexCount = 64u,
			.indexCount = 144u,
		};
		const uint64_t chunkKey = RT_PhysicsChunkInstancedMeshKey(1, 7u, 0u, &info);
		REQUIRE(chunkKey != 0ULL);
		REQUIRE(RT_PhysicsChunkInstancedMeshKey(1, 7u, 0u, &info) == chunkKey);
		REQUIRE(RT_PhysicsChunkInstancedMeshKey(0, 7u, 0u, &info) == 0ULL);
		REQUIRE(RT_PhysicsChunkInstancedMeshKey(1, 0u, 0u, &info) == 0ULL);
		REQUIRE(RT_PhysicsChunkInstancedMeshKey(1, 7u, 0u, NULL) == 0ULL);

		/* Different frozen slot or surface tag / meat cap produces a distinct key */
		REQUIRE(RT_PhysicsChunkInstancedMeshKey(1, 8u, 0u, &info) != chunkKey);
		REQUIRE(RT_PhysicsChunkInstancedMeshKey(1, 7u, 1u, &info) != chunkKey);
		REQUIRE(chunkKey != baseKey);

		QrGeometryUploadInfo capInfo = info;
		capInfo.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
		const uint64_t capKey = RT_PhysicsChunkInstancedMeshKey(1, 7u, 0xFEu, &capInfo);
		REQUIRE(capKey != 0ULL && capKey != chunkKey);

		/* Non-baked runtime flags do not perturb key */
		QrGeometryUploadInfo alphaMaskInfo = info;
		alphaMaskInfo.flags = QR_GEOMETRY_UPLOAD_ALPHA_TRANSMISSION_BIT;
		REQUIRE(RT_PhysicsChunkInstancedMeshKey(1, 7u, 0u, &alphaMaskInfo) == chunkKey);

		/* Ineligible uploads reject caching (return 0) */
		QrGeometryUploadInfo badStatic = info;
		badStatic.geomType = QR_GEOMETRY_TYPE_STATIC;
		REQUIRE(RT_PhysicsChunkInstancedMeshKey(1, 7u, 0u, &badStatic) == 0ULL);

		QrGeometryUploadInfo badUv = info;
		badUv.flags = QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT;
		REQUIRE(RT_PhysicsChunkInstancedMeshKey(1, 7u, 0u, &badUv) == 0ULL);

		QrGeometryUploadInfo badWater = info;
		badWater.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
		REQUIRE(RT_PhysicsChunkInstancedMeshKey(1, 7u, 0u, &badWater) == 0ULL);
	}

	puts("rt_alias_instancing_tests PASSED");
	return 0;
}
