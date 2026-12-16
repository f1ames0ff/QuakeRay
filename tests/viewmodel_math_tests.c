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

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "rt_viewmodel_math.h"

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(condition, ...)                          \
	do                                                 \
	{                                                  \
		g_checks++;                                    \
		if (!(condition))                              \
		{                                              \
			g_failures++;                              \
			printf ("FAIL: ");                         \
			printf (__VA_ARGS__);                      \
			printf ("\n");                             \
		}                                              \
	} while (0)

static void Test_DefaultsAndClamp (void)
{
	const rt_weapon_pose_t center = RT_WeaponPoseDefault (0);
	const rt_weapon_pose_t right = RT_WeaponPoseDefault (1);

	CHECK (fabsf (center.scale - 1.0f) < 1e-5f, "Default center scale must be 1.0");
	CHECK (center.offset[0] == 0.0f && center.offset[1] == 0.0f && center.offset[2] == 0.0f,
	       "Default center offset must be zero");
	CHECK (center.angles[0] == 0.0f && center.angles[1] == 0.0f && center.angles[2] == 0.0f,
	       "Default center angles must be zero (no yaw twist)");

	CHECK (right.scale > 1.0f, "Default right scale must be > 1.0");
	CHECK (right.offset[1] > 0.0f, "Default right offset[1] must shift right (> 0)");
	CHECK (right.angles[0] == 0.0f && right.angles[1] == 0.0f && right.angles[2] == 0.0f,
	       "Default right angles must be zero (no yaw twist)");
	CHECK (center.fov_scale == 0.0f && center.wide == 0.0f &&
	           right.fov_scale == 0.0f && right.wide == 0.0f,
	       "Default fov_scale and wide must be 0 (inherit global cvars)");

	rt_weapon_pose_t extreme = {
		NAN,
		{999.0f, -999.0f, INFINITY},
		{-90.0f, 180.0f, NAN},
		{200.0f, -200.0f, 1.0f},
		-5.0f,
		99.0f,
	};
	RT_WeaponPoseClamp (&extreme);
	CHECK (fabsf (extreme.scale - 1.0f) < 1e-5f, "NaN scale must reset safely to 1.0");
	CHECK (extreme.offset[0] == RT_WEAPON_OFFSET_MAX && extreme.offset[1] == -RT_WEAPON_OFFSET_MAX &&
	           extreme.offset[2] == 0.0f,
	       "Offsets must clamp cleanly and zero out Inf");
	CHECK (extreme.angles[0] == -RT_WEAPON_ANGLE_MAX && extreme.angles[1] == RT_WEAPON_ANGLE_MAX &&
	           extreme.angles[2] == 0.0f,
	       "Angles must clamp cleanly and zero out NaN");
	CHECK (extreme.muzzle_offset[0] == RT_WEAPON_OFFSET_MAX && extreme.muzzle_offset[1] == -RT_WEAPON_OFFSET_MAX,
	       "Muzzle offsets must clamp cleanly");
	CHECK (extreme.fov_scale == 0.0f, "Non-positive fov_scale must clamp to 0 (inherit global)");
	CHECK (fabsf (extreme.wide - RT_WEAPON_WIDE_MAX) < 1e-5f, "Large wide must clamp to RT_WEAPON_WIDE_MAX");

	rt_weapon_pose_t low_ov = {1.0f, {0}, {0}, {0}, 0.05f, NAN};
	RT_WeaponPoseClamp (&low_ov);
	CHECK (fabsf (low_ov.fov_scale - RT_WEAPON_FOVSCALE_MIN) < 1e-5f,
	       "Positive tiny fov_scale must clamp to RT_WEAPON_FOVSCALE_MIN");
	CHECK (low_ov.wide == 0.0f, "NaN wide must reset cleanly to 0 (inherit global)");

	CHECK (fabsf (RT_WeaponEffectiveFovScale (0.0f, 1.2f) - 1.2f) < 1e-5f,
	       "Effective fov_scale must fall back to global when <= 0");
	CHECK (fabsf (RT_WeaponEffectiveFovScale (1.45f, 1.2f) - 1.45f) < 1e-5f,
	       "Effective fov_scale must use per-weapon override when > 0");
	CHECK (fabsf (RT_WeaponEffectiveWide (0.0f, 1.05f) - 1.05f) < 1e-5f,
	       "Effective wide must fall back to global when <= 0");
	CHECK (fabsf (RT_WeaponEffectiveWide (1.30f, 1.05f) - 1.30f) < 1e-5f,
	       "Effective wide must use per-weapon override when > 0");
}

static void Test_StemExtractionAndMatching (void)
{
	char stem[64];

	RT_WeaponExtractStem ("progs/v_shot2.mdl", stem, sizeof (stem));
	CHECK (strcmp (stem, "v_shot2") == 0, "Expected v_shot2, got %s", stem);

	RT_WeaponExtractStem ("PROGS\\V_ShadAxe3.MDL", stem, sizeof (stem));
	CHECK (strcmp (stem, "v_shadaxe3") == 0, "Expected lowercased v_shadaxe3, got %s", stem);

	CHECK (RT_WeaponMatchScore ("v_shot2", "v_shot") == 0,
	       "Exact entry v_shot must NOT match v_shot2");
	CHECK (RT_WeaponMatchScore ("v_shot2", "v_shot2") == 2,
	       "Exact entry v_shot2 must match with score 2");
	CHECK (RT_WeaponMatchScore ("v_shadaxe3", "v_shadaxe*") == 1,
	       "Wildcard v_shadaxe* must match v_shadaxe3 with score 1");
	CHECK (RT_WeaponMatchScore ("v_shadaxe3", "v_shadaxe3") == 2,
	       "Exact entry v_shadaxe3 must beat wildcard with score 2");
	CHECK (RT_WeaponMatchScore ("", "v_shot") == 0 && RT_WeaponMatchScore ("v_shot", "") == 0,
	       "Empty names must return 0");
}

static void Test_ProjectileSpawnAndMultiplayerSafeguard (void)
{
	const float fwd[3] = {1.0f, 0.0f, 0.0f};
	const float grenade_delta[3] = {0.0f, 0.0f, 0.0f};
	const float rocket_delta[3] = {18.0f, 0.0f, 0.0f};
	const float far_delta[3] = {80.0f, 0.0f, 0.0f};
	const float behind_delta[3] = {-24.0f, 0.0f, 0.0f};

	/* Grenades and nails spawn at player origin (delta·fwd == 0) and must match when player fired. */
	CHECK (RT_WeaponProjectileSpawnMatch (grenade_delta, fwd, 0.02) == 1,
	       "Zero-forward grenade/nail spawn must match when local player just fired");
	CHECK (RT_WeaponProjectileSpawnMatch (rocket_delta, fwd, 0.05) == 1,
	       "Forward rocket spawn must match when local player just fired");

	/* Multiplayer safeguard: enemy shot next to player when local player did not fire must NOT match. */
	CHECK (RT_WeaponProjectileSpawnMatch (grenade_delta, fwd, -1.0) == 0,
	       "Must reject projectile if local player never fired");
	CHECK (RT_WeaponProjectileSpawnMatch (rocket_delta, fwd, 0.35) == 0,
	       "Must reject nearby enemy projectile outside local fire window");

	/* Distance and behind-player guards. */
	CHECK (RT_WeaponProjectileSpawnMatch (far_delta, fwd, 0.01) == 0,
	       "Must reject distant projectiles beyond 64 units");
	CHECK (RT_WeaponProjectileSpawnMatch (behind_delta, fwd, 0.01) == 0,
	       "Must reject projectiles spawning far behind player");

	/* Smooth visual trajectory blend convergence. */
	CHECK (fabsf (RT_WeaponProjectileBlendFactor (0.0, 0.14) - 1.0f) < 1e-5f,
	       "Blend at t=0 must be 1.0");
	CHECK (fabsf (RT_WeaponProjectileBlendFactor (0.07, 0.14) - 0.5f) < 1e-5f,
	       "Blend at half duration must be 0.5");
	CHECK (RT_WeaponProjectileBlendFactor (0.14, 0.14) == 0.0f &&
	           RT_WeaponProjectileBlendFactor (0.50, 0.14) == 0.0f,
	       "Blend at/after duration must return 0.0");
}

static void Test_VariantHelpers (void)
{
	CHECK (RT_WeaponNormalizeMode (0) == 0, "Mode 0 must normalize to 0");
	CHECK (RT_WeaponNormalizeMode (1) == 1, "Mode 1 must normalize to 1");
	CHECK (RT_WeaponNormalizeMode (-1) == 0 && RT_WeaponNormalizeMode (2) == 0 && RT_WeaponNormalizeMode (99) == 0,
	       "Out-of-range modes must normalize to 0");

	CHECK (RT_WeaponNormalizeVariant (RT_WEAPON_VARIANT_CLASSIC) == RT_WEAPON_VARIANT_CLASSIC,
	       "Classic variant must normalize to classic");
	CHECK (RT_WeaponNormalizeVariant (RT_WEAPON_VARIANT_ENHANCED) == RT_WEAPON_VARIANT_ENHANCED,
	       "Enhanced variant must normalize to enhanced");
	CHECK (RT_WeaponNormalizeVariant (-1) == RT_WEAPON_VARIANT_CLASSIC &&
	           RT_WeaponNormalizeVariant (2) == RT_WEAPON_VARIANT_CLASSIC &&
	           RT_WeaponNormalizeVariant (99) == RT_WEAPON_VARIANT_CLASSIC,
	       "Out-of-range variants must normalize to classic");

	CHECK (strcmp (RT_WeaponVariantName (RT_WEAPON_VARIANT_CLASSIC), "classic") == 0,
	       "Classic variant name must be 'classic'");
	CHECK (strcmp (RT_WeaponVariantName (RT_WEAPON_VARIANT_ENHANCED), "enhanced") == 0,
	       "Enhanced variant name must be 'enhanced'");
	CHECK (strcmp (RT_WeaponVariantName (-1), "classic") == 0 &&
	           strcmp (RT_WeaponVariantName (2), "classic") == 0 &&
	           strcmp (RT_WeaponVariantName (99), "classic") == 0,
	       "Out-of-range variant names must fall back to 'classic'");

	CHECK (strcmp (RT_WeaponModeName (0), "classic") == 0,
	       "Mode 0 name must be 'classic'");
	CHECK (strcmp (RT_WeaponModeName (1), "modern") == 0,
	       "Mode 1 name must be 'modern'");
	CHECK (strcmp (RT_WeaponModeName (-1), "classic") == 0 &&
	           strcmp (RT_WeaponModeName (2), "classic") == 0 &&
	           strcmp (RT_WeaponModeName (99), "classic") == 0,
	       "Out-of-range mode names must fall back to 'classic'");
}

int main (void)
{
	Test_DefaultsAndClamp ();
	Test_StemExtractionAndMatching ();
	Test_ProjectileSpawnAndMultiplayerSafeguard ();
	Test_VariantHelpers ();

	printf ("viewmodel_math_tests: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
