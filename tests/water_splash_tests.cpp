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

#include "r_water_splash_math.h"

#include <cmath>
#include <cstdio>

namespace
{

int g_checks = 0;
int g_failures = 0;

void Check (bool cond, const char *label)
{
	g_checks++;
	if (!cond)
	{
		g_failures++;
		std::printf ("FAIL: %s\n", label);
	}
}

bool Near (float a, float b, float eps = 1e-5f)
{
	return std::fabs (a - b) <= eps;
}

} // namespace

int main ()
{
	// Contents classification: only water/slime/lava, never empty/solid/sky.
	Check (R_WaterSplash_IsLiquidContents (-1) == 0, "CONTENTS_EMPTY is not liquid");
	Check (R_WaterSplash_IsLiquidContents (-2) == 0, "CONTENTS_SOLID is not liquid");
	Check (R_WaterSplash_IsLiquidContents (-3) == 1, "CONTENTS_WATER is liquid");
	Check (R_WaterSplash_IsLiquidContents (-4) == 1, "CONTENTS_SLIME is liquid");
	Check (R_WaterSplash_IsLiquidContents (-5) == 1, "CONTENTS_LAVA is liquid");
	Check (R_WaterSplash_IsLiquidContents (-6) == 0, "CONTENTS_SKY is not liquid");

	// Speed calculation.
	Check (Near (R_WaterSplash_ComputeSpeed (nullptr), 0.0f), "null velocity -> 0 speed");
	const float zeroVel[3] = {0.0f, 0.0f, 0.0f};
	Check (Near (R_WaterSplash_ComputeSpeed (zeroVel), 0.0f), "zero velocity -> 0 speed");
	const float diagVel[3] = {300.0f, 400.0f, 0.0f};
	Check (Near (R_WaterSplash_ComputeSpeed (diagVel), 500.0f), "3-4-5 velocity magnitude");

	// Threshold, scaling, and 10 m/s (400 u/s) cap.
	Check (Near (R_WATER_SPLASH_MAX_SPEED_UNITS, 400.0f), "10 m/s equals 400 Quake units/s");
	Check (Near (R_WaterSplash_ComputeSoundVolume (0.0f), 0.0f), "0 speed -> silent");
	Check (Near (R_WaterSplash_ComputeSoundVolume (14.9f), 0.0f), "below min speed -> silent");
	Check (R_WaterSplash_ComputeSoundVolume (15.0f) > 0.0f, "at min speed -> audible");
	const float vHalf = R_WaterSplash_ComputeSoundVolume (200.0f);
	Check (vHalf > 0.05f && vHalf < 0.20f, "5 m/s -> steep exponential decay (~0.12)");
	Check (Near (R_WaterSplash_ComputeSoundVolume (400.0f), 1.0f), "10 m/s -> 1.0 max volume");
	Check (Near (R_WaterSplash_ComputeSoundVolume (800.0f), 1.0f), "20 m/s -> clamped at 1.0");
	Check (Near (R_WaterSplash_ComputeSoundVolume (2000.0f), 1.0f), "50 m/s -> clamped at 1.0");

	const float vLow = R_WaterSplash_ComputeSoundVolume (50.0f);
	const float vMid = R_WaterSplash_ComputeSoundVolume (200.0f);
	const float vHigh = R_WaterSplash_ComputeSoundVolume (400.0f);
	Check (vLow < vMid && vMid < vHigh, "volume increases monotonically with speed up to cap");

	Check (Near (R_WaterSplash_ComputeIntensity (200.0f), 0.5f), "intensity matches 5 m/s");
	Check (Near (R_WaterSplash_ComputeIntensity (900.0f), 1.0f), "intensity clamped at 10 m/s");

	std::printf ("water_splash_tests: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures ? 1 : 0;
}
