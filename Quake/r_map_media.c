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

#include "r_map_media.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum
{
	MEDIA_MAX_BSP_DEPTH = 128,
	MEDIA_MAX_HALFSPACES = 128,
	MEDIA_MAX_POLY_FACES = 48,
	MEDIA_MAX_FACE_VERTS = 48,
	MEDIA_MAX_CAP_VERTS = 64,
	MEDIA_MAX_SPLIT_DEPTH = 6,
	MEDIA_MAX_TEMP_BOXES = 8192
};

typedef struct
{
	float x;
	float y;
	float z;
} media_vec3_t;

typedef struct
{
	float nx;
	float ny;
	float nz;
	float dist;
} media_halfspace_t;

typedef struct
{
	int          count;
	media_vec3_t v[MEDIA_MAX_FACE_VERTS];
} media_poly_face_t;

typedef struct
{
	int               faceCount;
	media_poly_face_t faces[MEDIA_MAX_POLY_FACES];
} media_polyhedron_t;

typedef struct
{
	const r_map_media_bsp_t *bsp;
	media_polyhedron_t      *polyScratch;
	r_map_media_box_t       *boxes;
	size_t                   count;
	size_t                   cap;
} media_build_ctx_t;

static QrParticleMediumKind ResolveLiquidKind (int contents)
{
	if (contents == R_MAP_MEDIA_CONTENTS_LAVA)
		return QR_PARTICLE_MEDIUM_LAVA;
	if (contents == R_MAP_MEDIA_CONTENTS_SLIME)
		return QR_PARTICLE_MEDIUM_SLIME;
	if (contents == R_MAP_MEDIA_CONTENTS_WATER)
		return QR_PARTICLE_MEDIUM_WATER;
	return QR_PARTICLE_MEDIUM_AIR;
}

static int ResolveAxialPlane (const r_map_media_plane_t *pl, int *outAxis, float *outSign)
{
	for (int ax = 0; ax < 3; ax++)
	{
		if (fabsf (pl->normal[ax]) <= 0.9999f)
			continue;
		const int a1 = (ax + 1) % 3;
		const int a2 = (ax + 2) % 3;
		if (fabsf (pl->normal[a1]) < 1e-4f && fabsf (pl->normal[a2]) < 1e-4f)
		{
			*outAxis = ax;
			*outSign = (pl->normal[ax] >= 0.0f) ? 1.0f : -1.0f;
			return 1;
		}
	}
	return 0;
}

static int ShrinkBoxInward (const float minIn[3], const float maxIn[3], float maxMargin,
                            float outMin[3], float outMax[3])
{
	for (int k = 0; k < 3; k++)
	{
		const float extent = maxIn[k] - minIn[k];
		if (extent <= 1e-3f)
			return 0;
		float eps = 0.25f * extent;
		if (eps > maxMargin)
			eps = maxMargin;
		outMin[k] = minIn[k] + eps;
		outMax[k] = maxIn[k] - eps;
		if (outMin[k] >= outMax[k])
			return 0;
	}
	return 1;
}

static void CopyFloat3 (float dst[3], const float src[3])
{
	for (int k = 0; k < 3; k++)
		dst[k] = src[k];
}

static void CopyFloat6 (float dst[6], const float src[6])
{
	for (int k = 0; k < 6; k++)
		dst[k] = src[k];
}

static void EvalPlaneBoxInterval (const r_map_media_plane_t *pl, const float bmin[3], const float bmax[3],
                                  float *outDmin, float *outDmax)
{
	float dmin = -pl->dist;
	float dmax = -pl->dist;
	for (int k = 0; k < 3; k++)
	{
		const float n = pl->normal[k];
		if (n >= 0.0f)
		{
			dmin += bmin[k] * n;
			dmax += bmax[k] * n;
		}
		else
		{
			dmin += bmax[k] * n;
			dmax += bmin[k] * n;
		}
	}
	*outDmin = dmin;
	*outDmax = dmax;
}

static int BspBoxHasContentsRec (const r_map_media_bsp_t *bsp, int nodeOrLeaf,
                                 const float bmin[3], const float bmax[3],
                                 int targetContents, int depth)
{
	if (depth > MEDIA_MAX_BSP_DEPTH)
		return 0;

	if (nodeOrLeaf < 0)
	{
		const int    rawLeaf = -nodeOrLeaf - 1;
		const size_t leafIdx = (size_t)rawLeaf;
		return (leafIdx < bsp->num_leafs && bsp->leafs[leafIdx].contents == targetContents) ? 1 : 0;
	}

	if ((size_t)nodeOrLeaf >= bsp->num_nodes)
		return 0;

	const r_map_media_node_t *node = &bsp->nodes[nodeOrLeaf];
	if (node->contents < 0)
		return (node->contents == targetContents) ? 1 : 0;

	if (node->plane_index < 0 || (size_t)node->plane_index >= bsp->num_planes)
		return 0;

	float dmin = 0.0f, dmax = 0.0f;
	EvalPlaneBoxInterval (&bsp->planes[node->plane_index], bmin, bmax, &dmin, &dmax);

	if (dmax > 0.0f && BspBoxHasContentsRec (bsp, node->children[0], bmin, bmax, targetContents, depth + 1))
		return 1;
	if (dmin < 0.0f && BspBoxHasContentsRec (bsp, node->children[1], bmin, bmax, targetContents, depth + 1))
		return 1;
	return 0;
}

static int BspBoxOverlapsEmpty (const r_map_media_bsp_t *bsp, const float bmin[3], const float bmax[3])
{
	float smin[3], smax[3];
	if (!ShrinkBoxInward (bmin, bmax, 0.5f, smin, smax))
		return 0;
	return BspBoxHasContentsRec (bsp, 0, smin, smax, R_MAP_MEDIA_CONTENTS_EMPTY, 0);
}

static int BspBoxHasContentsKind (const r_map_media_bsp_t *bsp, const float bmin[3], const float bmax[3],
                                  int targetContents)
{
	float smin[3], smax[3];
	if (!ShrinkBoxInward (bmin, bmax, 0.25f, smin, smax))
		return 0;
	return BspBoxHasContentsRec (bsp, 0, smin, smax, targetContents, 0);
}

static media_vec3_t MakeVec3 (float x, float y, float z)
{
	media_vec3_t r = {x, y, z};
	return r;
}

static void InitBoxPolyhedron (media_polyhedron_t *poly, const float bb[6])
{
	const float x0 = bb[0], y0 = bb[1], z0 = bb[2];
	const float x1 = bb[3], y1 = bb[4], z1 = bb[5];

	poly->faceCount = 6;
	for (int f = 0; f < 6; f++)
		poly->faces[f].count = 4;

	poly->faces[0].v[0] = MakeVec3 (x0, y0, z0);
	poly->faces[0].v[1] = MakeVec3 (x0, y1, z0);
	poly->faces[0].v[2] = MakeVec3 (x0, y1, z1);
	poly->faces[0].v[3] = MakeVec3 (x0, y0, z1);

	poly->faces[1].v[0] = MakeVec3 (x1, y0, z0);
	poly->faces[1].v[1] = MakeVec3 (x1, y0, z1);
	poly->faces[1].v[2] = MakeVec3 (x1, y1, z1);
	poly->faces[1].v[3] = MakeVec3 (x1, y1, z0);

	poly->faces[2].v[0] = MakeVec3 (x0, y0, z0);
	poly->faces[2].v[1] = MakeVec3 (x1, y0, z0);
	poly->faces[2].v[2] = MakeVec3 (x1, y0, z1);
	poly->faces[2].v[3] = MakeVec3 (x0, y0, z1);

	poly->faces[3].v[0] = MakeVec3 (x0, y1, z0);
	poly->faces[3].v[1] = MakeVec3 (x0, y1, z1);
	poly->faces[3].v[2] = MakeVec3 (x1, y1, z1);
	poly->faces[3].v[3] = MakeVec3 (x1, y1, z0);

	poly->faces[4].v[0] = MakeVec3 (x0, y0, z0);
	poly->faces[4].v[1] = MakeVec3 (x0, y1, z0);
	poly->faces[4].v[2] = MakeVec3 (x1, y1, z0);
	poly->faces[4].v[3] = MakeVec3 (x1, y0, z0);

	poly->faces[5].v[0] = MakeVec3 (x0, y0, z1);
	poly->faces[5].v[1] = MakeVec3 (x1, y0, z1);
	poly->faces[5].v[2] = MakeVec3 (x1, y1, z1);
	poly->faces[5].v[3] = MakeVec3 (x0, y1, z1);
}

static void AppendCapPoint (media_vec3_t *capVerts, int *capCount, media_vec3_t p)
{
	for (int i = 0; i < *capCount; i++)
	{
		const float dx = capVerts[i].x - p.x;
		const float dy = capVerts[i].y - p.y;
		const float dz = capVerts[i].z - p.z;
		if (dx * dx + dy * dy + dz * dz < 1e-4f)
			return;
	}
	if (*capCount < MEDIA_MAX_CAP_VERTS)
		capVerts[(*capCount)++] = p;
}

static void AppendFacePoint (media_poly_face_t *outFace, media_vec3_t p)
{
	if (outFace->count >= MEDIA_MAX_FACE_VERTS)
		return;
	if (outFace->count > 0)
	{
		const media_vec3_t prev = outFace->v[outFace->count - 1];
		const float        dx = prev.x - p.x;
		const float        dy = prev.y - p.y;
		const float        dz = prev.z - p.z;
		if (dx * dx + dy * dy + dz * dz < 1e-8f)
			return;
	}
	outFace->v[outFace->count++] = p;
}

static float EvalHalfspace (const media_halfspace_t *hs, media_vec3_t p)
{
	return p.x * hs->nx + p.y * hs->ny + p.z * hs->nz - hs->dist;
}

static void ClipFaceByHalfspace (const media_poly_face_t *inFace, const media_halfspace_t *hs,
                                 media_poly_face_t *outFace, media_vec3_t *capVerts, int *capCount)
{
	outFace->count = 0;
	const int n = inFace->count;
	if (n < 3)
		return;

	for (int i = 0; i < n; i++)
	{
		const media_vec3_t p0 = inFace->v[i];
		const media_vec3_t p1 = inFace->v[(i + 1) % n];
		const float        d0 = EvalHalfspace (hs, p0);
		const float        d1 = EvalHalfspace (hs, p1);
		const int          in0 = (d0 >= -1e-3f);
		const int          in1 = (d1 >= -1e-3f);

		if (in0)
		{
			AppendFacePoint (outFace, p0);
			if (fabsf (d0) < 5e-2f)
				AppendCapPoint (capVerts, capCount, p0);
		}
		if (in0 != in1)
		{
			const float        denom = d0 - d1;
			const float        t = (fabsf (denom) > 1e-12f) ? (d0 / denom) : 0.0f;
			const media_vec3_t hit = MakeVec3 (p0.x + t * (p1.x - p0.x),
			                                   p0.y + t * (p1.y - p0.y),
			                                   p0.z + t * (p1.z - p0.z));
			AppendFacePoint (outFace, hit);
			AppendCapPoint (capVerts, capCount, hit);
		}
	}
}

static void BuildCapFace (const media_vec3_t *capVerts, int capCount, const media_halfspace_t *hs,
                          media_poly_face_t *outCap)
{
	media_vec3_t centroid = MakeVec3 (0.0f, 0.0f, 0.0f);
	for (int i = 0; i < capCount; i++)
	{
		centroid.x += capVerts[i].x;
		centroid.y += capVerts[i].y;
		centroid.z += capVerts[i].z;
	}
	const float invN = 1.0f / (float)capCount;
	centroid.x *= invN;
	centroid.y *= invN;
	centroid.z *= invN;

	media_vec3_t u = (fabsf (hs->nx) < 0.9f)
	                     ? MakeVec3 (0.0f, -hs->nz, hs->ny)
	                     : MakeVec3 (-hs->nz, 0.0f, hs->nx);
	const float  uLen = sqrtf (u.x * u.x + u.y * u.y + u.z * u.z);
	if (uLen <= 1e-6f)
	{
		outCap->count = 0;
		return;
	}
	u.x /= uLen;
	u.y /= uLen;
	u.z /= uLen;
	const media_vec3_t v = MakeVec3 (hs->ny * u.z - hs->nz * u.y,
	                                 hs->nz * u.x - hs->nx * u.z,
	                                 hs->nx * u.y - hs->ny * u.x);

	float        angles[MEDIA_MAX_CAP_VERTS];
	media_vec3_t sorted[MEDIA_MAX_CAP_VERTS];
	for (int i = 0; i < capCount; i++)
	{
		const float dx = capVerts[i].x - centroid.x;
		const float dy = capVerts[i].y - centroid.y;
		const float dz = capVerts[i].z - centroid.z;
		angles[i] = atan2f (dx * v.x + dy * v.y + dz * v.z, dx * u.x + dy * u.y + dz * u.z);
		sorted[i] = capVerts[i];
	}

	for (int i = 1; i < capCount; i++)
	{
		const float        ang = angles[i];
		const media_vec3_t pt = sorted[i];
		int                j = i - 1;
		while (j >= 0 && angles[j] > ang)
		{
			angles[j + 1] = angles[j];
			sorted[j + 1] = sorted[j];
			j--;
		}
		angles[j + 1] = ang;
		sorted[j + 1] = pt;
	}

	const int keep = (capCount < MEDIA_MAX_FACE_VERTS) ? capCount : MEDIA_MAX_FACE_VERTS;
	outCap->count = keep;
	for (int i = 0; i < keep; i++)
		outCap->v[i] = sorted[i];
}

static int ClipPolyhedronByHalfspace (media_polyhedron_t *poly, const media_halfspace_t *hs)
{
	media_poly_face_t nextFaces[MEDIA_MAX_POLY_FACES];
	int               nextCount = 0;
	media_vec3_t      capVerts[MEDIA_MAX_CAP_VERTS];
	int               capCount = 0;

	for (int fi = 0; fi < poly->faceCount; fi++)
	{
		media_poly_face_t clipped;
		ClipFaceByHalfspace (&poly->faces[fi], hs, &clipped, capVerts, &capCount);
		if (clipped.count >= 3 && nextCount < MEDIA_MAX_POLY_FACES)
			nextFaces[nextCount++] = clipped;
	}

	if (nextCount == 0)
	{
		poly->faceCount = 0;
		return 0;
	}

	if (capCount >= 3 && nextCount < MEDIA_MAX_POLY_FACES)
	{
		BuildCapFace (capVerts, capCount, hs, &nextFaces[nextCount]);
		if (nextFaces[nextCount].count >= 3)
			nextCount++;
	}

	poly->faceCount = nextCount;
	for (int fi = 0; fi < nextCount; fi++)
		poly->faces[fi] = nextFaces[fi];
	return 1;
}

static int ComputePolyhedronBounds (media_polyhedron_t *poly, const float axialBB[6],
                                      const media_halfspace_t *halfspaces, int numHalfspaces, float outBB[6])
{
	InitBoxPolyhedron (poly, axialBB);
	for (int hi = 0; hi < numHalfspaces; hi++)
	{
		if (!ClipPolyhedronByHalfspace (poly, &halfspaces[hi]))
			return 0;
	}

	outBB[0] = outBB[1] = outBB[2] = 1e30f;
	outBB[3] = outBB[4] = outBB[5] = -1e30f;
	int anyVert = 0;
	for (int fi = 0; fi < poly->faceCount; fi++)
	{
		for (int vi = 0; vi < poly->faces[fi].count; vi++)
		{
			const media_vec3_t p = poly->faces[fi].v[vi];
			if (p.x < outBB[0]) outBB[0] = p.x;
			if (p.y < outBB[1]) outBB[1] = p.y;
			if (p.z < outBB[2]) outBB[2] = p.z;
			if (p.x > outBB[3]) outBB[3] = p.x;
			if (p.y > outBB[4]) outBB[4] = p.y;
			if (p.z > outBB[5]) outBB[5] = p.z;
			anyVert = 1;
		}
	}
	return anyVert;
}

static void ClampToStoredLeafBounds (const float leafMinmaxs[6], float ioBB[6])
{
	if (leafMinmaxs == NULL ||
	    leafMinmaxs[3] <= leafMinmaxs[0] ||
	    leafMinmaxs[4] <= leafMinmaxs[1] ||
	    leafMinmaxs[5] <= leafMinmaxs[2])
	{
		return;
	}

	float inter[6];
	for (int a = 0; a < 3; a++)
	{
		inter[a] = (ioBB[a] > leafMinmaxs[a]) ? ioBB[a] : leafMinmaxs[a];
		inter[3 + a] = (ioBB[3 + a] < leafMinmaxs[3 + a]) ? ioBB[3 + a] : leafMinmaxs[3 + a];
	}
	if (inter[3] > inter[0] + 2.0f &&
	    inter[4] > inter[1] + 2.0f &&
	    inter[5] > inter[2] + 2.0f)
	{
		CopyFloat6 (ioBB, inter);
	}
}

static int ComputeExactLeafBounds (media_polyhedron_t *poly, const float axialBB[6],
                                   const media_halfspace_t *halfspaces, int numHalfspaces,
                                   const float leafMinmaxs[6], float outBB[6])
{
	if (axialBB[3] <= axialBB[0] || axialBB[4] <= axialBB[1] || axialBB[5] <= axialBB[2])
		return 0;

	if (numHalfspaces <= 0)
		CopyFloat6 (outBB, axialBB);
	else if (!ComputePolyhedronBounds (poly, axialBB, halfspaces, numHalfspaces, outBB))
		return 0;

	ClampToStoredLeafBounds (leafMinmaxs, outBB);

	return (outBB[3] > outBB[0] + 2.0f &&
	        outBB[4] > outBB[1] + 2.0f &&
	        outBB[5] > outBB[2] + 2.0f) ? 1 : 0;
}

static void AppendSafeBox (media_build_ctx_t *ctx, const float bb[6], QrParticleMediumKind kind)
{
	if (ctx->count >= ctx->cap)
		return;

	r_map_media_box_t *dst = &ctx->boxes[ctx->count++];
	dst->min[0] = bb[0];
	dst->min[1] = bb[1];
	dst->min[2] = bb[2];
	dst->max[0] = bb[3];
	dst->max[1] = bb[4];
	dst->max[2] = bb[5];
	dst->kind = kind;
}

static void EmitAirFreeBoxes (media_build_ctx_t *ctx, const float bb[6], int leafContents,
                              QrParticleMediumKind kind, int depth)
{
	if (ctx->count >= ctx->cap)
		return;

	if (bb[3] - bb[0] <= 2.0f || bb[4] - bb[1] <= 2.0f || bb[5] - bb[2] <= 2.0f)
		return;

	if (!BspBoxHasContentsKind (ctx->bsp, bb, bb + 3, leafContents))
		return;

	if (!BspBoxOverlapsEmpty (ctx->bsp, bb, bb + 3))
	{
		AppendSafeBox (ctx, bb, kind);
		return;
	}

	if (depth >= MEDIA_MAX_SPLIT_DEPTH)
		return;

	int   bestAxis = 0;
	float bestLen = bb[3] - bb[0];
	for (int a = 1; a < 3; a++)
	{
		const float len = bb[3 + a] - bb[a];
		if (len > bestLen)
		{
			bestLen = len;
			bestAxis = a;
		}
	}
	if (bestLen < 16.0f)
		return;

	const float mid = 0.5f * (bb[bestAxis] + bb[3 + bestAxis]);
	float       b0[6], b1[6];
	CopyFloat6 (b0, bb);
	CopyFloat6 (b1, bb);
	b0[3 + bestAxis] = mid;
	b1[bestAxis] = mid;
	EmitAirFreeBoxes (ctx, b0, leafContents, kind, depth + 1);
	EmitAirFreeBoxes (ctx, b1, leafContents, kind, depth + 1);
}

static void ProcessLiquidLeaf (media_build_ctx_t *ctx, size_t leafIdx, const float axialBB[6],
                               const media_halfspace_t *halfspaces, int numHalfspaces)
{
	if (leafIdx >= ctx->bsp->num_leafs)
		return;

	const r_map_media_leaf_t  *leaf = &ctx->bsp->leafs[leafIdx];
	const QrParticleMediumKind kind = ResolveLiquidKind (leaf->contents);
	if (kind == QR_PARTICLE_MEDIUM_AIR || leaf->is_tele_only != 0)
		return;

	float exactBB[6];
	if (!ComputeExactLeafBounds (ctx->polyScratch, axialBB, halfspaces, numHalfspaces, leaf->minmaxs, exactBB))
		return;

	EmitAirFreeBoxes (ctx, exactBB, leaf->contents, kind, 0);
}

static int SplitBspNodeVolume (const r_map_media_plane_t *pl, const float curBB[6],
                                 float frontBB[6], float backBB[6],
                                 media_halfspace_t *halfspaces, int numHalfspaces)
{
	CopyFloat6 (frontBB, curBB);
	CopyFloat6 (backBB, curBB);

	int   ax = 0;
	float sign = 1.0f;
	if (ResolveAxialPlane (pl, &ax, &sign))
	{
		if (sign > 0.0f)
		{
			if (pl->dist > frontBB[ax]) frontBB[ax] = pl->dist;
			if (pl->dist < backBB[3 + ax]) backBB[3 + ax] = pl->dist;
		}
		else
		{
			const float invD = -pl->dist;
			if (invD < frontBB[3 + ax]) frontBB[3 + ax] = invD;
			if (invD > backBB[ax]) backBB[ax] = invD;
		}
		return 0;
	}

	if (numHalfspaces < MEDIA_MAX_HALFSPACES)
	{
		halfspaces[numHalfspaces].nx = pl->normal[0];
		halfspaces[numHalfspaces].ny = pl->normal[1];
		halfspaces[numHalfspaces].nz = pl->normal[2];
		halfspaces[numHalfspaces].dist = pl->dist;
		return 1;
	}

	return 0;
}

static void WalkBspForMedia (media_build_ctx_t *ctx, int nodeOrLeaf, const float curBB[6],
                             media_halfspace_t *halfspaces, int numHalfspaces, int depth)
{
	if (depth > MEDIA_MAX_BSP_DEPTH || ctx->count >= ctx->cap)
		return;

	if (nodeOrLeaf < 0)
	{
		const int rawLeaf = -nodeOrLeaf - 1;
		ProcessLiquidLeaf (ctx, (size_t)rawLeaf, curBB, halfspaces, numHalfspaces);
		return;
	}

	if ((size_t)nodeOrLeaf >= ctx->bsp->num_nodes)
		return;

	const r_map_media_node_t *node = &ctx->bsp->nodes[nodeOrLeaf];
	if (node->contents < 0 || node->plane_index < 0 || (size_t)node->plane_index >= ctx->bsp->num_planes)
		return;

	const r_map_media_plane_t *pl = &ctx->bsp->planes[node->plane_index];
	float                      frontBB[6], backBB[6];
	const int                  addedHs = SplitBspNodeVolume (pl, curBB, frontBB, backBB, halfspaces, numHalfspaces);

	WalkBspForMedia (ctx, node->children[0], frontBB, halfspaces, numHalfspaces + addedHs, depth + 1);

	if (addedHs)
	{
		halfspaces[numHalfspaces].nx = -pl->normal[0];
		halfspaces[numHalfspaces].ny = -pl->normal[1];
		halfspaces[numHalfspaces].nz = -pl->normal[2];
		halfspaces[numHalfspaces].dist = -pl->dist;
	}

	WalkBspForMedia (ctx, node->children[1], backBB, halfspaces, numHalfspaces + addedHs, depth + 1);
}

static float BoxVolume (const r_map_media_box_t *b)
{
	float v = 1.0f;
	for (int a = 0; a < 3; a++)
	{
		const float d = b->max[a] - b->min[a];
		v *= (d > 0.0f) ? d : 0.0f;
	}
	return v;
}

static void ComputeUnionBounds (const r_map_media_box_t *a, const r_map_media_box_t *b,
                                float outMin[3], float outMax[3])
{
	for (int axis = 0; axis < 3; axis++)
	{
		outMin[axis] = (a->min[axis] < b->min[axis]) ? a->min[axis] : b->min[axis];
		outMax[axis] = (a->max[axis] > b->max[axis]) ? a->max[axis] : b->max[axis];
	}
}

static float UnionVolume (const r_map_media_box_t *a, const r_map_media_box_t *b)
{
	float umin[3], umax[3];
	ComputeUnionBounds (a, b, umin, umax);
	return (umax[0] - umin[0]) * (umax[1] - umin[1]) * (umax[2] - umin[2]);
}

typedef struct
{
	float    key;
	uint32_t kind;
	uint32_t idx;
} media_axis_entry_t;

typedef struct
{
	float    waste;
	uint32_t i;
	uint32_t j;
	uint32_t genI;
	uint32_t genJ;
} media_merge_cand_t;

typedef struct
{
	media_merge_cand_t *data;
	size_t              size;
	size_t              cap;
} media_merge_heap_t;

static int CompareCoplanarAxis (const r_map_media_box_t *a, const r_map_media_box_t *b, int splitAxis)
{
	if (a->kind != b->kind)
		return (a->kind < b->kind) ? -1 : 1;

	const int a1 = (splitAxis + 1) % 3;
	if (a->min[a1] != b->min[a1])
		return (a->min[a1] < b->min[a1]) ? -1 : 1;

	if (a->min[splitAxis] != b->min[splitAxis])
		return (a->min[splitAxis] < b->min[splitAxis]) ? -1 : 1;

	return 0;
}

static int CompareCoplanarX (const void *pa, const void *pb)
{
	return CompareCoplanarAxis ((const r_map_media_box_t *)pa, (const r_map_media_box_t *)pb, 0);
}

static int CompareCoplanarY (const void *pa, const void *pb)
{
	return CompareCoplanarAxis ((const r_map_media_box_t *)pa, (const r_map_media_box_t *)pb, 1);
}

static int CompareCoplanarZ (const void *pa, const void *pb)
{
	return CompareCoplanarAxis ((const r_map_media_box_t *)pa, (const r_map_media_box_t *)pb, 2);
}

static int BoxesMatchOnSplitAxis (const r_map_media_box_t *a, const r_map_media_box_t *b, int splitAxis)
{
	const int a1 = (splitAxis + 1) % 3;
	const int a2 = (splitAxis + 2) % 3;

	if (fabsf (a->min[a1] - b->min[a1]) > 1.0f || fabsf (a->max[a1] - b->max[a1]) > 1.0f)
		return 0;
	if (fabsf (a->min[a2] - b->min[a2]) > 1.0f || fabsf (a->max[a2] - b->max[a2]) > 1.0f)
		return 0;
	return !(a->max[splitAxis] + 2.0f < b->min[splitAxis] || b->max[splitAxis] + 2.0f < a->min[splitAxis]);
}

static size_t MergeCoplanarAxisSweep (const r_map_media_bsp_t *bsp, r_map_media_box_t *boxes, uint8_t *alive,
                                      size_t boxCount, int splitAxis, int *outMergedAny)
{
	static int (*const kComparators[3]) (const void *, const void *) = {
		CompareCoplanarX,
		CompareCoplanarY,
		CompareCoplanarZ,
	};
	qsort (boxes, boxCount, sizeof (*boxes), kComparators[splitAxis]);
	for (size_t i = 0u; i < boxCount; i++)
		alive[i] = 1u;

	const int a1 = (splitAxis + 1) % 3;
	for (size_t i = 0u; i < boxCount; i++)
	{
		if (!alive[i])
			continue;
		for (size_t j = i + 1u; j < boxCount; j++)
		{
			if (!alive[j])
				continue;
			if (boxes[j].kind != boxes[i].kind || boxes[j].min[a1] > boxes[i].min[a1] + 1.0f)
				break;
			if (!BoxesMatchOnSplitAxis (&boxes[i], &boxes[j], splitAxis))
				continue;

			float umin[3], umax[3];
			ComputeUnionBounds (&boxes[i], &boxes[j], umin, umax);
			if (!BspBoxOverlapsEmpty (bsp, umin, umax))
			{
				CopyFloat3 (boxes[i].min, umin);
				CopyFloat3 (boxes[i].max, umax);
				alive[j] = 0u;
				*outMergedAny = 1;
			}
		}
	}

	size_t dstCount = 0u;
	for (size_t i = 0u; i < boxCount; i++)
	{
		if (alive[i])
			boxes[dstCount++] = boxes[i];
	}
	return dstCount;
}

static size_t MergeCoplanarBoxes (const r_map_media_bsp_t *bsp, r_map_media_box_t *boxes, size_t boxCount)
{
	if (boxCount <= 1u)
		return boxCount;

	uint8_t *alive = (uint8_t *)malloc (boxCount);
	if (alive == NULL)
		return boxCount;

	for (size_t pass = 0u; pass < 4u; pass++)
	{
		int mergedAny = 0;
		for (int splitAxis = 0; splitAxis < 3 && boxCount > 1u; splitAxis++)
			boxCount = MergeCoplanarAxisSweep (bsp, boxes, alive, boxCount, splitAxis, &mergedAny);
		if (!mergedAny)
			break;
	}

	free (alive);
	return boxCount;
}

static int CompareAxisEntry (const void *pa, const void *pb)
{
	const media_axis_entry_t *a = (const media_axis_entry_t *)pa;
	const media_axis_entry_t *b = (const media_axis_entry_t *)pb;

	if (a->kind != b->kind)
		return (a->kind < b->kind) ? -1 : 1;
	if (a->key != b->key)
		return (a->key < b->key) ? -1 : 1;
	if (a->idx != b->idx)
		return (a->idx < b->idx) ? -1 : 1;
	return 0;
}

static int CompareBoxVolumeDesc (const void *pa, const void *pb)
{
	const float va = BoxVolume ((const r_map_media_box_t *)pa);
	const float vb = BoxVolume ((const r_map_media_box_t *)pb);

	if (va != vb)
		return (va > vb) ? -1 : 1;
	return 0;
}

static void MergeHeapPush (media_merge_heap_t *h, media_merge_cand_t item)
{
	if (h->size >= h->cap)
	{
		const size_t        newCap = (h->cap > 0u) ? (h->cap * 2u) : 1024u;
		media_merge_cand_t *newData = (media_merge_cand_t *)realloc (h->data, newCap * sizeof (*newData));
		if (newData == NULL)
			return;
		h->data = newData;
		h->cap = newCap;
	}

	size_t idx = h->size++;
	while (idx > 0u)
	{
		const size_t parent = (idx - 1u) / 2u;
		if (h->data[parent].waste <= item.waste)
			break;
		h->data[idx] = h->data[parent];
		idx = parent;
	}
	h->data[idx] = item;
}

static media_merge_cand_t MergeHeapPop (media_merge_heap_t *h)
{
	const media_merge_cand_t root = h->data[0];
	const media_merge_cand_t last = h->data[--h->size];

	if (h->size > 0u)
	{
		size_t idx = 0u;
		for (;;)
		{
			const size_t left = idx * 2u + 1u;
			if (left >= h->size)
				break;
			const size_t right = left + 1u;
			const size_t best = (right < h->size && h->data[right].waste < h->data[left].waste) ? right : left;
			if (last.waste <= h->data[best].waste)
				break;
			h->data[idx] = h->data[best];
			idx = best;
		}
		h->data[idx] = last;
	}
	return root;
}

static void ConsiderTopMergeCandidate (const r_map_media_box_t *boxes, const uint32_t *boxGen,
                                       uint32_t idxA, uint32_t idxB,
                                       media_merge_cand_t top[4], size_t *topCount)
{
	if (idxA == idxB || boxGen[idxB] == UINT32_MAX || boxes[idxA].kind != boxes[idxB].kind)
		return;

	const float waste = UnionVolume (&boxes[idxA], &boxes[idxB]) -
	                    BoxVolume (&boxes[idxA]) - BoxVolume (&boxes[idxB]);
	const media_merge_cand_t cand = { waste, idxA, idxB, boxGen[idxA], boxGen[idxB] };

	if (*topCount < 4u)
		top[(*topCount)++] = cand;
	else if (waste >= top[3].waste)
		return;
	else
		top[3] = cand;

	for (size_t k = *topCount - 1u; k > 0u && top[k].waste < top[k - 1u].waste; k--)
	{
		const media_merge_cand_t tmp = top[k - 1u];
		top[k - 1u] = top[k];
		top[k] = tmp;
	}
}

static void SeedMergeHeapSmall (const r_map_media_box_t *boxes, size_t boxCount,
                                const uint32_t *boxGen, media_merge_heap_t *heap)
{
	for (size_t i = 0u; i < boxCount; i++)
	{
		const float volI = BoxVolume (&boxes[i]);
		for (size_t j = i + 1u; j < boxCount; j++)
		{
			if (boxes[i].kind != boxes[j].kind)
				continue;
			const float              waste = UnionVolume (&boxes[i], &boxes[j]) - volI - BoxVolume (&boxes[j]);
			const media_merge_cand_t cand = { waste, (uint32_t)i, (uint32_t)j, boxGen[i], boxGen[j] };
			MergeHeapPush (heap, cand);
		}
	}
}

static void SeedMergeHeapAxis (const r_map_media_box_t *boxes, size_t boxCount,
                               const uint32_t *boxGen, const media_axis_entry_t *order,
                               media_merge_heap_t *heap)
{
	for (size_t p = 0u; p < boxCount; p++)
	{
		media_merge_cand_t top[4];
		size_t             topCount = 0u;
		const size_t       end = (p + 25u < boxCount) ? (p + 25u) : boxCount;

		for (size_t q = p + 1u; q < end; q++)
		{
			if (order[q].kind != order[p].kind)
				break;
			ConsiderTopMergeCandidate (boxes, boxGen, order[p].idx, order[q].idx, top, &topCount);
		}
		for (size_t k = 0u; k < topCount; k++)
			MergeHeapPush (heap, top[k]);
	}
}

typedef struct
{
	r_map_media_box_t  *boxes;
	size_t              boxCount;
	uint32_t           *boxGen;
	media_axis_entry_t *xOrder;
	media_axis_entry_t *tmpOrder;
	size_t             *posInX;
	media_merge_heap_t  heap;
} media_compact_ctx_t;

static int InitCompactCtx (media_compact_ctx_t *ctx, r_map_media_box_t *boxes, size_t boxCount)
{
	ctx->boxes = boxes;
	ctx->boxCount = boxCount;
	ctx->boxGen = (uint32_t *)calloc (boxCount, sizeof (*ctx->boxGen));
	ctx->xOrder = (media_axis_entry_t *)malloc (boxCount * sizeof (*ctx->xOrder));
	ctx->tmpOrder = (media_axis_entry_t *)malloc (boxCount * sizeof (*ctx->tmpOrder));
	ctx->posInX = (size_t *)malloc (boxCount * sizeof (*ctx->posInX));
	ctx->heap.data = NULL;
	ctx->heap.size = 0u;
	ctx->heap.cap = boxCount * 24u + 16384u;
	ctx->heap.data = (media_merge_cand_t *)malloc (ctx->heap.cap * sizeof (*ctx->heap.data));

	if (ctx->boxGen == NULL || ctx->xOrder == NULL || ctx->tmpOrder == NULL ||
	    ctx->posInX == NULL || ctx->heap.data == NULL)
	{
		return 0;
	}

	for (size_t k = 0u; k < boxCount; k++)
	{
		ctx->xOrder[k].key = boxes[k].min[0];
		ctx->xOrder[k].kind = (uint32_t)boxes[k].kind;
		ctx->xOrder[k].idx = (uint32_t)k;
	}
	qsort (ctx->xOrder, boxCount, sizeof (*ctx->xOrder), CompareAxisEntry);
	for (size_t p = 0u; p < boxCount; p++)
		ctx->posInX[ctx->xOrder[p].idx] = p;
	return 1;
}

static void FreeCompactCtx (media_compact_ctx_t *ctx)
{
	free (ctx->boxGen);
	free (ctx->xOrder);
	free (ctx->tmpOrder);
	free (ctx->posInX);
	free (ctx->heap.data);
}

static void SeedCompactCtx (media_compact_ctx_t *ctx)
{
	if (ctx->boxCount <= 128u)
	{
		SeedMergeHeapSmall (ctx->boxes, ctx->boxCount, ctx->boxGen, &ctx->heap);
		return;
	}

	SeedMergeHeapAxis (ctx->boxes, ctx->boxCount, ctx->boxGen, ctx->xOrder, &ctx->heap);
	for (int ax = 1; ax < 3; ax++)
	{
		for (size_t k = 0u; k < ctx->boxCount; k++)
		{
			ctx->tmpOrder[k].key = ctx->boxes[k].min[ax];
			ctx->tmpOrder[k].kind = (uint32_t)ctx->boxes[k].kind;
			ctx->tmpOrder[k].idx = (uint32_t)k;
		}
		qsort (ctx->tmpOrder, ctx->boxCount, sizeof (*ctx->tmpOrder), CompareAxisEntry);
		SeedMergeHeapAxis (ctx->boxes, ctx->boxCount, ctx->boxGen, ctx->tmpOrder, &ctx->heap);
	}
}

static void RefreshMergedBoxNeighbors (media_compact_ctx_t *ctx, size_t activeCount, uint32_t mergedIdx)
{
	media_merge_cand_t top[4];
	size_t             topCount = 0u;

	if (activeCount <= 128u)
	{
		for (size_t k = 0u; k < ctx->boxCount; k++)
			ConsiderTopMergeCandidate (ctx->boxes, ctx->boxGen, mergedIdx, (uint32_t)k, top, &topCount);
	}
	else
	{
		const size_t pos = ctx->posInX[mergedIdx];
		const size_t start = (pos > 32u) ? (pos - 32u) : 0u;
		const size_t end = (pos + 33u < ctx->boxCount) ? (pos + 33u) : ctx->boxCount;
		for (size_t q = start; q < end; q++)
			ConsiderTopMergeCandidate (ctx->boxes, ctx->boxGen, mergedIdx, ctx->xOrder[q].idx, top, &topCount);
	}

	for (size_t k = 0u; k < topCount; k++)
		MergeHeapPush (&ctx->heap, top[k]);
}

static size_t RunCompactMergeLoop (const r_map_media_bsp_t *bsp, media_compact_ctx_t *ctx, size_t maxOutBoxes)
{
	size_t activeCount = ctx->boxCount;
	while (activeCount > maxOutBoxes && ctx->heap.size > 0u)
	{
		const media_merge_cand_t c = MergeHeapPop (&ctx->heap);
		if (ctx->boxGen[c.i] != c.genI || ctx->boxGen[c.j] != c.genJ)
			continue;

		float umin[3], umax[3];
		ComputeUnionBounds (&ctx->boxes[c.i], &ctx->boxes[c.j], umin, umax);
		if (BspBoxOverlapsEmpty (bsp, umin, umax))
			continue;

		CopyFloat3 (ctx->boxes[c.i].min, umin);
		CopyFloat3 (ctx->boxes[c.i].max, umax);
		ctx->boxGen[c.i]++;
		ctx->boxGen[c.j] = UINT32_MAX;
		activeCount--;

		RefreshMergedBoxNeighbors (ctx, activeCount, c.i);
	}

	size_t outCount = 0u;
	for (size_t k = 0u; k < ctx->boxCount; k++)
	{
		if (ctx->boxGen[k] != UINT32_MAX)
			ctx->boxes[outCount++] = ctx->boxes[k];
	}
	return outCount;
}

static size_t CompactBoxesToCap (const r_map_media_bsp_t *bsp, r_map_media_box_t *boxes,
                                 size_t boxCount, size_t maxOutBoxes)
{
	if (boxCount <= maxOutBoxes)
		return boxCount;

	media_compact_ctx_t ctx;
	if (!InitCompactCtx (&ctx, boxes, boxCount))
	{
		FreeCompactCtx (&ctx);
		qsort (boxes, boxCount, sizeof (*boxes), CompareBoxVolumeDesc);
		return maxOutBoxes;
	}

	SeedCompactCtx (&ctx);
	const size_t outCount = RunCompactMergeLoop (bsp, &ctx, maxOutBoxes);
	FreeCompactCtx (&ctx);

	if (outCount > maxOutBoxes)
	{
		qsort (boxes, outCount, sizeof (*boxes), CompareBoxVolumeDesc);
		return maxOutBoxes;
	}
	return outCount;
}

size_t R_MapMedia_BuildBoxes (const r_map_media_bsp_t *bsp, r_map_media_box_t *outBoxes, size_t maxOutBoxes)
{
	if (bsp == NULL || outBoxes == NULL || maxOutBoxes == 0u ||
	    bsp->planes == NULL || bsp->nodes == NULL || bsp->leafs == NULL ||
	    bsp->num_planes == 0u || bsp->num_nodes == 0u || bsp->num_leafs == 0u)
	{
		return 0u;
	}

	media_polyhedron_t *polyScratch = (media_polyhedron_t *)calloc (1u, sizeof (*polyScratch));
	r_map_media_box_t  *tmpBoxes = (r_map_media_box_t *)calloc (MEDIA_MAX_TEMP_BOXES, sizeof (*tmpBoxes));
	if (polyScratch == NULL || tmpBoxes == NULL)
	{
		free (polyScratch);
		free (tmpBoxes);
		return 0u;
	}

	media_build_ctx_t ctx = {
		.bsp = bsp,
		.polyScratch = polyScratch,
		.boxes = tmpBoxes,
		.count = 0u,
		.cap = MEDIA_MAX_TEMP_BOXES,
	};

	media_halfspace_t halfspaces[MEDIA_MAX_HALFSPACES];
	WalkBspForMedia (&ctx, 0, bsp->nodes[0].minmaxs, halfspaces, 0, 0);

	size_t boxCount = MergeCoplanarBoxes (bsp, tmpBoxes, ctx.count);
	boxCount = CompactBoxesToCap (bsp, tmpBoxes, boxCount, maxOutBoxes);

	for (size_t i = 0u; i < boxCount; i++)
		outBoxes[i] = tmpBoxes[i];

	free (polyScratch);
	free (tmpBoxes);
	return boxCount;
}
