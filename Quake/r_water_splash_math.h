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

#ifndef R_WATER_SPLASH_MATH_H
#define R_WATER_SPLASH_MATH_H

#include <math.h>

#define R_WATER_SPLASH_MIN_SPEED_UNITS    15.0f
#define R_WATER_SPLASH_MAX_SPEED_METERS   10.0f
#define R_WATER_SPLASH_UNIT_IN_METERS     0.025f
#define R_WATER_SPLASH_MAX_SPEED_UNITS    (R_WATER_SPLASH_MAX_SPEED_METERS / R_WATER_SPLASH_UNIT_IN_METERS)
#define R_WATER_SPLASH_COOLDOWN_SEC       0.15
#define R_WATER_SPLASH_VOLUME_EXP_K       4.0f
#define R_WATER_SPLASH_SOUND_ATTENUATION  1.8f

static inline int R_WaterSplash_IsLiquidContents (int contents)
{
	return contents == -3 || contents == -4 || contents == -5;
}

static inline float R_WaterSplash_ComputeSpeed (const float vel[3])
{
	if (!vel)
		return 0.0f;
	return sqrtf (vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
}

static inline float R_WaterSplash_ComputeIntensity (float speedUnitsPerSec)
{
	if (speedUnitsPerSec < R_WATER_SPLASH_MIN_SPEED_UNITS)
		return 0.0f;

	float t = speedUnitsPerSec / R_WATER_SPLASH_MAX_SPEED_UNITS;
	if (t < 0.0f)
		return 0.0f;
	if (t > 1.0f)
		return 1.0f;
	return t;
}

static inline float R_WaterSplash_ComputeSoundVolume (float speedUnitsPerSec)
{
	float t = R_WaterSplash_ComputeIntensity (speedUnitsPerSec);
	if (t <= 0.0f)
		return 0.0f;
	if (t >= 1.0f)
		return 1.0f;
	return (expf (R_WATER_SPLASH_VOLUME_EXP_K * t) - 1.0f) / (expf (R_WATER_SPLASH_VOLUME_EXP_K) - 1.0f);
}

#endif /* R_WATER_SPLASH_MATH_H */
