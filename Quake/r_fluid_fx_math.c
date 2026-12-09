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

#include "r_fluid_fx_math.h"

#include <float.h>
#include <math.h>

static int IsLiquidMediumKind (int32_t kind)
{
	return kind == QR_PARTICLE_MEDIUM_WATER ||
	       kind == QR_PARTICLE_MEDIUM_SLIME ||
	       kind == QR_PARTICLE_MEDIUM_LAVA;
}

static float ClampF (float v, float lo, float hi)
{
	if (!isfinite (v))
		return lo;
	if (v < lo)
		return lo;
	if (v > hi)
		return hi;
	return v;
}

static double ClampD (double v, double lo, double hi)
{
	if (v < lo)
		return lo;
	if (v > hi)
		return hi;
	return v;
}

static void Copy3 (const float src[3], float dst[3])
{
	dst[0] = src[0];
	dst[1] = src[1];
	dst[2] = src[2];
}

static float DistSq3 (const float a[3], const float b[3])
{
	const float dx = a[0] - b[0];
	const float dy = a[1] - b[1];
	const float dz = a[2] - b[2];
	return dx * dx + dy * dy + dz * dz;
}

static float BoxVolume (const fluid_leaf_box_t *b)
{
	const float dx = fmaxf (0.0f, b->maxs[0] - b->mins[0]);
	const float dy = fmaxf (0.0f, b->maxs[1] - b->mins[1]);
	const float dz = fmaxf (0.0f, b->maxs[2] - b->mins[2]);
	return dx * dy * dz;
}

static fluid_leaf_box_t UnionBox (const fluid_leaf_box_t *a, const fluid_leaf_box_t *b)
{
	fluid_leaf_box_t u = *a;
	for (int axis = 0; axis < 3; axis++)
	{
		u.mins[axis] = fminf (a->mins[axis], b->mins[axis]);
		u.maxs[axis] = fmaxf (a->maxs[axis], b->maxs[axis]);
	}
	return u;
}

static int BoxesOverlapOrTouch (const fluid_leaf_box_t *a, const fluid_leaf_box_t *b, float eps)
{
	for (int axis = 0; axis < 3; axis++)
	{
		if (a->maxs[axis] + eps < b->mins[axis] || b->maxs[axis] + eps < a->mins[axis])
			return 0;
	}
	return 1;
}

static int CanTightMerge (const fluid_leaf_box_t *a, const fluid_leaf_box_t *b)
{
	static const float kEps = 2.0f;
	if (a->kind != b->kind || !BoxesOverlapOrTouch (a, b, kEps))
		return 0;

	int matching_axes = 0;
	for (int axis = 0; axis < 3; axis++)
	{
		if (fabsf (a->mins[axis] - b->mins[axis]) <= kEps &&
		    fabsf (a->maxs[axis] - b->maxs[axis]) <= kEps)
		{
			matching_axes++;
		}
	}
	if (matching_axes >= 2)
		return 1;

	const fluid_leaf_box_t u = UnionBox (a, b);
	const float            vu = BoxVolume (&u);
	const float            sum = BoxVolume (a) + BoxVolume (b);
	return vu <= sum * 1.15f + 1.0f;
}

static size_t FilterValidLiquidBoxes (fluid_leaf_box_t *boxes, size_t count)
{
	size_t n = 0u;
	for (size_t i = 0u; i < count; i++)
	{
		if (!IsLiquidMediumKind (boxes[i].kind))
			continue;
		if (boxes[i].maxs[0] <= boxes[i].mins[0] ||
		    boxes[i].maxs[1] <= boxes[i].mins[1] ||
		    boxes[i].maxs[2] <= boxes[i].mins[2])
		{
			continue;
		}
		boxes[n++] = boxes[i];
	}
	return n;
}

static size_t RunTightMergePass (fluid_leaf_box_t *boxes, size_t n)
{
	int changed = 1;
	while (changed)
	{
		changed = 0;
		for (size_t i = 0u; i < n; i++)
		{
			for (size_t j = i + 1u; j < n;)
			{
				if (CanTightMerge (&boxes[i], &boxes[j]))
				{
					boxes[i] = UnionBox (&boxes[i], &boxes[j]);
					boxes[j] = boxes[--n];
					changed = 1;
				}
				else
				{
					j++;
				}
			}
		}
	}
	return n;
}

static int FindBestCoarseMergePair (const fluid_leaf_box_t *boxes, size_t n,
                                    size_t *out_i, size_t *out_j)
{
	float best_cost = FLT_MAX;
	int   found = 0;

	for (size_t i = 0u; i < n; i++)
	{
		const float vi = BoxVolume (&boxes[i]);
		for (size_t j = i + 1u; j < n; j++)
		{
			if (boxes[i].kind != boxes[j].kind)
				continue;
			const fluid_leaf_box_t u = UnionBox (&boxes[i], &boxes[j]);
			const float            vj = BoxVolume (&boxes[j]);
			const float            cost = BoxVolume (&u) - fmaxf (vi, vj);
			if (!found || cost < best_cost)
			{
				found = 1;
				best_cost = cost;
				*out_i = i;
				*out_j = j;
			}
		}
	}
	return found;
}

static uint32_t EmitMediumVolumes (const fluid_leaf_box_t *boxes, size_t count,
                                   QrMediumVolume *out_vols, uint32_t max_vols)
{
	const uint32_t out_count = (count < (size_t)max_vols) ? (uint32_t)count : max_vols;
	for (uint32_t i = 0u; i < out_count; i++)
	{
		const fluid_leaf_box_t *b = &boxes[i];
		QrMediumVolume         *v = &out_vols[i];
		*v = (QrMediumVolume){0};

		const float hx = fmaxf (1.0f, 0.5f * (b->maxs[0] - b->mins[0]));
		const float hy = fmaxf (1.0f, 0.5f * (b->maxs[1] - b->mins[1]));
		const float hz = fmaxf (1.0f, 0.5f * (b->maxs[2] - b->mins[2]));
		const float cx = 0.5f * (b->mins[0] + b->maxs[0]);
		const float cy = 0.5f * (b->mins[1] + b->maxs[1]);
		const float cz = 0.5f * (b->mins[2] + b->maxs[2]);

		v->worldFromLocal.matrix[0][0] = hx;
		v->worldFromLocal.matrix[0][3] = cx;
		v->worldFromLocal.matrix[1][1] = hy;
		v->worldFromLocal.matrix[1][3] = cy;
		v->worldFromLocal.matrix[2][2] = hz;
		v->worldFromLocal.matrix[2][3] = cz;

		v->kind = (QrParticleMediumKind)b->kind;
		if (b->kind == QR_PARTICLE_MEDIUM_LAVA)
		{
			v->priority = 30;
			v->flags = QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT;
		}
		else if (b->kind == QR_PARTICLE_MEDIUM_SLIME)
		{
			v->priority = 20;
		}
		else
		{
			v->priority = 10;
		}
	}
	return out_count;
}

uint32_t R_FluidFX_MergeLeafBoxes (fluid_leaf_box_t *boxes, size_t count,
                                   QrMediumVolume *out_vols, uint32_t max_vols)
{
	if (boxes == NULL || count == 0u || out_vols == NULL || max_vols == 0u)
		return 0u;

	size_t n = FilterValidLiquidBoxes (boxes, count);
	if (n == 0u)
		return 0u;

	n = RunTightMergePass (boxes, n);
	while (n > (size_t)max_vols)
	{
		size_t best_i = 0u;
		size_t best_j = 0u;
		if (!FindBestCoarseMergePair (boxes, n, &best_i, &best_j))
			break;
		boxes[best_i] = UnionBox (&boxes[best_i], &boxes[best_j]);
		boxes[best_j] = boxes[--n];
	}

	return EmitMediumVolumes (boxes, n, out_vols, max_vols);
}

int R_FluidFX_BinarySearchCrossing (fluid_medium_sampler_fn sampler, void *user_data,
                                    const float p0[3], const float p1[3],
                                    int32_t k0, int32_t k1,
                                    float out_hit_pos[3], int32_t *out_surface_kind,
                                    int *out_air_to_liquid)
{
	if (sampler == NULL || p0 == NULL || p1 == NULL || out_hit_pos == NULL)
		return 0;

	const int liq0 = IsLiquidMediumKind (k0);
	const int liq1 = IsLiquidMediumKind (k1);
	if (liq0 == liq1)
		return 0;

	float   air_pt[3], liq_pt[3];
	int32_t surf_kind = liq0 ? k0 : k1;
	int     air_to_liq = (!liq0 && liq1) ? 1 : 0;

	if (air_to_liq)
	{
		Copy3 (p0, air_pt);
		Copy3 (p1, liq_pt);
	}
	else
	{
		Copy3 (p1, air_pt);
		Copy3 (p0, liq_pt);
	}

	for (int iter = 0; iter < 8; iter++)
	{
		float mid[3] = {
			0.5f * (air_pt[0] + liq_pt[0]),
			0.5f * (air_pt[1] + liq_pt[1]),
			0.5f * (air_pt[2] + liq_pt[2]),
		};
		const int32_t km = sampler (mid, user_data);
		if (IsLiquidMediumKind (km))
		{
			Copy3 (mid, liq_pt);
			surf_kind = km;
		}
		else
		{
			Copy3 (mid, air_pt);
		}
	}

	out_hit_pos[0] = 0.5f * (air_pt[0] + liq_pt[0]);
	out_hit_pos[1] = 0.5f * (air_pt[1] + liq_pt[1]);
	out_hit_pos[2] = 0.5f * (air_pt[2] + liq_pt[2]);
	if (out_surface_kind != NULL)
		*out_surface_kind = surf_kind;
	if (out_air_to_liquid != NULL)
		*out_air_to_liquid = air_to_liq;
	return 1;
}

void R_FluidFX_ProbeSurfaceNormal (fluid_medium_sampler_fn sampler, void *user_data,
                                   const float hit_pos[3], const float air_dir_hint[3],
                                   float out_normal[3])
{
	static const float kUp[3] = {0.0f, 0.0f, 1.0f};
	static const float kProbeStep = 4.0f;

	if (sampler == NULL || hit_pos == NULL)
	{
		Copy3 (kUp, out_normal);
		return;
	}

	float p_up[3] = {hit_pos[0], hit_pos[1], hit_pos[2] + kProbeStep};
	float p_dn[3] = {hit_pos[0], hit_pos[1], hit_pos[2] - kProbeStep};
	const int z_up_liq = IsLiquidMediumKind (sampler (p_up, user_data));
	const int z_dn_liq = IsLiquidMediumKind (sampler (p_dn, user_data));
	if (!z_up_liq && z_dn_liq)
	{
		Copy3 (kUp, out_normal);
		return;
	}
	if (z_up_liq && !z_dn_liq)
	{
		out_normal[0] = 0.0f;
		out_normal[1] = 0.0f;
		out_normal[2] = -1.0f;
		return;
	}

	float grad[3] = {0.0f, 0.0f, 0.0f};
	for (int axis = 0; axis < 3; axis++)
	{
		float pp[3], pn[3];
		Copy3 (hit_pos, pp);
		Copy3 (hit_pos, pn);
		pp[axis] += kProbeStep;
		pn[axis] -= kProbeStep;
		const int lp = IsLiquidMediumKind (sampler (pp, user_data));
		const int ln = IsLiquidMediumKind (sampler (pn, user_data));
		grad[axis] = (float)(ln - lp);
	}

	const float len_sq = grad[0] * grad[0] + grad[1] * grad[1] + grad[2] * grad[2];
	if (len_sq > 1e-4f)
	{
		const float inv = 1.0f / sqrtf (len_sq);
		out_normal[0] = grad[0] * inv;
		out_normal[1] = grad[1] * inv;
		out_normal[2] = grad[2] * inv;
		return;
	}

	if (air_dir_hint != NULL)
	{
		const float h_sq = air_dir_hint[0] * air_dir_hint[0] +
		                   air_dir_hint[1] * air_dir_hint[1] +
		                   air_dir_hint[2] * air_dir_hint[2];
		if (h_sq > 1e-4f)
		{
			const float inv = 1.0f / sqrtf (h_sq);
			out_normal[0] = air_dir_hint[0] * inv;
			out_normal[1] = air_dir_hint[1] * inv;
			out_normal[2] = air_dir_hint[2] * inv;
			return;
		}
	}

	Copy3 (kUp, out_normal);
}

static void StoreEntitySampleState (fluid_entity_state_t *st,
                                    const fluid_entity_sample_t *s,
                                    int reset_wake)
{
	Copy3 (s->feet, st->prev_feet);
	Copy3 (s->center, st->prev_center);
	Copy3 (s->top, st->prev_top);
	st->prev_feet_kind = s->feet_kind;
	st->prev_top_kind = s->top_kind;
	st->last_update_time = s->time_now;
	if (reset_wake)
		st->last_wake_time = s->time_now - 1.0;
	st->valid = 1u;
}

static void FillEntityBoundaryAction (const fluid_entity_state_t *st,
                                      const fluid_entity_sample_t *s,
                                      const float vel[3], float speed, float base_scale,
                                      fluid_entity_action_t *out_action)
{
	const int prev_feet_liq = IsLiquidMediumKind (st->prev_feet_kind);
	const int cur_feet_liq = IsLiquidMediumKind (s->feet_kind);

	if (!prev_feet_liq && cur_feet_liq)
	{
		out_action->kind = FLUID_ACTION_ENTRY;
		Copy3 (st->prev_feet, out_action->seg_start);
		Copy3 (s->feet, out_action->seg_end);
		Copy3 (vel, out_action->velocity);
		out_action->size_scale = base_scale;
		out_action->impact_energy = ClampF (speed / 240.0f, 0.40f, 2.50f);
		out_action->flags = 0u;
	}
	else if (prev_feet_liq && !cur_feet_liq)
	{
		out_action->kind = FLUID_ACTION_EXIT;
		Copy3 (st->prev_feet, out_action->seg_start);
		Copy3 (s->feet, out_action->seg_end);
		Copy3 (vel, out_action->velocity);
		out_action->size_scale = ClampF (base_scale * 0.65f, 0.22f, 2.20f);
		out_action->impact_energy = ClampF (speed / 280.0f, 0.35f, 1.80f);
		out_action->flags = QR_LIQUID_SPLASH_DISABLE_BUBBLES_BIT;
	}
}

static void TryFillEntityWakeAction (fluid_entity_state_t *st,
                                     const fluid_entity_sample_t *s,
                                     const float vel[3], float base_scale,
                                     fluid_entity_action_t *out_action)
{
	const int cur_feet_liq = IsLiquidMediumKind (s->feet_kind);
	const int cur_top_liq = IsLiquidMediumKind (s->top_kind);
	const int above_top_liq = IsLiquidMediumKind (s->top_above_kind);
	if (!cur_feet_liq || (cur_top_liq && above_top_liq))
		return;

	const float horiz_speed = hypotf (vel[0], vel[1]);
	const float min_wake_speed = cur_top_liq ? 45.0f : 35.0f;
	if (horiz_speed <= min_wake_speed)
		return;

	const double cadence = ClampD (0.30 - (double)horiz_speed * 0.00045, 0.14, 0.28);
	if ((s->time_now - st->last_wake_time) < cadence)
		return;

	st->last_wake_time = s->time_now;
	out_action->kind = FLUID_ACTION_WAKE;
	out_action->seg_start[0] = s->top[0];
	out_action->seg_start[1] = s->top[1];
	out_action->seg_start[2] = s->top[2] + (cur_top_liq ? 12.0f : 2.0f);
	Copy3 (s->feet, out_action->seg_end);
	Copy3 (vel, out_action->velocity);
	out_action->size_scale = ClampF (base_scale * 0.55f, 0.20f, 1.80f);
	out_action->impact_energy = ClampF (horiz_speed / 300.0f, 0.40f, 1.35f);
	out_action->flags = QR_LIQUID_SPLASH_DISABLE_STAIN_BIT |
	                    (cur_top_liq ? QR_LIQUID_SPLASH_DISABLE_MIST_BIT : 0u);
}

void R_FluidFX_EvaluateEntityCrossing (fluid_entity_state_t *st,
                                       const fluid_entity_sample_t *sample,
                                       fluid_entity_action_t *out_action)
{
	if (out_action != NULL)
		*out_action = (fluid_entity_action_t){0};
	if (st == NULL || sample == NULL || out_action == NULL)
		return;

	if (!st->valid || sample->time_now < st->last_update_time ||
	    (sample->time_now - st->last_update_time) > 0.25)
	{
		StoreEntitySampleState (st, sample, 1);
		return;
	}

	const double dt_d = sample->time_now - st->last_update_time;
	if (dt_d <= 1e-5)
		return;

	if (DistSq3 (sample->center, st->prev_center) > (256.0f * 256.0f))
	{
		StoreEntitySampleState (st, sample, 0);
		return;
	}

	const float dt = (float)dt_d;
	const float vel[3] = {
		(sample->center[0] - st->prev_center[0]) / dt,
		(sample->center[1] - st->prev_center[1]) / dt,
		(sample->center[2] - st->prev_center[2]) / dt,
	};
	const float speed = sqrtf (vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
	const float s_rad = ClampF (sample->radius_xy / 20.0f, 0.25f, 3.0f);
	const float s_h = ClampF (sample->height / 56.0f, 0.35f, 2.0f);
	const float base_scale = ClampF (s_rad * powf (s_h, 0.25f), 0.25f, 3.0f);

	FillEntityBoundaryAction (st, sample, vel, speed, base_scale, out_action);
	if (out_action->kind == FLUID_ACTION_NONE)
		TryFillEntityWakeAction (st, sample, vel, base_scale, out_action);

	StoreEntitySampleState (st, sample, 0);
}

void R_FluidFX_ResetBudget (fluid_splash_budget_t *budget, int reset_dedup)
{
	if (budget == NULL)
		return;
	budget->frame_count = 0u;
	if (reset_dedup)
	{
		budget->dedup_cursor = 0u;
		for (uint32_t i = 0u; i < R_FLUID_FX_DEDUP_SLOTS; i++)
			budget->dedup[i] = (fluid_splash_dedup_entry_t){0};
	}
}

int R_FluidFX_TryAcceptSplashBudget (fluid_splash_budget_t *budget, const float pos[3],
                                     int32_t kind, float energy, double time_now)
{
	if (budget == NULL || pos == NULL || !IsLiquidMediumKind (kind))
		return 0;

	if (budget->frame_count >= R_FLUID_FX_MAX_FRAME_SPLASHES)
		return 0;

	for (uint32_t i = 0u; i < R_FLUID_FX_DEDUP_SLOTS; i++)
	{
		const fluid_splash_dedup_entry_t *e = &budget->dedup[i];
		if (!e->valid || e->kind != kind)
			continue;
		if (fabs (time_now - e->time) < 0.05 &&
		    DistSq3 (pos, e->pos) < (16.0f * 16.0f) &&
		    energy <= e->energy * 1.4f)
		{
			return 0;
		}
	}

	fluid_splash_dedup_entry_t *dst = &budget->dedup[budget->dedup_cursor % R_FLUID_FX_DEDUP_SLOTS];
	budget->dedup_cursor++;
	Copy3 (pos, dst->pos);
	dst->time = time_now;
	dst->kind = kind;
	dst->energy = energy;
	dst->valid = 1u;
	budget->frame_count++;
	return 1;
}
