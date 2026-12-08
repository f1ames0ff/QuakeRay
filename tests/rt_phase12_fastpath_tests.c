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

#include "rt_phase12_helpers.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

#define STR_HELPER(x) #x
#define STR(x) STR_HELPER (x)
#define CHECK(expr)                                                               \
	do                                                                            \
	{                                                                             \
		if (!(expr))                                                              \
		{                                                                         \
			fputs ("FAIL line " STR (__LINE__) ": " #expr "\n", stderr);          \
			g_failures++;                                                         \
		}                                                                         \
	} while (0)

#define CHECK_NEAR(a, b, eps) CHECK (fabs ((double)(a) - (double)(b)) <= (double)(eps))

static QrTransform make_rigid_transform (float angle_rad, float tx, float ty, float tz)
{
	const float c = cosf (angle_rad);
	const float s = sinf (angle_rad);
	QrTransform tr = {
		.matrix = {
			{c, -s, 0.0f, tx},
			{s, c, 0.0f, ty},
			{0.0f, 0.0f, 1.0f, tz},
		},
	};
	return tr;
}

static void apply_transform_pt (const QrTransform *tr, const float in[3], float out[3])
{
	for (int r = 0; r < 3; r++)
	{
		out[r] = tr->matrix[r][0] * in[0] + tr->matrix[r][1] * in[1] + tr->matrix[r][2] * in[2] +
		         tr->matrix[r][3];
	}
}

static void test_local_brush_emissive_fit_transform_equiv (void)
{
	const QrVertex local_quad[4] = {
		{.position = {-16.0f, -8.0f, 32.0f}, .texCoord = {0.0f, 0.0f}},
		{.position = {16.0f, -8.0f, 32.0f}, .texCoord = {1.0f, 0.0f}},
		{.position = {16.0f, 24.0f, 48.0f}, .texCoord = {1.0f, 2.0f}},
		{.position = {-16.0f, 24.0f, 48.0f}, .texCoord = {0.0f, 2.0f}},
	};
	const float local_plane_normal[3] = {0.0f, -0.4472136f, 0.8944272f};

	rt_brush_emissive_local_fit_t local_fit = {0};
	CHECK (RT_ComputeLocalBrushEmissiveFit (local_quad, 4, local_plane_normal, 0, &local_fit) == 1);
	CHECK (local_fit.valid == 1);
	CHECK (local_fit.fit_ok == 1);
	CHECK (local_fit.total_area > 0.0f);

	const QrTransform tr = make_rigid_transform (0.78539816f, 128.0f, -64.0f, 24.0f);
	QrVertex          world_quad[4] = {0};
	for (int i = 0; i < 4; i++)
	{
		world_quad[i] = local_quad[i];
		apply_transform_pt (&tr, local_quad[i].position, world_quad[i].position);
	}
	float world_plane_normal[3] = {
		tr.matrix[0][0] * local_plane_normal[0] + tr.matrix[0][1] * local_plane_normal[1] +
			tr.matrix[0][2] * local_plane_normal[2],
		tr.matrix[1][0] * local_plane_normal[0] + tr.matrix[1][1] * local_plane_normal[1] +
			tr.matrix[1][2] * local_plane_normal[2],
		tr.matrix[2][0] * local_plane_normal[0] + tr.matrix[2][1] * local_plane_normal[1] +
			tr.matrix[2][2] * local_plane_normal[2],
	};

	rt_brush_emissive_local_fit_t direct_world_fit = {0};
	CHECK (RT_ComputeLocalBrushEmissiveFit (world_quad, 4, world_plane_normal, 0, &direct_world_fit) == 1);
	CHECK (direct_world_fit.valid == 1);
	CHECK (direct_world_fit.fit_ok == 1);

	float xform_A[3], xform_B[3], xform_C[3], xform_center[3], xform_normal[3];
	RT_TransformBrushEmissiveFit (&local_fit, &tr, xform_A, xform_B, xform_C, xform_center, xform_normal);

	CHECK_NEAR (local_fit.total_area, direct_world_fit.total_area, 1e-3);
	for (int k = 0; k < 3; k++)
	{
		CHECK_NEAR (xform_A[k], direct_world_fit.local_A[k], 1e-4);
		CHECK_NEAR (xform_B[k], direct_world_fit.local_B[k], 1e-4);
		CHECK_NEAR (xform_C[k], direct_world_fit.local_C[k], 1e-3);
		CHECK_NEAR (xform_center[k], direct_world_fit.local_center[k], 1e-3);
		CHECK_NEAR (xform_normal[k], direct_world_fit.local_normal[k], 1e-5);
	}

	rt_brush_emissive_local_fit_t planeback_fit = {0};
	CHECK (RT_ComputeLocalBrushEmissiveFit (local_quad, 4, local_plane_normal, 1, &planeback_fit) == 1);
	for (int k = 0; k < 3; k++)
		CHECK_NEAR (planeback_fit.local_normal[k], -local_fit.local_normal[k], 1e-5);

	rt_brush_emissive_local_fit_t degen_fit = {0};
	CHECK (RT_ComputeLocalBrushEmissiveFit (local_quad, 2, local_plane_normal, 0, &degen_fit) == 0);
	CHECK (degen_fit.valid == 0);
}

static void verify_sky_grid_case (int di, int dj)
{
	const uint32_t vcount = RT_SkyGridVertexCount (di, dj);
	const uint32_t icount = RT_SkyGridIndexCount (di, dj);
	CHECK (vcount == (uint32_t)((di + 1) * (dj + 1)));
	CHECK (icount == (uint32_t)(di * dj * 6));

	uint32_t *indices = (uint32_t *)malloc (sizeof (uint32_t) * icount);
	CHECK (indices != NULL);
	if (!indices)
		return;

	RT_SkyBuildGridIndices (di, dj, indices);

	for (uint32_t k = 0; k < icount; k++)
		CHECK (indices[k] < vcount);

	const uint32_t stride = (uint32_t)(dj + 1);
	CHECK (indices[0] == 0u);
	CHECK (indices[1] == 1u);
	CHECK (indices[2] == stride + 1u);
	CHECK (indices[3] == 0u);
	CHECK (indices[4] == stride + 1u);
	CHECK (indices[5] == stride);

	const uint32_t last_base = icount - 6u;
	const uint32_t v0 = (uint32_t)(di - 1) * stride + (uint32_t)(dj - 1);
	CHECK (indices[last_base + 0u] == v0);
	CHECK (indices[last_base + 1u] == v0 + 1u);
	CHECK (indices[last_base + 2u] == v0 + stride + 1u);
	CHECK (indices[last_base + 3u] == v0);
	CHECK (indices[last_base + 4u] == v0 + stride + 1u);
	CHECK (indices[last_base + 5u] == v0 + stride);

	free (indices);
}

static void test_sky_grid_topology (void)
{
	CHECK (RT_SkyGridVertexCount (0, 12) == 0u);
	CHECK (RT_SkyGridIndexCount (12, 0) == 0u);
	verify_sky_grid_case (12, 24);
	verify_sky_grid_case (12, 12);
}

static void test_sprite_batch_key_matching (void)
{
	const rt_sprite_batch_key_t base = {
		.material = (QrMaterial)42u,
		.pipelineState = 0x15u,
		.blendFuncSrc = 1u,
		.blendFuncDst = 2u,
		.texCoordScale = {1.0f, 1.0f},
		.texCoordOffset = {0.0f, 0.0f},
	};
	const rt_sprite_batch_key_t same = base;
	CHECK (RT_SpriteBatchKeyMatch (&base, &same) == 1);
	CHECK (RT_SpriteBatchKeyMatch (&base, NULL) == 0);
	CHECK (RT_SpriteBatchKeyMatch (NULL, &same) == 0);

	rt_sprite_batch_key_t diff = base;
	diff.material = (QrMaterial)43u;
	CHECK (RT_SpriteBatchKeyMatch (&base, &diff) == 0);

	diff = base;
	diff.pipelineState = 0x16u;
	CHECK (RT_SpriteBatchKeyMatch (&base, &diff) == 0);

	diff = base;
	diff.blendFuncSrc = 3u;
	CHECK (RT_SpriteBatchKeyMatch (&base, &diff) == 0);

	diff = base;
	diff.blendFuncDst = 4u;
	CHECK (RT_SpriteBatchKeyMatch (&base, &diff) == 0);

	diff = base;
	diff.texCoordScale[0] = 2.0f;
	CHECK (RT_SpriteBatchKeyMatch (&base, &diff) == 0);

	diff = base;
	diff.texCoordScale[1] = 2.0f;
	CHECK (RT_SpriteBatchKeyMatch (&base, &diff) == 0);

	diff = base;
	diff.texCoordOffset[0] = 0.25f;
	CHECK (RT_SpriteBatchKeyMatch (&base, &diff) == 0);

	diff = base;
	diff.texCoordOffset[1] = 0.25f;
	CHECK (RT_SpriteBatchKeyMatch (&base, &diff) == 0);
}

static void test_sprite_quad_indices (void)
{
	uint32_t sentinel = 0xDEADBEEFu;
	RT_SpriteBuildQuadIndices (0u, &sentinel);
	CHECK (sentinel == 0xDEADBEEFu);

	uint32_t one[6] = {0};
	RT_SpriteBuildQuadIndices (1u, one);
	CHECK (one[0] == 0u && one[1] == 1u && one[2] == 2u);
	CHECK (one[3] == 0u && one[4] == 2u && one[5] == 3u);

	uint32_t *many = (uint32_t *)malloc (sizeof (uint32_t) * 512u * 6u);
	CHECK (many != NULL);
	if (!many)
		return;

	RT_SpriteBuildQuadIndices (512u, many);
	for (uint32_t q = 0; q < 512u; q++)
	{
		const uint32_t v = q * 4u;
		const uint32_t b = q * 6u;
		CHECK (many[b + 0u] == v + 0u);
		CHECK (many[b + 1u] == v + 1u);
		CHECK (many[b + 2u] == v + 2u);
		CHECK (many[b + 3u] == v + 0u);
		CHECK (many[b + 4u] == v + 2u);
		CHECK (many[b + 5u] == v + 3u);
		for (uint32_t k = 0; k < 6u; k++)
			CHECK (many[b + k] < 512u * 4u);
	}
	free (many);
}

int main (void)
{
	test_local_brush_emissive_fit_transform_equiv ();
	test_sky_grid_topology ();
	test_sprite_batch_key_matching ();
	test_sprite_quad_indices ();

	if (g_failures != 0)
	{
		fputs ("FAILED rt_phase12_fastpath_tests assertions\n", stderr);
		return 1;
	}
	puts ("rt_phase12_fastpath_tests PASSED");
	return 0;
}
