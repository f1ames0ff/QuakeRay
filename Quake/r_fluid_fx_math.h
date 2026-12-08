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

#ifndef R_FLUID_FX_MATH_H
#define R_FLUID_FX_MATH_H

#include <stddef.h>
#include <stdint.h>
#include <qray/qray.h>

#ifdef __cplusplus
extern "C" {
#endif

#define R_FLUID_FX_MAX_FRAME_SPLASHES 20u
#define R_FLUID_FX_DEDUP_SLOTS        32u

typedef int (*fluid_medium_sampler_fn) (const float pos[3], void *user_data);

typedef struct
{
	int32_t kind;
	float   mins[3];
	float   maxs[3];
} fluid_leaf_box_t;

typedef enum
{
	FLUID_ACTION_NONE = 0,
	FLUID_ACTION_ENTRY = 1,
	FLUID_ACTION_EXIT = 2,
	FLUID_ACTION_WAKE = 3,
} fluid_entity_action_kind_t;

typedef struct
{
	float    prev_feet[3];
	float    prev_center[3];
	float    prev_top[3];
	double   last_update_time;
	double   last_wake_time;
	int32_t  prev_feet_kind;
	int32_t  prev_top_kind;
	uint8_t  valid;
} fluid_entity_state_t;

typedef struct
{
	fluid_entity_action_kind_t kind;
	float                      seg_start[3];
	float                      seg_end[3];
	float                      velocity[3];
	float                      size_scale;
	float                      impact_energy;
	QrLiquidSplashFlags        flags;
} fluid_entity_action_t;

typedef struct
{
	float    pos[3];
	double   time;
	int32_t  kind;
	float    energy;
	uint8_t  valid;
} fluid_splash_dedup_entry_t;

typedef struct
{
	uint32_t                   frame_count;
	uint32_t                   dedup_cursor;
	fluid_splash_dedup_entry_t dedup[R_FLUID_FX_DEDUP_SLOTS];
} fluid_splash_budget_t;

uint32_t R_FluidFX_MergeLeafBoxes (fluid_leaf_box_t *boxes, size_t count,
                                   QrMediumVolume *out_vols, uint32_t max_vols);

int R_FluidFX_BinarySearchCrossing (fluid_medium_sampler_fn sampler, void *user_data,
                                    const float p0[3], const float p1[3],
                                    int32_t k0, int32_t k1,
                                    float out_hit_pos[3], int32_t *out_surface_kind,
                                    int *out_air_to_liquid);

void R_FluidFX_ProbeSurfaceNormal (fluid_medium_sampler_fn sampler, void *user_data,
                                   const float hit_pos[3], const float air_dir_hint[3],
                                   float out_normal[3]);

void R_FluidFX_EvaluateEntityCrossing (fluid_entity_state_t *st,
                                       const float cur_feet[3], const float cur_center[3],
                                       const float cur_top[3],
                                       int32_t feet_kind, int32_t top_kind,
                                       int32_t top_above_kind,
                                       float radius_xy, float height, double time_now,
                                       fluid_entity_action_t *out_action);

void R_FluidFX_ResetBudget (fluid_splash_budget_t *budget, int reset_dedup);

int R_FluidFX_TryAcceptSplashBudget (fluid_splash_budget_t *budget, const float pos[3],
                                     int32_t kind, float energy, double time_now);

#ifdef __cplusplus
}
#endif

#endif /* R_FLUID_FX_MATH_H */
