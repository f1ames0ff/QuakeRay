/*
Copyright (C) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

#ifndef SHARED_MENU_OPTIONS_LOGIC_H
#define SHARED_MENU_OPTIONS_LOGIC_H

#include <math.h>
#include <stdint.h>

typedef enum menu_hud_detail_e
{
	MENU_HUD_DETAIL_CLASSIC_FULL = 0,
	MENU_HUD_DETAIL_CLASSIC = 1,
	MENU_HUD_DETAIL_MINIMAL = 2,
	MENU_HUD_DETAIL_NONE = 3,
	MENU_HUD_DETAIL_COUNT = 4
} menu_hud_detail_t;

static inline int MenuOpt_ClampInt (int value, int min_val, int max_val)
{
	if (value < min_val)
		return min_val;
	if (value > max_val)
		return max_val;
	return value;
}

static inline int MenuOpt_WrapStep (int raw_value, int dir, int count)
{
	int cur;
	int step;

	if (count <= 0)
		return 0;
	cur = MenuOpt_ClampInt (raw_value, 0, count - 1);
	step = (dir < 0) ? -1 : ((dir > 0) ? 1 : 0);
	return (cur + count + step) % count;
}

static inline int MenuOpt_HudDetailFromCvars (float viewsize, int hud_minimal)
{
	if (viewsize >= 120.0f)
		return MENU_HUD_DETAIL_NONE;
	if (viewsize < 110.0f)
		return MENU_HUD_DETAIL_CLASSIC_FULL;
	return hud_minimal ? MENU_HUD_DETAIL_MINIMAL : MENU_HUD_DETAIL_CLASSIC;
}

static inline int MenuOpt_StepHudDetail (
	float viewsize, int hud_minimal, int dir, float *out_viewsize, int *out_minimal)
{
	static const float viewsize_table[MENU_HUD_DETAIL_COUNT] = {100.0f, 110.0f, 110.0f, 120.0f};
	static const int   minimal_table[MENU_HUD_DETAIL_COUNT] = {0, 0, 1, 0};
	const int          cur = MenuOpt_HudDetailFromCvars (viewsize, hud_minimal);
	const int          next = MenuOpt_WrapStep (cur, dir, MENU_HUD_DETAIL_COUNT);

	if (out_viewsize)
		*out_viewsize = viewsize_table[next];
	if (out_minimal)
		*out_minimal = minimal_table[next];
	return next;
}

static inline const char *MenuOpt_HudDetailName (float viewsize, int hud_minimal)
{
	static const char *const names[MENU_HUD_DETAIL_COUNT] = {"classic full", "classic", "minimal", "none"};
	return names[MenuOpt_HudDetailFromCvars (viewsize, hud_minimal)];
}

static inline int MenuOpt_ClampQuality (int raw_value, int max_level)
{
	const int clamped_max = MenuOpt_ClampInt (max_level, 0, 4);
	return MenuOpt_ClampInt (raw_value, 0, clamped_max);
}

static inline int MenuOpt_StepQuality (int raw_value, int dir, int max_level)
{
	const int clamped_max = MenuOpt_ClampInt (max_level, 0, 4);
	const int cur = MenuOpt_ClampInt (raw_value, 0, clamped_max);
	const int step = (dir > 0) ? 1 : ((dir < 0) ? -1 : 0);
	return MenuOpt_ClampInt (cur + step, 0, clamped_max);
}

static inline const char *MenuOpt_QualityName (int raw_value, int max_level)
{
	static const char *const names[5] = {"low", "medium", "high", "ultra", "extreme"};
	return names[MenuOpt_ClampQuality (raw_value, max_level)];
}

static inline float MenuOpt_EffectiveEffectValue (int enabled, float value, float max_val)
{
	if (!enabled || max_val <= 0.0f || !(value >= 0.0f))
		return 0.0f;
	if (value > max_val)
		return max_val;
	return value;
}

static inline int MenuOpt_StepHrtfMode (int raw_mode, int dir)
{
	return MenuOpt_WrapStep (raw_mode, dir, 3);
}

static inline const char *MenuOpt_HrtfLabel (int raw_mode, int hrtf_active)
{
	const int mode = MenuOpt_ClampInt (raw_mode, 0, 2);
	if (mode == 0)
		return "off";
	if (mode == 1)
		return "on";
	return hrtf_active ? "auto (on)" : "auto (off)";
}

static inline int MenuOpt_StepWaterWarp (int raw_mode, int dir)
{
	return MenuOpt_WrapStep (raw_mode, dir, 3);
}

static inline const char *MenuOpt_WaterWarpName (int raw_mode)
{
	static const char *const names[3] = {"off", "waves", "fov"};
	return names[MenuOpt_ClampInt (raw_mode, 0, 2)];
}

static inline int MenuOpt_StepCenterprintBg (int raw_mode, int dir)
{
	return MenuOpt_WrapStep (raw_mode, dir, 4);
}

static inline const char *MenuOpt_CenterprintBgName (int raw_mode)
{
	static const char *const names[4] = {"off", "text box", "menu box", "menu strip"};
	return names[MenuOpt_ClampInt (raw_mode, 0, 3)];
}

static inline int MenuOpt_ParticlesModeForDependentEnable (int current_r_particles, int enabling_dependent)
{
	if (enabling_dependent && current_r_particles == 0)
		return 2;
	return current_r_particles;
}

static inline int MenuOpt_StepAcousticsMode (int raw_mode, int dir)
{
	return MenuOpt_WrapStep (raw_mode, dir, 3);
}

static inline const char *MenuOpt_AcousticsName (int raw_mode, int available)
{
	static const char *const names[3] = {"off", "subtle", "normal"};
	if (!available)
		return "unavailable";
	return names[MenuOpt_ClampInt (raw_mode, 0, 2)];
}

static inline int MenuOpt_StepSpatialMode (int raw_mode, int dir)
{
	return MenuOpt_WrapStep (raw_mode, dir, 3);
}

static inline const char *MenuOpt_SpatialName (int raw_mode)
{
	static const char *const names[3] = {"off", "neutral", "kemar"};
	return names[MenuOpt_ClampInt (raw_mode, 0, 2)];
}

static inline float MenuOpt_SliderFraction (float value, float min_val, float max_val)
{
	float frac;

	if (max_val <= min_val)
		return 0.0f;
	frac = (value - min_val) / (max_val - min_val);
	if (!(frac >= 0.0f))
		return 0.0f;
	if (frac > 1.0f)
		return 1.0f;
	return frac;
}

#endif /* SHARED_MENU_OPTIONS_LOGIC_H */
