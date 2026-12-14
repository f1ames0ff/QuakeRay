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

#ifndef R_PINNED_NAILS_MATH_H
#define R_PINNED_NAILS_MATH_H

#include <stddef.h>
#include <stdint.h>
#include <qray/qray.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
	float minRawX;
	float maxRawX;
	float scale[3];
	float scaleOrigin[3];
} pinned_spike_bounds_t;

typedef struct
{
	float hitPos[3];
	float forwardDir[3];
	float rollRadians;
	float embedFrac;
	float lengthScale;
} pinned_spike_pose_t;

typedef struct
{
	uint32_t triIndex;
	uint32_t i0;
	uint32_t i1;
	uint32_t i2;
	float    bary[3];
	float    hitPos[3];
	float    distance;
	int      directHit;
} pinned_tri_hit_t;

typedef struct
{
	float impactOrg[3];
	float rayDir[3];
	float rayHalfSpan;
	float maxSnapDist;
} pinned_ray_query_t;

void PinnedNail_BuildSpikeTransform (const pinned_spike_bounds_t *bounds, const pinned_spike_pose_t *pose,
                                     QrTransform *outTransform);

void PinnedNail_EncodeTriangleHit (const float v0[3], const float v1[3], const float v2[3], const float rayDir[3],
                                   float outLocalDir[3]);

void PinnedNail_EvalTriangleHit (const float v0[3], const float v1[3], const float v2[3], const float bary[3],
                                 const float localDir[3], float outWorldPos[3], float outWorldDir[3]);

void PinnedNail_EvalTriangleFrame (const float v0[3], const float v1[3], const float v2[3], const float bary[3],
                                   const float localDir[3], uint32_t rot90, float outWorldPos[3],
                                   float outWorldDir[3], float outNormal[3], float outTangent[3]);

int PinnedNail_TraceTriangles (const float *worldVertsXYZ, uint32_t vertCount, const uint32_t *indices,
                               uint32_t indexCount, const pinned_ray_query_t *query, pinned_tri_hit_t *outHit);

void PinnedNail_WorldToBrushLocal (const float entOrigin[3], const float entAngles[3], const float worldPos[3],
                                   const float worldDir[3], float outLocalPos[3], float outLocalDir[3]);

void PinnedNail_BrushLocalToWorld (const float entOrigin[3], const float entAngles[3], const float localPos[3],
                                   const float localDir[3], float outWorldPos[3], float outWorldDir[3]);

typedef struct
{
	uint32_t i0;
	uint32_t i1;
	uint32_t i2;
	float    bary[3];
	float    localDir[3];
} pinned_ragdoll_ref_t;

static inline int PinnedNail_EvalRagdollFrame (const pinned_ragdoll_ref_t *ref, uint32_t numVerts,
                                                const QrVertex *ragVerts, const QrTransform *ragTransform,
                                                uint32_t rot90, float outWorldPos[3], float outWorldDir[3],
                                                float outNormal[3], float outTangent[3])
{
	if (ref == NULL || ragVerts == NULL || ragTransform == NULL || numVerts == 0u)
		return 0;

	const uint32_t triIdx[3] = {ref->i0, ref->i1, ref->i2};
	float          triWorld[3][3];
	for (int v = 0; v < 3; v++)
	{
		const uint32_t vi = triIdx[v];
		if (vi >= numVerts)
			return 0;
		for (int r = 0; r < 3; r++)
		{
			triWorld[v][r] = ragTransform->matrix[r][0] * ragVerts[vi].position[0] +
			                 ragTransform->matrix[r][1] * ragVerts[vi].position[1] +
			                 ragTransform->matrix[r][2] * ragVerts[vi].position[2] +
			                 ragTransform->matrix[r][3];
		}
	}
	PinnedNail_EvalTriangleFrame (triWorld[0], triWorld[1], triWorld[2], ref->bary, ref->localDir, rot90, outWorldPos,
	                              outWorldDir, outNormal, outTangent);
	return 1;
}

static inline int PinnedNail_EvalRagdollPose (const pinned_ragdoll_ref_t *ref, uint32_t numVerts,
                                              const QrVertex *ragVerts, const QrTransform *ragTransform,
                                              float outWorldPos[3], float outWorldDir[3])
{
	return PinnedNail_EvalRagdollFrame (ref, numVerts, ragVerts, ragTransform, 0u, outWorldPos, outWorldDir, NULL, NULL);
}

#ifdef __cplusplus
}
#endif

#endif /* R_PINNED_NAILS_MATH_H */
