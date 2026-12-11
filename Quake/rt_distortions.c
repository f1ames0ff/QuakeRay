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

#include "rt_distortions.h"
#include "rt_effects_bridge.h"
#include "rt_weapon_fx.h"
#include "photocam.h"
#include "observer.h"

#include <math.h>
#include <string.h>

extern cvar_t rt_distortion;
extern cvar_t rt_sprite_effects;

#define MAX_ACTIVE_DISTORTIONS 32
#define MAX_ROCKET_WAKE        24
#define MAX_TRACKED_ROCKETS    16
#define MAX_HAZE_CANDIDATES    128
#define MAX_ELIGHT_FLAMES      128
#define HAZE_MAX_DIST_SQ       (1400.0f * 1400.0f)
#define HAZE_DEDUP_DIST_SQ     (18.0f * 18.0f)

enum
{
	RT_HAZE_FLAME_SMALL = 0,
	RT_HAZE_FLAME_LARGE = 1,
	RT_HAZE_GRENADE = 2,
	RT_HAZE_ROCKET = 3,
};

typedef struct
{
	double           start_time;
	double           duration;
	qboolean         active;
	QrDistortionType type;
	float            max_radius;
	float            strength;
	float            seed;
	vec3_t           origin;
} rt_distortion_event_t;

typedef struct
{
	vec3_t  origin;
	float   dist_sq;
	float   seed;
	uint8_t kind;
} rt_haze_candidate_t;

typedef struct
{
	qboolean active;
	vec3_t   origin;
	double   start_time;
	double   duration;
	float    seed;
} rt_rocket_wake_t;

typedef struct
{
	const entity_t *ent;
	double          last_seen;
	qboolean        active;
	vec3_t          last_entity_origin;
	vec3_t          last_wake_pos;
	vec3_t          last_fwd;
} rt_tracked_rocket_t;

static rt_distortion_event_t rt_distortion_events[MAX_ACTIVE_DISTORTIONS];
static rt_rocket_wake_t      rt_rocket_wakes[MAX_ROCKET_WAKE];
static uint32_t              rt_rocket_wake_cursor = 0u;
static rt_tracked_rocket_t   rt_tracked_rockets[MAX_TRACKED_ROCKETS];
static uint32_t              rt_distortion_next_seed = 1u;
static double                rt_distortion_clock = 0.0;
static double                rt_distortion_prev_realtime = 0.0;
static qboolean              rt_distortion_clock_init = false;

static double RT_Distortion_StepClock (void)
{
	const double rt = realtime;
	if (!rt_distortion_clock_init)
	{
		rt_distortion_prev_realtime = rt;
		rt_distortion_clock_init = true;
		return rt_distortion_clock;
	}

	const qboolean frozen = cl.paused || PhotoCam_Frozen () || Observer_Frozen ();
	double         dt = rt - rt_distortion_prev_realtime;
	rt_distortion_prev_realtime = rt;
	if (!frozen && dt > 0.0)
	{
		if (dt > 0.1)
		{
			dt = 0.1;
		}
		rt_distortion_clock += dt;
	}
	return rt_distortion_clock;
}

static void RT_Distortion_AddEvent (QrDistortionType type, const vec3_t pos, float max_radius, float duration, float strength)
{
	if (!pos || max_radius <= 0.0f || duration <= 0.0f || strength <= 0.0f)
	{
		return;
	}

	const double           now = rt_distortion_clock;
	rt_distortion_event_t *target = NULL;
	int                    oldest_idx = 0;
	double                 oldest_start = now;

	for (int i = 0; i < MAX_ACTIVE_DISTORTIONS; i++)
	{
		rt_distortion_event_t *ev = &rt_distortion_events[i];
		if (!ev->active || now >= ev->start_time + ev->duration)
		{
			target = ev;
			break;
		}
		if (ev->start_time < oldest_start)
		{
			oldest_start = ev->start_time;
			oldest_idx = i;
		}
	}

	if (target == NULL)
	{
		target = &rt_distortion_events[oldest_idx];
	}

	target->active = true;
	target->type = type;
	VectorCopy (pos, target->origin);
	target->start_time = now;
	target->duration = (double)duration;
	target->max_radius = max_radius;
	target->strength = strength;
	target->seed = (float)(rt_distortion_next_seed++ & 1023u) * 0.137f;
}

static void RT_TestShockwave_f (void)
{
	vec3_t pos;
	if (!r_vieworg_valid && cls.signon == SIGNONS && cl.entities != NULL && cl.viewentity >= 0 &&
	    cl.viewentity < cl.num_entities)
	{
		VectorCopy (cl.entities[cl.viewentity].origin, pos);
		pos[2] += 22.0f;
	}
	else if (r_vieworg_valid)
	{
		VectorMA (r_origin, 120.0f, vpn, pos);
	}
	else
	{
		return;
	}

	RT_Distortion_SpawnShockwave (pos, 210.0f, 0.54f, 1.85f);
}

static void RT_TestVortex_f (void)
{
	vec3_t pos;
	if (!r_vieworg_valid && cls.signon == SIGNONS && cl.entities != NULL && cl.viewentity >= 0 &&
	    cl.viewentity < cl.num_entities)
	{
		VectorCopy (cl.entities[cl.viewentity].origin, pos);
		pos[2] += 22.0f;
	}
	else if (r_vieworg_valid)
	{
		VectorMA (r_origin, 120.0f, vpn, pos);
	}
	else
	{
		return;
	}

	RT_Distortion_SpawnVortex (pos, 84.0f, 0.80f, 1.45f);
}

void RT_Distortion_Init (void)
{
	static qboolean is_registered = false;
	if (is_registered)
	{
		return;
	}
	is_registered = true;
	Cmd_AddCommand ("rt_test_shockwave", RT_TestShockwave_f);
	Cmd_AddCommand ("rt_test_vortex", RT_TestVortex_f);
}

void RT_Distortion_Clear (void)
{
	for (int i = 0; i < MAX_ACTIVE_DISTORTIONS; i++)
	{
		rt_distortion_events[i] = (rt_distortion_event_t){0};
	}
	for (int i = 0; i < MAX_ROCKET_WAKE; i++)
	{
		rt_rocket_wakes[i] = (rt_rocket_wake_t){0};
	}
	for (int i = 0; i < MAX_TRACKED_ROCKETS; i++)
	{
		rt_tracked_rockets[i] = (rt_tracked_rocket_t){0};
	}
	rt_rocket_wake_cursor = 0u;
	rt_distortion_clock = 0.0;
	rt_distortion_prev_realtime = realtime;
	rt_distortion_clock_init = false;
}

void RT_Distortion_SpawnShockwave (const vec3_t pos, float max_radius, float duration, float strength)
{
	RT_Distortion_AddEvent (QR_DISTORTION_TYPE_SHOCKWAVE, pos, max_radius, duration, strength);
}

void RT_Distortion_SpawnVortex (const vec3_t pos, float radius, float duration, float strength)
{
	RT_Distortion_AddEvent (QR_DISTORTION_TYPE_VORTEX, pos, radius, duration, strength);
}

static float RT_Distortion_SeedFromOrigin (const vec3_t pos)
{
	const float h = fabsf (pos[0] * 0.17f + pos[1] * 0.31f + pos[2] * 0.53f);
	return fmodf (h, 97.0f);
}

static qboolean RT_Distortion_IsFlameModelName (const char *name, uint8_t *out_large)
{
	if (!name || !name[0])
	{
		return false;
	}

	if (q_strcasestr (name, "flame") == NULL && q_strcasestr (name, "braz") == NULL &&
	    q_strcasestr (name, "trch") == NULL && q_strcasestr (name, "lavaball") == NULL &&
	    q_strcasestr (name, "balllava") == NULL && q_strcasestr (name, "newfire") == NULL)
	{
		return false;
	}

	if (out_large)
	{
		*out_large = (q_strcasestr (name, "large") != NULL || q_strcasestr (name, "braz") != NULL ||
		              q_strcasestr (name, "pyre") != NULL || q_strcasestr (name, "boss") != NULL)
		                 ? 1u
		                 : 0u;
	}
	return true;
}

static qboolean RT_Distortion_ClassifyEntityModel (const char *name, uint8_t *out_kind)
{
	if (!name || !name[0])
	{
		return false;
	}

	if (q_strcasestr (name, "missile") != NULL)
	{
		*out_kind = RT_HAZE_ROCKET;
		return true;
	}

	if (q_strcasestr (name, "grenade") != NULL)
	{
		*out_kind = RT_HAZE_GRENADE;
		return true;
	}

	uint8_t is_large = 0u;
	if (!RT_Distortion_IsFlameModelName (name, &is_large))
	{
		return false;
	}
	*out_kind = is_large ? RT_HAZE_FLAME_LARGE : RT_HAZE_FLAME_SMALL;
	return true;
}

static float RT_Distortion_SeedForEntity (const entity_t *ent, const vec3_t origin, uint8_t kind)
{
	if ((kind == RT_HAZE_GRENADE || kind == RT_HAZE_ROCKET) && ent != NULL && cl.entities != NULL &&
	    ent >= cl.entities && ent < cl.entities + cl.max_edicts)
	{
		return (float)((uint32_t)(ent - cl.entities) & 1023u) * 0.137f;
	}
	return RT_Distortion_SeedFromOrigin (origin);
}

static void RT_Distortion_SpawnRocketWake (const vec3_t pos, double start_time, double duration)
{
	if (!pos || duration <= 0.0)
	{
		return;
	}

	const uint32_t    idx = rt_rocket_wake_cursor++ % MAX_ROCKET_WAKE;
	rt_rocket_wake_t *wake = &rt_rocket_wakes[idx];
	wake->active = true;
	VectorCopy (pos, wake->origin);
	wake->start_time = start_time >= 0.0 ? start_time : 0.0;
	wake->duration = duration;
	wake->seed = (float)(rt_distortion_next_seed++ & 1023u) * 0.137f;
}

static void RT_Distortion_EmitRocketWakes (QrDistortionPrimitive *out, uint32_t *out_count, double now)
{
	for (int i = 0; i < MAX_ROCKET_WAKE && *out_count < QR_MAX_DISTORTION_PRIMITIVES; i++)
	{
		const rt_rocket_wake_t *wake = &rt_rocket_wakes[i];
		if (!wake->active || wake->duration <= 0.0 || now < wake->start_time ||
		    now >= wake->start_time + wake->duration)
		{
			continue;
		}

		const float age = (float)(now - wake->start_time);
		const float t = CLAMP (0.0f, age / (float)wake->duration, 1.0f);
		const float fade_in = CLAMP (0.0f, t / 0.08f, 1.0f);
		const float fade = fade_in * (1.0f - t) * (1.0f - t);
		if (fade <= 1e-4f)
		{
			continue;
		}

		QrDistortionPrimitive p = {0};
		p.type = QR_DISTORTION_TYPE_HEAT_HAZE;
		p.position.data[0] = wake->origin[0];
		p.position.data[1] = wake->origin[1];
		p.position.data[2] = wake->origin[2] - 6.0f + age * 24.0f;
		p.radius = 12.0f + 12.0f * t;
		p.height = 20.0f + 26.0f * t;
		p.strength = 0.68f;
		p.fade = fade;
		p.frequency = 3.8f;
		p.speed = 2.3f;
		p.dispersion = 0.22f;
		p.seed = wake->seed;
		out[(*out_count)++] = p;
	}
}

static rt_tracked_rocket_t *RT_Distortion_FindRocketSlot (const entity_t *ent, rt_tracked_rocket_t **out_fallback)
{
	rt_tracked_rocket_t *free_slot = NULL;
	rt_tracked_rocket_t *oldest_slot = &rt_tracked_rockets[0];

	for (int i = 0; i < MAX_TRACKED_ROCKETS; i++)
	{
		rt_tracked_rocket_t *slot = &rt_tracked_rockets[i];
		if (slot->active && slot->ent == ent)
		{
			return slot;
		}
		if (!slot->active && free_slot == NULL)
		{
			free_slot = slot;
		}
		if (slot->last_seen < oldest_slot->last_seen)
		{
			oldest_slot = slot;
		}
	}

	*out_fallback = (free_slot != NULL) ? free_slot : oldest_slot;
	return NULL;
}

static void RT_Distortion_ResolveRocketForward (const rt_tracked_rocket_t *track,
                                                const vec3_t               ent_origin,
                                                const vec3_t               ent_angles,
                                                vec3_t                     out_fwd)
{
	if (track != NULL)
	{
		vec3_t delta;
		VectorSubtract (ent_origin, track->last_entity_origin, delta);
		const float move_len = sqrtf (DotProduct (delta, delta));
		if (move_len > 2.0f && move_len < 320.0f)
		{
			VectorScale (delta, 1.0f / move_len, out_fwd);
			return;
		}
		if (DotProduct (track->last_fwd, track->last_fwd) > 0.25f)
		{
			VectorCopy (track->last_fwd, out_fwd);
			return;
		}
	}

	vec3_t angles_copy, right, up;
	VectorCopy (ent_angles, angles_copy);
	AngleVectors (angles_copy, out_fwd, right, up);
}

static void RT_Distortion_UpdateRocketWakeTrail (rt_tracked_rocket_t *track,
                                                 qboolean             new_track,
                                                 const vec3_t         nozzle,
                                                 const vec3_t         fwd,
                                                 double               now,
                                                 qboolean             frozen)
{
	vec3_t seg;
	VectorSubtract (nozzle, track->last_wake_pos, seg);
	const float wake_dist = sqrtf (DotProduct (seg, seg));

	if (new_track || wake_dist >= 320.0f)
	{
		if (!frozen)
		{
			vec3_t nozzle_copy, fwd_copy, p1, p2;
			VectorCopy (nozzle, nozzle_copy);
			VectorCopy (fwd, fwd_copy);
			VectorMA (nozzle_copy, -26.0f, fwd_copy, p1);
			VectorMA (nozzle_copy, -52.0f, fwd_copy, p2);
			RT_Distortion_SpawnRocketWake (p1, now - 0.03, 0.55);
			RT_Distortion_SpawnRocketWake (p2, now - 0.06, 0.55);
		}
		VectorCopy (nozzle, track->last_wake_pos);
		return;
	}

	if (!frozen && wake_dist >= 26.0f)
	{
		int step_count = (int)(wake_dist / 26.0f);
		if (step_count > 4)
		{
			step_count = 4;
		}
		for (int k = 1; k <= step_count; k++)
		{
			const float frac = (float)k / (float)step_count;
			vec3_t      puff_pos;
			VectorMA (track->last_wake_pos, frac, seg, puff_pos);
			RT_Distortion_SpawnRocketWake (puff_pos, now - (double)(1.0f - frac) * 0.04, 0.55);
		}
		VectorCopy (nozzle, track->last_wake_pos);
	}
}

static void RT_Distortion_TrackRocketNozzle (const entity_t *ent,
                                             double          now,
                                             qboolean        frozen,
                                             vec3_t          out_nozzle)
{
	rt_tracked_rocket_t *fallback = NULL;
	rt_tracked_rocket_t *track = RT_Distortion_FindRocketSlot (ent, &fallback);

	vec3_t ent_angles, ent_origin, fwd;
	VectorCopy (ent->angles, ent_angles);
	VectorCopy (ent->origin, ent_origin);
	RT_Distortion_ResolveRocketForward (track, ent_origin, ent_angles, fwd);
	VectorMA (ent_origin, -14.0f, fwd, out_nozzle);

	const qboolean new_track = (track == NULL);
	if (track == NULL)
	{
		track = fallback;
		*track = (rt_tracked_rocket_t){0};
		track->active = true;
		track->ent = ent;
	}

	RT_Distortion_UpdateRocketWakeTrail (track, new_track, out_nozzle, fwd, now, frozen);
	VectorCopy (ent->origin, track->last_entity_origin);
	VectorCopy (fwd, track->last_fwd);
	track->last_seen = now;
}

static void RT_Distortion_TryAppendHaze (rt_haze_candidate_t *list, int *count, const vec3_t origin, float seed, uint8_t kind)
{
	if (*count >= MAX_HAZE_CANDIDATES)
	{
		return;
	}

	vec3_t delta;
	VectorSubtract (origin, r_origin, delta);
	const float dist_sq = DotProduct (delta, delta);
	if (dist_sq > HAZE_MAX_DIST_SQ)
	{
		return;
	}

	for (int i = 0; i < *count; i++)
	{
		vec3_t sep;
		VectorSubtract (origin, list[i].origin, sep);
		if (DotProduct (sep, sep) <= HAZE_DEDUP_DIST_SQ)
		{
			if (kind == RT_HAZE_FLAME_LARGE && list[i].kind == RT_HAZE_FLAME_SMALL)
			{
				list[i].kind = RT_HAZE_FLAME_LARGE;
			}
			return;
		}
	}

	VectorCopy (origin, list[*count].origin);
	list[*count].dist_sq = dist_sq;
	list[*count].seed = seed;
	list[*count].kind = kind;
	(*count)++;
}

static void RT_Distortion_EmitTimedEvents (QrDistortionPrimitive *out, uint32_t *out_count, double now)
{
	for (int i = 0; i < MAX_ACTIVE_DISTORTIONS && *out_count < QR_MAX_DISTORTION_PRIMITIVES; i++)
	{
		const rt_distortion_event_t *ev = &rt_distortion_events[i];
		if (!ev->active || now < ev->start_time || now >= ev->start_time + ev->duration || ev->duration <= 0.0)
		{
			continue;
		}

		const float t = (float)((now - ev->start_time) / ev->duration);
		const float fade_in = CLAMP (0.0f, (t + 0.015f) / 0.05f, 1.0f);
		float       fade = 0.0f;

		QrDistortionPrimitive p = {0};
		p.type = ev->type;
		p.position.data[0] = ev->origin[0];
		p.position.data[1] = ev->origin[1];
		p.position.data[2] = ev->origin[2];
		p.strength = ev->strength;
		p.seed = ev->seed;

		if (ev->type == QR_DISTORTION_TYPE_SHOCKWAVE)
		{
			const float inv = 1.0f - t;
			const float ease = 1.0f - inv * inv * inv;
			const float radial_fade = powf (CLAMP (0.0f, 1.0f - ease, 1.0f), 1.25f);
			fade = fade_in * radial_fade;
			if (fade <= 1e-4f)
			{
				continue;
			}
			p.radius = 10.0f + (ev->max_radius - 10.0f) * ease;
			p.height = 32.0f + 20.0f * ease;
			p.frequency = 1.6f;
			p.speed = 2.4f;
			p.dispersion = 0.85f;
			p.rimHighlight = 0.35f;
		}
		else
		{
			const float fade_out = CLAMP (0.0f, (1.0f - t) / 0.45f, 1.0f);
			fade = fade_in * fade_out;
			if (fade <= 1e-4f)
			{
				continue;
			}
			p.radius = ev->max_radius * (0.75f + 0.35f * sinf (t * 3.14159265f));
			p.height = ev->max_radius * 1.4f;
			p.frequency = 4.0f;
			p.speed = 2.5f;
			p.dispersion = 0.6f;
			p.rimHighlight = 0.25f;
		}
		p.fade = fade;

		out[(*out_count)++] = p;
	}
}

static QrDistortionPrimitive RT_Distortion_MakeHazePrimitive (const rt_haze_candidate_t *c)
{
	QrDistortionPrimitive p = {0};
	p.type = QR_DISTORTION_TYPE_HEAT_HAZE;
	p.position.data[0] = c->origin[0];
	p.position.data[1] = c->origin[1];
	p.position.data[2] = c->origin[2];
	p.fade = 1.0f;
	p.seed = c->seed;

	if (c->kind == RT_HAZE_FLAME_LARGE)
	{
		p.position.data[2] = c->origin[2] - 16.0f;
		p.radius = 30.0f;
		p.height = 80.0f;
		p.strength = 0.88f;
		p.frequency = 2.45f;
		p.speed = 1.35f;
		p.dispersion = 0.16f;
	}
	else if (c->kind == RT_HAZE_GRENADE)
	{
		p.position.data[2] = c->origin[2] - 4.5f;
		p.radius = 12.0f;
		p.height = 13.0f;
		p.strength = 0.60f;
		p.frequency = 4.4f;
		p.speed = 2.2f;
		p.dispersion = 0.18f;
	}
	else if (c->kind == RT_HAZE_ROCKET)
	{
		p.position.data[2] = c->origin[2] - 5.0f;
		p.radius = 13.0f;
		p.height = 18.0f;
		p.strength = 0.68f;
		p.frequency = 4.2f;
		p.speed = 2.6f;
		p.dispersion = 0.22f;
	}
	else
	{
		p.position.data[2] = c->origin[2] - 12.0f;
		p.radius = 19.0f;
		p.height = 54.0f;
		p.strength = 0.74f;
		p.frequency = 2.80f;
		p.speed = 1.40f;
		p.dispersion = 0.14f;
	}

	return p;
}

static void RT_Distortion_PruneStaleRockets (double now)
{
	for (int i = 0; i < MAX_TRACKED_ROCKETS; i++)
	{
		if (rt_tracked_rockets[i].active && now - rt_tracked_rockets[i].last_seen > 0.25)
		{
			rt_tracked_rockets[i].active = false;
		}
	}
}

static void RT_Distortion_CollectHazeCandidates (rt_haze_candidate_t *candidates,
                                                 int                 *cand_count,
                                                 double               now,
                                                 qboolean             frozen)
{
	vec3_t    elight_origins[MAX_ELIGHT_FLAMES];
	uint8_t   elight_large[MAX_ELIGHT_FLAMES];
	const int elight_flames = RT_GetFlameElightOrigins (elight_origins, elight_large, MAX_ELIGHT_FLAMES);
	for (int i = 0; i < elight_flames; i++)
	{
		const uint8_t kind = elight_large[i] ? RT_HAZE_FLAME_LARGE : RT_HAZE_FLAME_SMALL;
		const float   seed = RT_Distortion_SeedFromOrigin (elight_origins[i]);
		RT_Distortion_TryAppendHaze (candidates, cand_count, elight_origins[i], seed, kind);
	}

	for (int i = 0; i < cl_numvisedicts; i++)
	{
		const entity_t *ent = cl_visedicts[i];
		uint8_t         kind = RT_HAZE_FLAME_SMALL;
		if (!ent || !ent->model || !RT_Distortion_ClassifyEntityModel (ent->model->name, &kind))
		{
			continue;
		}
		if (kind == RT_HAZE_ROCKET)
		{
			vec3_t nozzle;
			RT_Distortion_TrackRocketNozzle (ent, now, frozen, nozzle);
			const float seed = RT_Distortion_SeedForEntity (ent, nozzle, kind);
			RT_Distortion_TryAppendHaze (candidates, cand_count, nozzle, seed, kind);
		}
		else
		{
			const float seed = RT_Distortion_SeedForEntity (ent, ent->origin, kind);
			RT_Distortion_TryAppendHaze (candidates, cand_count, ent->origin, seed, kind);
		}
	}
}

static void RT_Distortion_SortHazeCandidates (rt_haze_candidate_t *candidates, int cand_count)
{
	for (int i = 1; i < cand_count; i++)
	{
		const rt_haze_candidate_t key = candidates[i];
		int                       j = i - 1;
		while (j >= 0 && candidates[j].dist_sq > key.dist_sq)
		{
			candidates[j + 1] = candidates[j];
			j--;
		}
		candidates[j + 1] = key;
	}
}

static void RT_Distortion_EmitWeaponHeatHaze (QrDistortionPrimitive *out, uint32_t *out_count)
{
	if (!out || !out_count || *out_count >= QR_MAX_DISTORTION_PRIMITIVES)
	{
		return;
	}

	vec3_t origin;
	float  radius = 0.0f;
	float  height = 0.0f;
	float  strength = 0.0f;
	if (!RT_WeaponFX_GetHeatHaze (origin, &radius, &height, &strength))
	{
		return;
	}

	QrDistortionPrimitive p = {0};
	p.type = QR_DISTORTION_TYPE_HEAT_HAZE;
	p.position.data[0] = origin[0];
	p.position.data[1] = origin[1];
	p.position.data[2] = origin[2];
	p.radius = radius;
	p.height = height;
	p.strength = strength;
	p.frequency = 14.0f;
	p.speed = 0.32f;
	p.dispersion = 0.06f;
	p.fade = 1.0f;
	p.seed = 17.3f;

	out[(*out_count)++] = p;
}

void RT_Distortion_UploadFrame (void)
{
	if (vulkan_globals.instance == NULL)
	{
		return;
	}

	const double   now = RT_Distortion_StepClock ();
	const qboolean frozen = cl.paused || PhotoCam_Frozen () || Observer_Frozen ();

	RT_Distortion_PruneStaleRockets (now);

	if (!CVAR_TO_BOOL (rt_distortion))
	{
		QrResult r = qrUploadDistortions (vulkan_globals.instance, 0u, NULL);
		QR_CHECK (r);
		return;
	}

	QrDistortionPrimitive primitives[QR_MAX_DISTORTION_PRIMITIVES];
	uint32_t              count = 0u;

	RT_Distortion_EmitTimedEvents (primitives, &count, now);
	RT_Distortion_EmitRocketWakes (primitives, &count, now);
	RT_Distortion_EmitWeaponHeatHaze (primitives, &count);

	rt_haze_candidate_t candidates[MAX_HAZE_CANDIDATES];
	int                 cand_count = 0;

	RT_Distortion_CollectHazeCandidates (candidates, &cand_count, now, frozen);
	RT_Distortion_SortHazeCandidates (candidates, cand_count);

	for (int i = 0; i < cand_count && count < QR_MAX_DISTORTION_PRIMITIVES; i++)
	{
		primitives[count++] = RT_Distortion_MakeHazePrimitive (&candidates[i]);
	}

	if (count < QR_MAX_DISTORTION_PRIMITIVES)
	{
		count += RTFX_CollectDistortions (primitives + count,
		                                  QR_MAX_DISTORTION_PRIMITIVES - count, 1000u,
		                                  CVAR_TO_BOOL (rt_sprite_effects) ? 1 : 0);
	}

	QrResult r = qrUploadDistortions (vulkan_globals.instance, count, count > 0u ? primitives : NULL);
	QR_CHECK (r);
}
