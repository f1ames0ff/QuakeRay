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

#ifndef RT_PHASE12_HELPERS_H
#define RT_PHASE12_HELPERS_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include <qray/qray.h>

typedef struct rt_brush_emissive_local_fit_s
{
	float local_A[3];
	float local_B[3];
	float local_C[3];
	float local_center[3];
	float local_normal[3];
	float total_area;
	int   fit_ok;
	int   valid;
} rt_brush_emissive_local_fit_t;

typedef struct rt_sprite_batch_key_s
{
	QrMaterial material;
	uint32_t   pipelineState;
	uint32_t   blendFuncSrc;
	uint32_t   blendFuncDst;
	float      texCoordScale[2];
	float      texCoordOffset[2];
} rt_sprite_batch_key_t;

static inline void RT_P12_Cross (const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static inline void RT_P12_Normalize3 (float v[3])
{
	const float len = sqrtf (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	if (len > 0.0f)
	{
		const float inv = 1.0f / len;
		v[0] *= inv;
		v[1] *= inv;
		v[2] *= inv;
	}
}

typedef struct rt_p12_moment_accum_s
{
	float accum_center[3];
	float accum_normal[3];
	float sx[3];
	float tx[3];
	float psum[3];
	float ss;
	float st;
	float tt;
	float ssum;
	float tsum;
	float total_area;
	int   num_tris;
} rt_p12_moment_accum_t;

static inline void RT_P12_AccumulateTriMoment (
	const float *p0, const float *p1, const float *p2, rt_p12_moment_accum_t *acc)
{
	float e1[3], e2[3], cross[3];

	for (int k = 0; k < 3; k++)
	{
		e1[k] = p1[k] - p0[k];
		e2[k] = p2[k] - p0[k];
	}
	RT_P12_Cross (e1, e2, cross);

	const float area = 0.5f * sqrtf (cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
	if (area <= 0.0f)
		return;

	for (int k = 0; k < 3; k++)
	{
		const float tri_center = (p0[k] + p1[k] + p2[k]) * (1.0f / 3.0f);
		acc->accum_center[k] += area * tri_center;
		acc->accum_normal[k] += cross[k];
	}
	acc->total_area += area;
	acc->num_tris++;
}

static inline void RT_P12_AccumulateSurfaceMoments (
	const QrVertex *verts, int vertcount, rt_p12_moment_accum_t *acc)
{
	const float *p0 = verts[0].position;

	for (int i = 0; i < vertcount; i++)
	{
		const float *p = verts[i].position;
		const float  su = verts[i].texCoord[0];
		const float  tv = verts[i].texCoord[1];

		acc->ss += su * su;
		acc->st += su * tv;
		acc->tt += tv * tv;
		acc->ssum += su;
		acc->tsum += tv;

		for (int k = 0; k < 3; k++)
		{
			acc->sx[k] += su * p[k];
			acc->tx[k] += tv * p[k];
			acc->psum[k] += p[k];
		}
		if (i >= 2)
			RT_P12_AccumulateTriMoment (p0, verts[i - 1].position, p, acc);
	}
}

static inline int RT_P12_EliminateColumn (float m[3][3], float rhs[3][3], int col)
{
	int piv = col;
	for (int row = col + 1; row < 3; row++)
	{
		if (fabs ((double)m[row][col]) > fabs ((double)m[piv][col]))
			piv = row;
	}
	if (fabs ((double)m[piv][col]) < 1e-9f)
		return 0;

	if (piv != col)
	{
		for (int k = 0; k < 3; k++)
		{
			const float tm = m[col][k];
			m[col][k] = m[piv][k];
			m[piv][k] = tm;
			const float tr = rhs[col][k];
			rhs[col][k] = rhs[piv][k];
			rhs[piv][k] = tr;
		}
	}

	const float inv = 1.0f / m[col][col];
	for (int k = 0; k < 3; k++)
	{
		m[col][k] *= inv;
		rhs[col][k] *= inv;
	}

	for (int row = 0; row < 3; row++)
	{
		const float factor = (row == col) ? 0.0f : m[row][col];
		if (fabs ((double)factor) < 1e-10f)
			continue;
		for (int k = 0; k < 3; k++)
		{
			m[row][k] -= factor * m[col][k];
			rhs[row][k] -= factor * rhs[col][k];
		}
	}
	return 1;
}

static inline void RT_P12_SolveLocalLinearFit (
	const rt_p12_moment_accum_t *acc, int vertcount, rt_brush_emissive_local_fit_t *out)
{
	float m[3][3] = {
		{acc->ss, acc->st, acc->ssum},
		{acc->st, acc->tt, acc->tsum},
		{acc->ssum, acc->tsum, (float)vertcount},
	};
	float rhs[3][3] = {
		{acc->sx[0], acc->sx[1], acc->sx[2]},
		{acc->tx[0], acc->tx[1], acc->tx[2]},
		{acc->psum[0], acc->psum[1], acc->psum[2]},
	};

	int fit_ok = 1;
	for (int col = 0; col < 3 && fit_ok; col++)
		fit_ok = RT_P12_EliminateColumn (m, rhs, col);

	out->fit_ok = fit_ok;
	for (int k = 0; k < 3; k++)
	{
		out->local_A[k] = fit_ok ? rhs[0][k] : 0.0f;
		out->local_B[k] = fit_ok ? rhs[1][k] : 0.0f;
		out->local_C[k] = fit_ok ? rhs[2][k] : 0.0f;
	}
}

static inline int RT_ComputeLocalBrushEmissiveFit (
	const QrVertex *verts, int vertcount,
	const float *plane_normal, int is_planeback,
	rt_brush_emissive_local_fit_t *out)
{
	if (!out)
		return 0;

	out->fit_ok = 0;
	out->valid = 0;
	out->total_area = 0.0f;
	if (!verts || vertcount < 3)
		return 0;

	rt_p12_moment_accum_t acc = {0};
	RT_P12_AccumulateSurfaceMoments (verts, vertcount, &acc);
	if (acc.num_tris == 0 || acc.total_area <= 0.0f)
		return 0;

	const float inv_area = 1.0f / acc.total_area;
	const float nsign = is_planeback ? -1.0f : 1.0f;
	for (int k = 0; k < 3; k++)
	{
		out->local_center[k] = acc.accum_center[k] * inv_area;
		out->local_normal[k] = plane_normal ? (plane_normal[k] * nsign) : acc.accum_normal[k];
	}
	out->total_area = acc.total_area;
	RT_P12_Normalize3 (out->local_normal);

	RT_P12_SolveLocalLinearFit (&acc, vertcount, out);
	out->valid = 1;
	return 1;
}

static inline void RT_TransformBrushEmissiveFit (
	const rt_brush_emissive_local_fit_t *fit,
	const QrTransform *transf,
	float out_A[3], float out_B[3], float out_C[3],
	float out_center[3], float out_normal[3])
{
	for (int r = 0; r < 3; r++)
	{
		const float *row = transf->matrix[r];
		out_center[r] = row[0] * fit->local_center[0] + row[1] * fit->local_center[1] + row[2] * fit->local_center[2] + row[3];
		out_normal[r] = row[0] * fit->local_normal[0] + row[1] * fit->local_normal[1] + row[2] * fit->local_normal[2];
		if (fit->fit_ok)
		{
			out_A[r] = row[0] * fit->local_A[0] + row[1] * fit->local_A[1] + row[2] * fit->local_A[2];
			out_B[r] = row[0] * fit->local_B[0] + row[1] * fit->local_B[1] + row[2] * fit->local_B[2];
			out_C[r] = row[0] * fit->local_C[0] + row[1] * fit->local_C[1] + row[2] * fit->local_C[2] + row[3];
		}
		else
		{
			out_A[r] = 0.0f;
			out_B[r] = 0.0f;
			out_C[r] = 0.0f;
		}
	}
	RT_P12_Normalize3 (out_normal);
}

static inline uint32_t RT_SkyGridVertexCount (int di, int dj)
{
	if (di <= 0 || dj <= 0)
		return 0u;
	return (uint32_t)((di + 1) * (dj + 1));
}

static inline uint32_t RT_SkyGridIndexCount (int di, int dj)
{
	if (di <= 0 || dj <= 0)
		return 0u;
	return (uint32_t)(di * dj * 6);
}

static inline void RT_SkyBuildGridIndices (int di, int dj, uint32_t *out_indices)
{
	if (di <= 0 || dj <= 0 || !out_indices)
		return;

	const uint32_t stride = (uint32_t)(dj + 1);
	uint32_t       cursor = 0u;

	for (int i = 0; i < di; i++)
	{
		for (int j = 0; j < dj; j++)
		{
			const uint32_t v0 = (uint32_t)i * stride + (uint32_t)j;
			const uint32_t v1 = v0 + 1u;
			const uint32_t v2 = v0 + stride + 1u;
			const uint32_t v3 = v0 + stride;

			out_indices[cursor++] = v0;
			out_indices[cursor++] = v1;
			out_indices[cursor++] = v2;
			out_indices[cursor++] = v0;
			out_indices[cursor++] = v2;
			out_indices[cursor++] = v3;
		}
	}
}

static inline int RT_SpriteBatchKeyMatch (const rt_sprite_batch_key_t *a, const rt_sprite_batch_key_t *b)
{
	if (!a || !b)
		return 0;

	return a->material == b->material &&
	       a->pipelineState == b->pipelineState &&
	       a->blendFuncSrc == b->blendFuncSrc &&
	       a->blendFuncDst == b->blendFuncDst &&
	       a->texCoordScale[0] == b->texCoordScale[0] &&
	       a->texCoordScale[1] == b->texCoordScale[1] &&
	       a->texCoordOffset[0] == b->texCoordOffset[0] &&
	       a->texCoordOffset[1] == b->texCoordOffset[1];
}

static inline void RT_SpriteBuildQuadIndices (uint32_t max_quads, uint32_t *out_indices)
{
	if (!out_indices)
		return;

	for (uint32_t q = 0; q < max_quads; q++)
	{
		const uint32_t vbase = q * 4u;
		const uint32_t ibase = q * 6u;
		out_indices[ibase + 0u] = vbase + 0u;
		out_indices[ibase + 1u] = vbase + 1u;
		out_indices[ibase + 2u] = vbase + 2u;
		out_indices[ibase + 3u] = vbase + 0u;
		out_indices[ibase + 4u] = vbase + 2u;
		out_indices[ibase + 5u] = vbase + 3u;
	}
}

#endif
