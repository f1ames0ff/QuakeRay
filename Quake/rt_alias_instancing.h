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

#ifndef RT_ALIAS_INSTANCING_H
#define RT_ALIAS_INSTANCING_H

#include <float.h>
#include <stdint.h>
#include <qray/qray.h>

static inline uint64_t RT_AliasHashStringFNV1a (const char *s)
{
	uint64_t h = 14695981039346656037ULL;
	if (!s)
		return h;
	for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
	{
		h ^= *p;
		h *= 1099511628211ULL;
	}
	return h;
}

static inline uint64_t RT_AliasMix64 (uint64_t x)
{
	x += 0x9e3779b97f4a7c15ULL;
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
	x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
	return x ^ (x >> 31);
}

static inline int RT_AliasResolveRigidPose (int pose1, int pose2, int frameNumPoses,
                                            double lerpStart, double clTime)
{
	if (pose1 != pose2 || pose1 < 0 || frameNumPoses != 1)
		return -1;
	if (lerpStart > 0.0 && (clTime - lerpStart) < 0.5)
		return -1;
	return pose1;
}

static inline QrGeometryPassThroughType RT_AliasResolvePassThrough (int isInvis, int isGlass, int isWatermat, int alphatest)
{
	if (isInvis || isGlass)
		return QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT;
	if (isWatermat)
		return QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
	if (alphatest)
		return QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED;
	return QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
}

static inline int RT_AliasCanInstance (int instancingEnabled, int isFirstPerson, int isViewer, int rigidPose,
                                       uint32_t geometryFlags, QrGeometryPassThroughType passThrough)
{
	return instancingEnabled != 0 &&
	       isFirstPerson == 0 &&
	       isViewer == 0 &&
	       rigidPose >= 0 &&
	       (geometryFlags & QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT) == 0 &&
	       passThrough != QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
}

static inline uint64_t RT_AliasInstancedMeshKey (const char *modelName, uint32_t surfaceIndex, int pose,
                                                 uint32_t vertexCount, uint32_t indexCount,
                                                 uint32_t geometryFlags, QrGeometryPassThroughType passThrough)
{
	const uint32_t bakedFlags = geometryFlags & (QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT |
	                                             QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT |
	                                             QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT);
	uint64_t       h = RT_AliasHashStringFNV1a (modelName);
	h = RT_AliasMix64 (h ^ ((uint64_t)surfaceIndex << 32) ^ (uint32_t)pose);
	h = RT_AliasMix64 (h ^ ((uint64_t)vertexCount << 32) ^ indexCount);
	h = RT_AliasMix64 (h ^ ((uint64_t)bakedFlags << 32) ^ (uint32_t)passThrough);
	return h != 0ULL ? h : 1ULL;
}

static inline uint64_t RT_AliasResolveInstancedMeshKey (int instancingEnabled, int isFirstPerson, int isViewer,
                                                        const char *modelName, uint32_t surfaceIndex, int rigidPose,
                                                        uint32_t vertexCount, uint32_t indexCount,
                                                        uint32_t geometryFlags, QrGeometryPassThroughType passThrough)
{
	if (!RT_AliasCanInstance (instancingEnabled, isFirstPerson, isViewer, rigidPose, geometryFlags, passThrough))
		return 0ULL;
	return RT_AliasInstancedMeshKey (modelName, surfaceIndex, rigidPose, vertexCount, indexCount, geometryFlags,
	                                 passThrough);
}

#endif
