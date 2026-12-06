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

#ifndef RT_COSMIC_SKY_H
#define RT_COSMIC_SKY_H

#include <math.h>
#include <stddef.h>
#include <string.h>

#include <qray/qray.h>

#define RT_COSMIC_PRESET_COUNT 5
#define RT_COSMIC_DEG2RAD_F (3.14159265358979323846f / 180.0f)

typedef struct rt_planet_spec_s
{
	int                    enabled;
	float                  pitch;
	float                  yaw;
	float                  angular_radius;
	float                  albedo[3];
	QrSkyPlanetSurfaceType surface_type;
	float                  atmo_color[3];
	float                  atmo_density;
	int                    rings;
	float                  ring_tilt;
	float                  ring_inner;
	float                  ring_outer;
	float                  ring_color[3];
	float                  seed;
} rt_planet_spec_t;

typedef struct rt_cosmic_preset_s
{
	QrCosmicSkyStyle style;
	float            intensity;
	float            seed;
	float            scale;
	float            space_factor;
	float            primary[3];
	float            secondary[3];
	rt_planet_spec_t planets[2];
} rt_cosmic_preset_t;

static inline float RT_CosmicSky_ClampF (float x, float lo, float hi)
{
	if (x < lo)
		return lo;
	return (x > hi) ? hi : x;
}

static inline void RT_CosmicSky_ForwardFromPitchYaw (float pitch_deg, float yaw_deg, float out_dir[3])
{
	const float yaw_rad = yaw_deg * RT_COSMIC_DEG2RAD_F;
	const float pitch_rad = pitch_deg * RT_COSMIC_DEG2RAD_F;
	const float sy = sinf (yaw_rad);
	const float cy = cosf (yaw_rad);
	const float sp = sinf (pitch_rad);
	const float cp = cosf (pitch_rad);

	out_dir[0] = cp * cy;
	out_dir[1] = cp * sy;
	out_dir[2] = -sp;
}

static inline void RT_CosmicSky_ApplyPlanetSpec (QrSkyPlanet *dst, const rt_planet_spec_t *spec)
{
	float dir[3];
	float ring_normal[3];
	float tilt_clamped;

	if (dst == NULL)
		return;

	if (spec == NULL || !spec->enabled)
	{
		memset (dst, 0, sizeof (*dst));
		return;
	}

	RT_CosmicSky_ForwardFromPitchYaw (spec->pitch, spec->yaw, dir);
	tilt_clamped = RT_CosmicSky_ClampF (spec->ring_tilt, 0.0f, 85.0f);
	RT_CosmicSky_ForwardFromPitchYaw (-90.0f + tilt_clamped, spec->yaw + 145.0f, ring_normal);

	dst->enabled = 1;
	dst->direction.data[0] = dir[0];
	dst->direction.data[1] = dir[1];
	dst->direction.data[2] = dir[2];
	dst->angularRadius = RT_CosmicSky_ClampF (spec->angular_radius, 0.01f, 0.50f);
	dst->albedoTint.data[0] = spec->albedo[0];
	dst->albedoTint.data[1] = spec->albedo[1];
	dst->albedoTint.data[2] = spec->albedo[2];
	dst->surfaceType = spec->surface_type;
	dst->atmosphereColor.data[0] = spec->atmo_color[0];
	dst->atmosphereColor.data[1] = spec->atmo_color[1];
	dst->atmosphereColor.data[2] = spec->atmo_color[2];
	dst->atmosphereDensity = spec->atmo_density > 0.0f ? spec->atmo_density : 0.0f;
	dst->ringsEnabled = spec->rings ? 1 : 0;
	dst->ringNormal.data[0] = ring_normal[0];
	dst->ringNormal.data[1] = ring_normal[1];
	dst->ringNormal.data[2] = ring_normal[2];
	dst->ringInnerRadius = spec->ring_inner > 1.0f ? spec->ring_inner : 1.32f;
	dst->ringOuterRadius = spec->ring_outer > dst->ringInnerRadius ? spec->ring_outer : 2.28f;
	dst->ringColor.data[0] = spec->ring_color[0];
	dst->ringColor.data[1] = spec->ring_color[1];
	dst->ringColor.data[2] = spec->ring_color[2];
	dst->seed = spec->seed;
}

static inline const rt_cosmic_preset_t *RT_CosmicSky_GetPreset (int preset_index)
{
	static const rt_cosmic_preset_t kPresets[RT_COSMIC_PRESET_COUNT] = {
		/* 1: Milky Way Night */
		{
			.style = QR_COSMIC_SKY_STYLE_MILKY_WAY,
			.intensity = 1.25f, .seed = 1.0f, .scale = 1.0f, .space_factor = 0.15f,
			.primary = { 0.85f, 0.74f, 0.62f }, .secondary = { 0.38f, 0.52f, 0.85f },
			.planets = { { .enabled = 0 }, { .enabled = 0 } },
		},
		/* 2: Twin-Planet Nebula Rift */
		{
			.style = QR_COSMIC_SKY_STYLE_NEBULA_RIFT,
			.intensity = 1.35f, .seed = 2.5f, .scale = 1.1f, .space_factor = 0.90f,
			.primary = { 0.18f, 0.78f, 0.95f }, .secondary = { 0.92f, 0.24f, 0.58f },
			.planets = {
				{
					.enabled = 1, .pitch = -44.0f, .yaw = 114.0f, .angular_radius = 0.17f,
					.albedo = { 0.38f, 0.66f, 0.88f }, .surface_type = QR_SKY_PLANET_SURFACE_GAS_GIANT,
					.atmo_color = { 0.35f, 0.78f, 1.0f }, .atmo_density = 1.2f,
					.rings = 0, .seed = 3.1f,
				},
				{
					.enabled = 1, .pitch = -54.0f, .yaw = 142.0f, .angular_radius = 0.065f,
					.albedo = { 0.78f, 0.74f, 0.68f }, .surface_type = QR_SKY_PLANET_SURFACE_ROCKY,
					.atmo_color = { 0.65f, 0.75f, 0.90f }, .atmo_density = 0.25f,
					.rings = 0, .seed = 7.4f,
				},
			},
		},
		/* 3: Ringed Gas Giant Orbit */
		{
			.style = QR_COSMIC_SKY_STYLE_NEBULA_RIFT,
			.intensity = 1.30f, .seed = 4.2f, .scale = 1.0f, .space_factor = 0.95f,
			.primary = { 0.20f, 0.72f, 0.96f }, .secondary = { 0.88f, 0.28f, 0.66f },
			.planets = {
				{
					.enabled = 1, .pitch = -44.0f, .yaw = 116.0f, .angular_radius = 0.19f,
					.albedo = { 0.92f, 0.76f, 0.54f }, .surface_type = QR_SKY_PLANET_SURFACE_GAS_GIANT,
					.atmo_color = { 0.95f, 0.78f, 0.48f }, .atmo_density = 1.15f,
					.rings = 1, .ring_tilt = 26.0f, .ring_inner = 1.32f, .ring_outer = 2.28f,
					.ring_color = { 0.88f, 0.78f, 0.64f }, .seed = 5.5f,
				},
				{
					.enabled = 1, .pitch = -35.0f, .yaw = 144.0f, .angular_radius = 0.060f,
					.albedo = { 0.52f, 0.44f, 0.40f }, .surface_type = QR_SKY_PLANET_SURFACE_VOLCANIC,
					.atmo_color = { 0.95f, 0.35f, 0.10f }, .atmo_density = 0.30f,
					.rings = 0, .seed = 9.2f,
				},
			},
		},
		/* 4: Eldritch Alien Void + Volcanic World */
		{
			.style = QR_COSMIC_SKY_STYLE_ALIEN_VOID,
			.intensity = 1.40f, .seed = 6.7f, .scale = 1.15f, .space_factor = 1.0f,
			.primary = { 0.57f, 0.20f, 0.92f }, .secondary = { 0.18f, 0.86f, 0.57f },
			.planets = {
				{
					.enabled = 1, .pitch = -42.0f, .yaw = 115.0f, .angular_radius = 0.18f,
					.albedo = { 0.42f, 0.30f, 0.28f }, .surface_type = QR_SKY_PLANET_SURFACE_VOLCANIC,
					.atmo_color = { 1.0f, 0.32f, 0.12f }, .atmo_density = 1.10f,
					.rings = 0, .seed = 11.3f,
				},
				{
					.enabled = 1, .pitch = -53.0f, .yaw = 143.0f, .angular_radius = 0.072f,
					.albedo = { 0.58f, 0.62f, 0.76f }, .surface_type = QR_SKY_PLANET_SURFACE_ROCKY,
					.atmo_color = { 0.45f, 0.85f, 0.70f }, .atmo_density = 0.45f,
					.rings = 1, .ring_tilt = 32.0f, .ring_inner = 1.38f, .ring_outer = 2.05f,
					.ring_color = { 0.48f, 0.82f, 0.72f }, .seed = 14.0f,
				},
			},
		},
		/* 5: Deep Space Galaxies */
		{
			.style = QR_COSMIC_SKY_STYLE_DEEP_GALAXIES,
			.intensity = 1.35f, .seed = 8.4f, .scale = 1.0f, .space_factor = 1.0f,
			.primary = { 0.95f, 0.76f, 0.52f }, .secondary = { 0.42f, 0.62f, 0.98f },
			.planets = {
				{
					.enabled = 1, .pitch = -44.0f, .yaw = 120.0f, .angular_radius = 0.16f,
					.albedo = { 0.56f, 0.68f, 0.82f }, .surface_type = QR_SKY_PLANET_SURFACE_ROCKY,
					.atmo_color = { 0.45f, 0.72f, 1.0f }, .atmo_density = 1.25f,
					.rings = 1, .ring_tilt = 22.0f, .ring_inner = 1.35f, .ring_outer = 2.15f,
					.ring_color = { 0.76f, 0.84f, 0.96f }, .seed = 2.1f,
				},
				{ .enabled = 0 },
			},
		},
	};

	if (preset_index < 1 || preset_index > RT_COSMIC_PRESET_COUNT)
		return NULL;
	return &kPresets[preset_index - 1];
}

static inline int RT_CosmicSky_ApplyPreset (QrDrawFrameSkyParams *sky_params, int raw_preset)
{
	int                       clamped = raw_preset;
	const rt_cosmic_preset_t *preset;
	int                       i;

	if (sky_params == NULL)
		return 0;

	if (clamped < 0)
		clamped = 0;
	else if (clamped > RT_COSMIC_PRESET_COUNT)
		clamped = RT_COSMIC_PRESET_COUNT;

	if (clamped == 0)
	{
		sky_params->proceduralCosmicStyle = QR_COSMIC_SKY_STYLE_NONE;
		sky_params->proceduralCosmicIntensity = 0.0f;
		sky_params->proceduralCosmicSeed = 0.0f;
		sky_params->proceduralCosmicScale = 1.0f;
		sky_params->proceduralCosmicPrimaryColor.data[0] = 0.0f;
		sky_params->proceduralCosmicPrimaryColor.data[1] = 0.0f;
		sky_params->proceduralCosmicPrimaryColor.data[2] = 0.0f;
		sky_params->proceduralCosmicSecondaryColor.data[0] = 0.0f;
		sky_params->proceduralCosmicSecondaryColor.data[1] = 0.0f;
		sky_params->proceduralCosmicSecondaryColor.data[2] = 0.0f;
		sky_params->proceduralSpaceFactor = 0.0f;
		for (i = 0; i < QR_MAX_SKY_PLANETS; i++)
			memset (&sky_params->proceduralPlanets[i], 0, sizeof (sky_params->proceduralPlanets[i]));
		return 0;
	}

	preset = RT_CosmicSky_GetPreset (clamped);
	sky_params->proceduralCosmicStyle = preset->style;
	sky_params->proceduralCosmicIntensity = preset->intensity;
	sky_params->proceduralCosmicSeed = preset->seed;
	sky_params->proceduralCosmicScale = preset->scale;
	sky_params->proceduralCosmicPrimaryColor.data[0] = preset->primary[0];
	sky_params->proceduralCosmicPrimaryColor.data[1] = preset->primary[1];
	sky_params->proceduralCosmicPrimaryColor.data[2] = preset->primary[2];
	sky_params->proceduralCosmicSecondaryColor.data[0] = preset->secondary[0];
	sky_params->proceduralCosmicSecondaryColor.data[1] = preset->secondary[1];
	sky_params->proceduralCosmicSecondaryColor.data[2] = preset->secondary[2];
	sky_params->proceduralSpaceFactor = preset->space_factor;
	RT_CosmicSky_ApplyPlanetSpec (&sky_params->proceduralPlanets[0], &preset->planets[0]);
	RT_CosmicSky_ApplyPlanetSpec (&sky_params->proceduralPlanets[1], &preset->planets[1]);
	for (i = 2; i < QR_MAX_SKY_PLANETS; i++)
		memset (&sky_params->proceduralPlanets[i], 0, sizeof (sky_params->proceduralPlanets[i]));
	return clamped;
}

#endif
