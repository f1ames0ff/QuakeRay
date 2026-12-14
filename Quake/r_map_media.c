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
#include <stdlib.h>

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

static int BoxesCoplanarMergeable (const r_map_media_box_t *a, const r_map_media_box_t *b)
{
	if (a->kind != b->kind)
		return 0;

	for (int splitAxis = 0; splitAxis < 3; splitAxis++)
	{
		int match = 1;
		for (int axis = 0; axis < 3; axis++)
		{
			if (axis == splitAxis)
			{
				if (a->max[axis] + 2.0f < b->min[axis] || b->max[axis] + 2.0f < a->min[axis])
				{
					match = 0;
					break;
				}
			}
			else if (fabsf (a->min[axis] - b->min[axis]) > 1.0f || fabsf (a->max[axis] - b->max[axis]) > 1.0f)
			{
				match = 0;
				break;
			}
		}
		if (match)
			return 1;
	}
	return 0;
}

static size_t MergeCoplanarBoxes (const r_map_media_bsp_t *bsp, r_map_media_box_t *boxes, size_t boxCount)
{
	const size_t maxPasses = (boxCount > 2048u) ? 4u : boxCount;

	for (size_t pass = 0u; pass < maxPasses; pass++)
	{
		int mergedAny = 0;
		for (size_t i = 0u; i < boxCount; i++)
		{
			for (size_t j = i + 1u; j < boxCount;)
			{
				if (BoxesCoplanarMergeable (&boxes[i], &boxes[j]))
				{
					float umin[3], umax[3];
					ComputeUnionBounds (&boxes[i], &boxes[j], umin, umax);
					if (!BspBoxOverlapsEmpty (bsp, umin, umax))
					{
						CopyFloat3 (boxes[i].min, umin);
						CopyFloat3 (boxes[i].max, umax);
						boxes[j] = boxes[--boxCount];
						mergedAny = 1;
						continue;
					}
				}
				j++;
			}
		}
		if (!mergedAny)
			break;
	}
	return boxCount;
}

static int FindBestSafeMergePair (const r_map_media_bsp_t *bsp, const r_map_media_box_t *boxes, size_t boxCount,
                                  size_t *outI, size_t *outJ)
{
	int   found = 0;
	float bestWaste = 1e30f;

	for (size_t i = 0u; i < boxCount; i++)
	{
		const float volI = BoxVolume (&boxes[i]);
		for (size_t j = i + 1u; j < boxCount; j++)
		{
			if (boxes[i].kind != boxes[j].kind)
				continue;

			const float waste = UnionVolume (&boxes[i], &boxes[j]) - volI - BoxVolume (&boxes[j]);
			if (found && waste >= bestWaste)
				continue;

			float umin[3], umax[3];
			ComputeUnionBounds (&boxes[i], &boxes[j], umin, umax);
			if (BspBoxOverlapsEmpty (bsp, umin, umax))
				continue;

			found = 1;
			bestWaste = waste;
			*outI = i;
			*outJ = j;
		}
	}
	return found;
}

static size_t CompactBoxesToCap (const r_map_media_bsp_t *bsp, r_map_media_box_t *boxes,
                                 size_t boxCount, size_t maxOutBoxes)
{
	while (boxCount > maxOutBoxes)
	{
		size_t bestI = 0u, bestJ = 0u;
		if (FindBestSafeMergePair (bsp, boxes, boxCount, &bestI, &bestJ))
		{
			float umin[3], umax[3];
			ComputeUnionBounds (&boxes[bestI], &boxes[bestJ], umin, umax);
			CopyFloat3 (boxes[bestI].min, umin);
			CopyFloat3 (boxes[bestI].max, umax);
			boxes[bestJ] = boxes[--boxCount];
		}
		else
		{
			size_t smallest = 0u;
			float  minVol = BoxVolume (&boxes[0]);
			for (size_t i = 1u; i < boxCount; i++)
			{
				const float v = BoxVolume (&boxes[i]);
				if (v < minVol)
				{
					minVol = v;
					smallest = i;
				}
			}
			boxes[smallest] = boxes[--boxCount];
		}
	}
	return boxCount;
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
