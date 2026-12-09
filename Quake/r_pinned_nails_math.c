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

#include "r_pinned_nails_math.h"

#include <math.h>
#include <stddef.h>

static const float kPinnedPiF = 3.14159265358979323846f;

static float ClampFloat (float x, float lo, float hi)
{
	if (x < lo)
		return lo;
	return (x > hi) ? hi : x;
}

static void Copy3 (const float src[3], float dst[3])
{
	dst[0] = src[0];
	dst[1] = src[1];
	dst[2] = src[2];
}

static void Sub3 (const float a[3], const float b[3], float out[3])
{
	out[0] = a[0] - b[0];
	out[1] = a[1] - b[1];
	out[2] = a[2] - b[2];
}

static float Dot3 (const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void Cross3 (const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static float Normalize3OrFallback (const float in[3], float out[3], const float fallback[3])
{
	const float lenSq = Dot3 (in, in);
	if (lenSq <= 1e-12f)
	{
		Copy3 (fallback, out);
		return 0.0f;
	}

	const float len = sqrtf (lenSq);
	out[0] = in[0] / len;
	out[1] = in[1] / len;
	out[2] = in[2] / len;
	return len;
}

static void BuildOrthonormalAxes (const float axisF[3], float outR[3], float outU[3])
{
	static const float kFallbackR[3] = {0.0f, 1.0f, 0.0f};
	float              refUp[3] = {0.0f, 0.0f, 1.0f};

	if (fabsf (axisF[2]) >= 0.92f)
	{
		refUp[0] = 1.0f;
		refUp[2] = 0.0f;
	}

	float rawR[3];
	Cross3 (refUp, axisF, rawR);
	Normalize3OrFallback (rawR, outR, kFallbackR);
	Cross3 (axisF, outR, outU);
}

void PinnedNail_BuildSpikeTransform (const pinned_spike_bounds_t *bounds, const pinned_spike_pose_t *pose,
                                     QrTransform *outTransform)
{
	static const float kFallbackF[3] = {1.0f, 0.0f, 0.0f};
	float              axisF[3], baseR[3], baseU[3], axisR[3], axisU[3];

	if (bounds == NULL || pose == NULL || outTransform == NULL)
		return;

	Normalize3OrFallback (pose->forwardDir, axisF, kFallbackF);
	BuildOrthonormalAxes (axisF, baseR, baseU);

	const float cosRoll = cosf (pose->rollRadians);
	const float sinRoll = sinf (pose->rollRadians);
	for (int r = 0; r < 3; r++)
	{
		axisR[r] = baseR[r] * cosRoll + baseU[r] * sinRoll;
		axisU[r] = -baseR[r] * sinRoll + baseU[r] * cosRoll;
	}

	const float lenScale = (pose->lengthScale > 0.02f) ? pose->lengthScale : 0.02f;
	const float thickScale = 0.35f + 0.65f * lenScale;

	const float x0 = (bounds->scaleOrigin[0] + bounds->scale[0] * bounds->minRawX) * lenScale;
	const float x1 = (bounds->scaleOrigin[0] + bounds->scale[0] * bounds->maxRawX) * lenScale;
	const float xMin = (x0 < x1) ? x0 : x1;
	const float xMax = (x0 > x1) ? x0 : x1;
	const float spikeLen = xMax - xMin;
	const float buriedLen = ClampFloat (pose->embedFrac, 0.0f, 1.0f) * spikeLen;
	const float originShift = buriedLen - xMax;

	for (int r = 0; r < 3; r++)
	{
		const float originWorld = pose->hitPos[r] + originShift * axisF[r];
		outTransform->matrix[r][0] = axisF[r] * (bounds->scale[0] * lenScale);
		outTransform->matrix[r][1] = axisR[r] * (bounds->scale[1] * thickScale);
		outTransform->matrix[r][2] = axisU[r] * (bounds->scale[2] * thickScale);
		outTransform->matrix[r][3] = originWorld +
		                             axisF[r] * (bounds->scaleOrigin[0] * lenScale) +
		                             axisR[r] * (bounds->scaleOrigin[1] * thickScale) +
		                             axisU[r] * (bounds->scaleOrigin[2] * thickScale);
	}
}

static void BuildTriangleFrame (const float v0[3], const float v1[3], const float v2[3],
                                float outT[3], float outB[3], float outN[3])
{
	static const float kFallbackT[3] = {1.0f, 0.0f, 0.0f};
	static const float kFallbackN[3] = {0.0f, 0.0f, 1.0f};
	float              e01[3], e02[3], rawN[3], rawB[3], degR[3], degU[3];

	Sub3 (v1, v0, e01);
	Sub3 (v2, v0, e02);
	Normalize3OrFallback (e01, outT, kFallbackT);
	Cross3 (e01, e02, rawN);
	if (Normalize3OrFallback (rawN, outN, kFallbackN) <= 1e-6f)
	{
		BuildOrthonormalAxes (outT, degR, degU);
		Copy3 (degU, outN);
	}

	Cross3 (outN, outT, rawB);
	Normalize3OrFallback (rawB, outB, outT);
}

void PinnedNail_EncodeTriangleHit (const float v0[3], const float v1[3], const float v2[3], const float rayDir[3],
                                   float outLocalDir[3])
{
	float frameT[3], frameB[3], frameN[3], unitRay[3], inNormal[3], blended[3], penDir[3];

	if (v0 == NULL || v1 == NULL || v2 == NULL || rayDir == NULL || outLocalDir == NULL)
		return;

	BuildTriangleFrame (v0, v1, v2, frameT, frameB, frameN);
	const float flip = (Dot3 (frameN, rayDir) > 0.0f) ? 1.0f : -1.0f;
	for (int k = 0; k < 3; k++)
		inNormal[k] = frameN[k] * flip;

	Normalize3OrFallback (rayDir, unitRay, inNormal);
	for (int k = 0; k < 3; k++)
		blended[k] = unitRay[k] * 0.78f + inNormal[k] * 0.22f;

	Normalize3OrFallback (blended, penDir, inNormal);
	outLocalDir[0] = Dot3 (penDir, frameT);
	outLocalDir[1] = Dot3 (penDir, frameB);
	outLocalDir[2] = Dot3 (penDir, frameN);
}

typedef struct
{
	float t[3];
	float b[3];
	float n[3];
} tri_eval_basis_t;

static void WriteTriangleNormalAndTangent (const tri_eval_basis_t *basis, const float unitDir[3],
                                           uint32_t rot90, float outNormal[3], float outTangent[3])
{
	if (outNormal != NULL)
	{
		const float flip = (Dot3 (basis->n, unitDir) > 0.0f) ? -1.0f : 1.0f;
		for (int k = 0; k < 3; k++)
			outNormal[k] = basis->n[k] * flip;
	}

	if (outTangent != NULL)
	{
		const uint32_t q = rot90 & 3u;
		const float    sign = (q <= 1u) ? 1.0f : -1.0f;
		const float   *axis = (q & 1u) ? basis->b : basis->t;
		for (int k = 0; k < 3; k++)
			outTangent[k] = axis[k] * sign;
	}
}

void PinnedNail_EvalTriangleFrame (const float v0[3], const float v1[3], const float v2[3], const float bary[3],
                                   const float localDir[3], uint32_t rot90, float outWorldPos[3],
                                   float outWorldDir[3], float outNormal[3], float outTangent[3])
{
	tri_eval_basis_t basis;
	float            combined[3], unitDir[3];

	if (v0 == NULL || v1 == NULL || v2 == NULL || bary == NULL || localDir == NULL ||
	    outWorldPos == NULL || outWorldDir == NULL)
		return;

	for (int k = 0; k < 3; k++)
		outWorldPos[k] = bary[0] * v0[k] + bary[1] * v1[k] + bary[2] * v2[k];

	BuildTriangleFrame (v0, v1, v2, basis.t, basis.b, basis.n);
	for (int k = 0; k < 3; k++)
		combined[k] = localDir[0] * basis.t[k] + localDir[1] * basis.b[k] + localDir[2] * basis.n[k];

	Normalize3OrFallback (combined, unitDir, basis.t);
	Copy3 (unitDir, outWorldDir);
	WriteTriangleNormalAndTangent (&basis, unitDir, rot90, outNormal, outTangent);
}

void PinnedNail_EvalTriangleHit (const float v0[3], const float v1[3], const float v2[3], const float bary[3],
                                 const float localDir[3], float outWorldPos[3], float outWorldDir[3])
{
	PinnedNail_EvalTriangleFrame (v0, v1, v2, bary, localDir, 0u, outWorldPos, outWorldDir, NULL, NULL);
}

static int IntersectSegmentTriangle (const float orig[3], const float dir[3], float maxT,
                                     const float v0[3], const float v1[3], const float v2[3],
                                     float *outT, float outBary[3])
{
	float e1[3], e2[3], pvec[3], tvec[3], qvec[3];

	Sub3 (v1, v0, e1);
	Sub3 (v2, v0, e2);
	Cross3 (dir, e2, pvec);
	const float det = Dot3 (e1, pvec);
	if (fabsf (det) < 1e-7f)
		return 0;

	const float invDet = 1.0f / det;
	Sub3 (orig, v0, tvec);
	const float coordU = Dot3 (tvec, pvec) * invDet;
	if (coordU < -1e-4f || coordU > 1.0001f)
		return 0;

	Cross3 (tvec, e1, qvec);
	const float coordV = Dot3 (dir, qvec) * invDet;
	if (coordV < -1e-4f || coordU + coordV > 1.0001f)
		return 0;

	const float hitT = Dot3 (e2, qvec) * invDet;
	if (hitT < 0.0f || hitT > maxT)
		return 0;

	float w1 = (coordU > 0.0f) ? coordU : 0.0f;
	float w2 = (coordV > 0.0f) ? coordV : 0.0f;
	if (w1 + w2 > 1.0f)
	{
		const float invSum = 1.0f / (w1 + w2);
		w1 *= invSum;
		w2 *= invSum;
	}
	outBary[0] = 1.0f - w1 - w2;
	outBary[1] = w1;
	outBary[2] = w2;
	*outT = hitT;
	return 1;
}

static void MakeBaryResult (float w1, float w2, const float a[3], const float b[3], const float c[3],
                            float outBary[3], float outPt[3])
{
	const float w0 = 1.0f - w1 - w2;
	outBary[0] = w0;
	outBary[1] = w1;
	outBary[2] = w2;
	for (int k = 0; k < 3; k++)
		outPt[k] = w0 * a[k] + w1 * b[k] + w2 * c[k];
}

typedef struct
{
	float d1;
	float d2;
	float d3;
	float d4;
	float d5;
	float d6;
} tri_voronoi_dots_t;

static void ComputeTriVoronoiDots (const float pt[3], const float a[3], const float b[3], const float c[3],
                                   tri_voronoi_dots_t *outDots)
{
	float ab[3], ac[3], ap[3], bp[3], cp[3];

	Sub3 (b, a, ab);
	Sub3 (c, a, ac);
	Sub3 (pt, a, ap);
	Sub3 (pt, b, bp);
	Sub3 (pt, c, cp);
	outDots->d1 = Dot3 (ab, ap);
	outDots->d2 = Dot3 (ac, ap);
	outDots->d3 = Dot3 (ab, bp);
	outDots->d4 = Dot3 (ac, bp);
	outDots->d5 = Dot3 (ab, cp);
	outDots->d6 = Dot3 (ac, cp);
}

static int TryClosestTriVertex (const tri_voronoi_dots_t *q, const float a[3], const float b[3], const float c[3],
                                float outPt[3], float outBary[3])
{
	if (q->d1 <= 0.0f && q->d2 <= 0.0f)
	{
		MakeBaryResult (0.0f, 0.0f, a, b, c, outBary, outPt);
		return 1;
	}
	if (q->d3 >= 0.0f && q->d4 <= q->d3)
	{
		MakeBaryResult (1.0f, 0.0f, a, b, c, outBary, outPt);
		return 1;
	}
	if (q->d6 >= 0.0f && q->d5 <= q->d6)
	{
		MakeBaryResult (0.0f, 1.0f, a, b, c, outBary, outPt);
		return 1;
	}
	return 0;
}

static int ComputeEdgeRatio (float crossVal, float dStart, float dEndNeg, float *outW)
{
	if (crossVal <= 0.0f && dStart >= 0.0f && dEndNeg >= 0.0f && (dStart + dEndNeg) > 1e-12f)
	{
		*outW = dStart / (dStart + dEndNeg);
		return 1;
	}
	return 0;
}

static void ClosestPointOnTriangle (const float pt[3], const float a[3], const float b[3], const float c[3],
                                    float outPt[3], float outBary[3])
{
	tri_voronoi_dots_t q;
	ComputeTriVoronoiDots (pt, a, b, c, &q);

	if (TryClosestTriVertex (&q, a, b, c, outPt, outBary))
		return;

	float       edgeW = 0.0f;
	const float vc = q.d1 * q.d4 - q.d3 * q.d2;
	if (ComputeEdgeRatio (vc, q.d1, -q.d3, &edgeW))
	{
		MakeBaryResult (edgeW, 0.0f, a, b, c, outBary, outPt);
		return;
	}

	const float vb = q.d5 * q.d2 - q.d1 * q.d6;
	if (ComputeEdgeRatio (vb, q.d2, -q.d6, &edgeW))
	{
		MakeBaryResult (0.0f, edgeW, a, b, c, outBary, outPt);
		return;
	}

	const float va = q.d3 * q.d6 - q.d5 * q.d4;
	if (ComputeEdgeRatio (va, q.d4 - q.d3, q.d5 - q.d6, &edgeW))
	{
		MakeBaryResult (1.0f - edgeW, edgeW, a, b, c, outBary, outPt);
		return;
	}

	const float sum = va + vb + vc;
	if (fabsf (sum) <= 1e-12f)
	{
		MakeBaryResult (1.0f / 3.0f, 1.0f / 3.0f, a, b, c, outBary, outPt);
		return;
	}
	const float denom = 1.0f / sum;
	MakeBaryResult (vb * denom, vc * denom, a, b, c, outBary, outPt);
}

static int FindBestRayHit (const float *worldVertsXYZ, uint32_t vertCount, const uint32_t *indices,
                           uint32_t indexCount, const pinned_ray_query_t *query, pinned_tri_hit_t *outHit)
{
	static const float kFallbackDir[3] = {1.0f, 0.0f, 0.0f};
	float              unitDir[3], rayOrig[3];
	const float        halfSpan = (query->rayHalfSpan > 0.0f) ? query->rayHalfSpan : 1.0f;

	if (Normalize3OrFallback (query->rayDir, unitDir, kFallbackDir) <= 1e-5f)
		return 0;

	for (int k = 0; k < 3; k++)
		rayOrig[k] = query->impactOrg[k] - halfSpan * unitDir[k];

	float bestT = 2.0f * halfSpan + 1.0f;
	int   found = 0;

	for (uint32_t idx = 0u; idx + 2u < indexCount; idx += 3u)
	{
		const uint32_t i0 = indices[idx + 0u];
		const uint32_t i1 = indices[idx + 1u];
		const uint32_t i2 = indices[idx + 2u];
		if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount)
			continue;

		float hitT = 0.0f;
		float bary[3];
		if (!IntersectSegmentTriangle (rayOrig, unitDir, 2.0f * halfSpan, &worldVertsXYZ[(size_t)i0 * 3u],
		                               &worldVertsXYZ[(size_t)i1 * 3u], &worldVertsXYZ[(size_t)i2 * 3u], &hitT, bary))
			continue;

		if (hitT < bestT)
		{
			bestT = hitT;
			outHit->triIndex = idx / 3u;
			outHit->i0 = i0;
			outHit->i1 = i1;
			outHit->i2 = i2;
			Copy3 (bary, outHit->bary);
			for (int k = 0; k < 3; k++)
				outHit->hitPos[k] = rayOrig[k] + hitT * unitDir[k];
			outHit->distance = fabsf (hitT - halfSpan);
			outHit->directHit = 1;
			found = 1;
		}
	}

	return found;
}

static int FindBestSnapHit (const float *worldVertsXYZ, uint32_t vertCount, const uint32_t *indices,
                            uint32_t indexCount, const pinned_ray_query_t *query, pinned_tri_hit_t *outHit)
{
	float bestDist = (query->maxSnapDist > 0.0f) ? query->maxSnapDist : 0.0f;
	int   found = 0;

	for (uint32_t idx = 0u; idx + 2u < indexCount; idx += 3u)
	{
		const uint32_t i0 = indices[idx + 0u];
		const uint32_t i1 = indices[idx + 1u];
		const uint32_t i2 = indices[idx + 2u];
		if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount)
			continue;

		const float *v0 = &worldVertsXYZ[(size_t)i0 * 3u];
		const float *v1 = &worldVertsXYZ[(size_t)i1 * 3u];
		const float *v2 = &worldVertsXYZ[(size_t)i2 * 3u];
		float        pt[3], bary[3], delta[3];

		ClosestPointOnTriangle (query->impactOrg, v0, v1, v2, pt, bary);
		Sub3 (query->impactOrg, pt, delta);
		const float dist = sqrtf (Dot3 (delta, delta));
		if (dist <= bestDist)
		{
			bestDist = dist;
			outHit->triIndex = idx / 3u;
			outHit->i0 = i0;
			outHit->i1 = i1;
			outHit->i2 = i2;
			for (int k = 0; k < 3; k++)
				outHit->bary[k] = 0.05f + 0.85f * bary[k];
			for (int k = 0; k < 3; k++)
				outHit->hitPos[k] = outHit->bary[0] * v0[k] + outHit->bary[1] * v1[k] + outHit->bary[2] * v2[k];
			outHit->distance = dist;
			outHit->directHit = 0;
			found = 1;
		}
	}

	return found;
}

int PinnedNail_TraceTriangles (const float *worldVertsXYZ, uint32_t vertCount, const uint32_t *indices,
                               uint32_t indexCount, const pinned_ray_query_t *query, pinned_tri_hit_t *outHit)
{
	if (worldVertsXYZ == NULL || indices == NULL || query == NULL || outHit == NULL ||
	    vertCount < 3u || indexCount < 3u)
		return 0;

	if (FindBestRayHit (worldVertsXYZ, vertCount, indices, indexCount, query, outHit))
		return 1;

	return FindBestSnapHit (worldVertsXYZ, vertCount, indices, indexCount, query, outHit);
}

static void BuildEntityRotationBasis (const float entAngles[3], float outCols[3][3])
{
	const float deg2rad = kPinnedPiF / 180.0f;
	const float ay = entAngles[1] * deg2rad;
	const float ap = -entAngles[0] * deg2rad;
	const float ar = entAngles[2] * deg2rad;

	const float cy = cosf (ay), sy = sinf (ay);
	const float cp = cosf (ap), sp = sinf (ap);
	const float cr = cosf (ar), sr = sinf (ar);

	outCols[0][0] = cy * cp;
	outCols[0][1] = sy * cp;
	outCols[0][2] = -sp;

	outCols[1][0] = cy * sp * sr - sy * cr;
	outCols[1][1] = sy * sp * sr + cy * cr;
	outCols[1][2] = cp * sr;

	outCols[2][0] = cy * sp * cr + sy * sr;
	outCols[2][1] = sy * sp * cr - cy * sr;
	outCols[2][2] = cp * cr;
}

void PinnedNail_WorldToBrushLocal (const float entOrigin[3], const float entAngles[3], const float worldPos[3],
                                   const float worldDir[3], float outLocalPos[3], float outLocalDir[3])
{
	static const float kFallbackDir[3] = {1.0f, 0.0f, 0.0f};
	float              cols[3][3], rel[3], rawLocalDir[3];

	if (entOrigin == NULL || entAngles == NULL || worldPos == NULL || worldDir == NULL ||
	    outLocalPos == NULL || outLocalDir == NULL)
		return;

	BuildEntityRotationBasis (entAngles, cols);
	Sub3 (worldPos, entOrigin, rel);
	for (int c = 0; c < 3; c++)
	{
		outLocalPos[c] = Dot3 (cols[c], rel);
		rawLocalDir[c] = Dot3 (cols[c], worldDir);
	}
	Normalize3OrFallback (rawLocalDir, outLocalDir, kFallbackDir);
}

void PinnedNail_BrushLocalToWorld (const float entOrigin[3], const float entAngles[3], const float localPos[3],
                                   const float localDir[3], float outWorldPos[3], float outWorldDir[3])
{
	static const float kFallbackDir[3] = {1.0f, 0.0f, 0.0f};
	float              cols[3][3], rawWorldDir[3];

	if (entOrigin == NULL || entAngles == NULL || localPos == NULL || localDir == NULL ||
	    outWorldPos == NULL || outWorldDir == NULL)
		return;

	BuildEntityRotationBasis (entAngles, cols);
	for (int r = 0; r < 3; r++)
	{
		outWorldPos[r] = entOrigin[r] +
		                 cols[0][r] * localPos[0] + cols[1][r] * localPos[1] + cols[2][r] * localPos[2];
		rawWorldDir[r] = cols[0][r] * localDir[0] + cols[1][r] * localDir[1] + cols[2][r] * localDir[2];
	}
	Normalize3OrFallback (rawWorldDir, outWorldDir, kFallbackDir);
}
