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
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "rt_cosmic_sky.h"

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

static float Vec3Length (const QrFloat3D v)
{
	return sqrtf (v.data[0] * v.data[0] + v.data[1] * v.data[1] + v.data[2] * v.data[2]);
}

static void Test_DisabledAndClampedPresets (void)
{
	QrDrawFrameSkyParams sky;
	unsigned char       *raw = (unsigned char *)&sky;
	for (size_t i = 0; i < sizeof (sky); i++)
		raw[i] = 0xA5u;

	CHECK (RT_CosmicSky_ApplyPreset (&sky, 0) == 0, "Preset 0 must return 0");
	CHECK (sky.proceduralCosmicStyle == QR_COSMIC_SKY_STYLE_NONE, "Preset 0 must set NONE style");
	CHECK (sky.proceduralSpaceFactor == 0.0f, "Preset 0 must zero spaceFactor");
	for (int i = 0; i < QR_MAX_SKY_PLANETS; i++)
		CHECK (sky.proceduralPlanets[i].enabled == 0, "Preset 0 planet %d must be disabled", i);

	CHECK (RT_CosmicSky_ApplyPreset (&sky, -5) == 0, "Negative preset must clamp to 0");
	CHECK (sky.proceduralCosmicStyle == QR_COSMIC_SKY_STYLE_NONE, "Clamped -5 preset must disable cosmic sky");
	CHECK (RT_CosmicSky_ApplyPreset (&sky, 99) == RT_COSMIC_PRESET_COUNT,
	       "Out-of-range preset 99 must clamp to %d", RT_COSMIC_PRESET_COUNT);
	CHECK (sky.proceduralCosmicStyle == QR_COSMIC_SKY_STYLE_DEEP_GALAXIES,
	       "Clamped preset 99 must select preset 5");
}

static void Test_AllCuratedPresetsAndDirections (void)
{
	const QrCosmicSkyStyle expected_styles[RT_COSMIC_PRESET_COUNT] = {
		QR_COSMIC_SKY_STYLE_MILKY_WAY,
		QR_COSMIC_SKY_STYLE_NEBULA_RIFT,
		QR_COSMIC_SKY_STYLE_NEBULA_RIFT,
		QR_COSMIC_SKY_STYLE_ALIEN_VOID,
		QR_COSMIC_SKY_STYLE_DEEP_GALAXIES,
	};
	const int expected_planets[RT_COSMIC_PRESET_COUNT] = { 0, 2, 2, 2, 1 };

	for (int preset = 1; preset <= RT_COSMIC_PRESET_COUNT; preset++)
	{
		QrDrawFrameSkyParams sky = { 0 };

		CHECK (RT_CosmicSky_ApplyPreset (&sky, preset) == preset, "Preset %d return mismatch", preset);
		CHECK (sky.proceduralCosmicStyle == expected_styles[preset - 1], "Preset %d style mismatch", preset);
		CHECK (isfinite (sky.proceduralCosmicIntensity) && sky.proceduralCosmicIntensity > 0.0f,
		       "Preset %d intensity must be positive and finite", preset);
		CHECK (isfinite (sky.proceduralCosmicScale) && sky.proceduralCosmicScale > 0.0f,
		       "Preset %d scale must be positive and finite", preset);
		CHECK (sky.proceduralSpaceFactor >= 0.0f && sky.proceduralSpaceFactor <= 1.0f,
		       "Preset %d spaceFactor must be in [0, 1]", preset);

		int enabled_count = 0;
		for (int p = 0; p < QR_MAX_SKY_PLANETS; p++)
		{
			const QrSkyPlanet *pl = &sky.proceduralPlanets[p];
			if (!pl->enabled)
				continue;

			enabled_count++;
			const float dir_len = Vec3Length (pl->direction);
			const float ring_len = Vec3Length (pl->ringNormal);

			CHECK (isfinite (dir_len) && fabsf (dir_len - 1.0f) < 1.0e-5f,
			       "Preset %d planet %d direction must be unit length (got %.6f)", preset, p, dir_len);
			CHECK (pl->direction.data[2] > 0.0f,
			       "Preset %d planet %d direction z must be above horizon (got %.6f)", preset, p, pl->direction.data[2]);
			CHECK (isfinite (ring_len) && fabsf (ring_len - 1.0f) < 1.0e-5f,
			       "Preset %d planet %d ringNormal must be unit length (got %.6f)", preset, p, ring_len);
			CHECK (pl->ringNormal.data[2] > 0.0f,
			       "Preset %d planet %d ringNormal z must be positive (got %.6f)", preset, p, pl->ringNormal.data[2]);
			CHECK (pl->ringOuterRadius > pl->ringInnerRadius && pl->ringInnerRadius > 1.0f,
			       "Preset %d planet %d ring radii must satisfy outer > inner > 1.0", preset, p);
		}
		CHECK (enabled_count == expected_planets[preset - 1],
		       "Preset %d enabled planet count mismatch (got %d)", preset, enabled_count);
	}
}

static void Test_ApplyPlanetSpecClampingAndDisable (void)
{
	QrSkyPlanet dst;
	const rt_planet_spec_t invalid_spec = {
		.enabled = 1,
		.pitch = -30.0f,
		.yaw = 90.0f,
		.angular_radius = 9.0f,
		.albedo = { 0.8f, 0.7f, 0.6f },
		.surface_type = QR_SKY_PLANET_SURFACE_GAS_GIANT,
		.atmo_color = { 0.4f, 0.6f, 0.9f },
		.atmo_density = -2.0f,
		.rings = 1,
		.ring_tilt = 140.0f,
		.ring_inner = 0.5f,
		.ring_outer = 1.1f,
		.ring_color = { 0.9f, 0.8f, 0.7f },
		.seed = 4.2f,
	};

	RT_CosmicSky_ApplyPlanetSpec (&dst, &invalid_spec);
	CHECK (dst.enabled == 1, "Enabled spec must mark planet enabled");
	CHECK (fabsf (dst.angularRadius - 0.50f) < 1.0e-6f, "Extreme angularRadius must clamp to 0.50");
	CHECK (dst.atmosphereDensity == 0.0f, "Negative atmo_density must clamp to 0.0");
	CHECK (fabsf (dst.ringInnerRadius - 1.32f) < 1.0e-6f, "Invalid ring_inner <= 1.0 must fall back to 1.32");
	CHECK (fabsf (dst.ringOuterRadius - 2.28f) < 1.0e-6f, "ring_outer <= ringInnerRadius must fall back to 2.28");
	CHECK (fabsf (Vec3Length (dst.direction) - 1.0f) < 1.0e-5f, "Manual planet direction must be unit length");
	CHECK (fabsf (Vec3Length (dst.ringNormal) - 1.0f) < 1.0e-5f, "Extreme ring_tilt must still yield unit ringNormal");
	CHECK (dst.ringNormal.data[2] > 0.0f, "Clamped 85-deg ring_tilt must keep positive ringNormal.z");

	const rt_planet_spec_t disabled_spec = { .enabled = 0, .pitch = -45.0f, .angular_radius = 0.25f };
	RT_CosmicSky_ApplyPlanetSpec (&dst, &disabled_spec);
	CHECK (dst.enabled == 0 && dst.angularRadius == 0.0f && dst.ringsEnabled == 0,
	       "Disabled spec must zero destination QrSkyPlanet");
}

int main (void)
{
	Test_DisabledAndClampedPresets ();
	Test_AllCuratedPresetsAndDirections ();
	Test_ApplyPlanetSpecClampingAndDisable ();

	printf ("rt_cosmic_sky_tests: %d check(s), %d failure(s)\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
