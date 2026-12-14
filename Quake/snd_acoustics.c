/*
 * snd_acoustics.c -- Client BSP geometry adapter for OpenAL EFX acoustics
 *
 * Copyright (C) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 *
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "quakedef.h"
#include "snd_acoustics.h"

#define SNDAC_PROBE_LEN_UNITS    1536.0f
#define SNDAC_UNITS_TO_METERS    (1.0f / 32.0f)
#define SNDAC_PROBE_INTERVAL_SEC (1.0f / 12.0f)
#define SNDAC_RAY_BUDGET_FRAME   16
#define SNDAC_OCC_TAU_SEC        0.08f

typedef struct
{
	const sfx_t *last_sfx;
	vec3_t       last_src_origin;
	vec3_t       last_listener_origin;
	float        target_occlusion;
	float        smooth_occlusion;
	int          across_water;
	unsigned int last_trace_frame;
	qboolean     initialized;
} sndac_channel_t;

static const qmodel_t  *sndac_worldmodel;
static char             sndac_mapname[MAX_QPATH];
static qboolean         sndac_room_valid;
static QrAudioRoomProbe sndac_cached_room;
static vec3_t           sndac_last_probe_pos;
static float            sndac_probe_timer;
static int              sndac_rays_budget;
static unsigned int     sndac_frame_counter;
static sndac_channel_t  sndac_channels[MAX_CHANNELS];

static qboolean SNDAC_WorldReady (void)
{
	if (cls.state != ca_connected || cls.signon != SIGNONS)
		return false;
	if (!cl.worldmodel || cl.worldmodel->needload)
		return false;
	if (!cl.worldmodel->hulls[0].clipnodes || !cl.worldmodel->hulls[0].planes)
		return false;
	return true;
}

static int SNDAC_IsLiquidContents (int contents)
{
	return (contents == CONTENTS_WATER || contents == CONTENTS_SLIME || contents == CONTENTS_LAVA ||
	        (contents <= CONTENTS_CURRENT_0 && contents >= CONTENTS_CURRENT_DOWN)) ? 1 : 0;
}

static int SNDAC_PointUnderwater (const vec3_t pos)
{
	vec3_t   p;
	mleaf_t *leaf;

	VectorCopy (pos, p);
	leaf = Mod_PointInLeaf (p, cl.worldmodel);
	if (!leaf)
		return 0;
	return SNDAC_IsLiquidContents (leaf->contents);
}

static void SNDAC_SyncWorldState (void)
{
	if (!SNDAC_WorldReady ())
	{
		if (sndac_worldmodel || sndac_room_valid)
			SNDAC_Reset ();
		return;
	}

	if (cl.worldmodel != sndac_worldmodel || strcmp (cl.worldmodel->name, sndac_mapname) != 0)
	{
		SNDAC_Reset ();
		sndac_worldmodel = cl.worldmodel;
		q_strlcpy (sndac_mapname, cl.worldmodel->name, sizeof (sndac_mapname));
	}
}

void SNDAC_Reset (void)
{
	QrAudioRoomProbe zero_room = {0};
	sndac_channel_t  zero_ch = {0};
	int              i;

	sndac_worldmodel = NULL;
	sndac_mapname[0] = '\0';
	sndac_room_valid = false;
	sndac_cached_room = zero_room;
	VectorCopy (vec3_origin, sndac_last_probe_pos);
	sndac_probe_timer = 0.0f;
	sndac_rays_budget = SNDAC_RAY_BUDGET_FRAME;
	sndac_frame_counter = 0;
	for (i = 0; i < MAX_CHANNELS; i++)
		sndac_channels[i] = zero_ch;
}

static void SNDAC_TraceRoomProbe (QrAudioRoomProbe *out_room)
{
	hull_t      *hull = &cl.worldmodel->hulls[0];
	unsigned int mask = CONTENTMASK_FROMQ1 (CONTENTS_SOLID) | CONTENTMASK_FROMQ1 (CONTENTS_SKY);
	float        ray_dist_m[QR_AUDIO_PROBE_RAYS];
	int          ray_is_sky[QR_AUDIO_PROBE_RAYS];
	int          i;

	for (i = 0; i < QR_AUDIO_PROBE_RAYS; i++)
	{
		float    dir[3];
		vec3_t   endpos;
		trace_t  trace;
		qboolean open;

		qrAudioGetProbeRayDir (i, dir);
		endpos[0] = listener_origin[0] + SNDAC_PROBE_LEN_UNITS * dir[0];
		endpos[1] = listener_origin[1] + SNDAC_PROBE_LEN_UNITS * dir[1];
		endpos[2] = listener_origin[2] + SNDAC_PROBE_LEN_UNITS * dir[2];
		open = Q1BSP_TraceHull (hull, listener_origin, endpos, &trace, mask);
		if (trace.startsolid || trace.allsolid)
		{
			ray_is_sky[i] = 0;
			ray_dist_m[i] = 0.5f;
		}
		else if (!open && trace.contents == CONTENTS_SKY)
		{
			ray_is_sky[i] = 1;
			ray_dist_m[i] = 24.0f;
		}
		else if (open)
		{
			ray_is_sky[i] = (qrAudioGetProbeSkyWeight (i) > 0.0f) ? 1 : 0;
			ray_dist_m[i] = 24.0f;
		}
		else
		{
			float dist_u = trace.fraction * SNDAC_PROBE_LEN_UNITS;
			ray_is_sky[i] = 0;
			ray_dist_m[i] = CLAMP (0.5f, dist_u * SNDAC_UNITS_TO_METERS, 24.0f);
		}
	}

	qrAudioCombineRoomHits (ray_dist_m, ray_is_sky, QR_AUDIO_PROBE_RAYS, out_room);
}

void SNDAC_UpdateRoom (QrAudioRoomProbe *out_probe, float dt)
{
	QrAudioRoomProbe zero_room = {0};
	vec3_t           delta;
	float            moved_sq;

	if (!out_probe)
		return;

	*out_probe = zero_room;
	sndac_rays_budget = SNDAC_RAY_BUDGET_FRAME;
	sndac_frame_counter++;

	SNDAC_SyncWorldState ();
	if (!SNDAC_WorldReady ())
		return;

	if (dt > 0.0f && isfinite (dt))
		sndac_probe_timer += dt;

	VectorSubtract (listener_origin, sndac_last_probe_pos, delta);
	moved_sq = DotProduct (delta, delta);

	if (!sndac_room_valid || moved_sq > (16.0f * 16.0f) || sndac_probe_timer >= SNDAC_PROBE_INTERVAL_SEC)
	{
		SNDAC_TraceRoomProbe (&sndac_cached_room);
		sndac_room_valid = true;
		VectorCopy (listener_origin, sndac_last_probe_pos);
		sndac_probe_timer = 0.0f;
	}

	sndac_cached_room.underwater = SNDAC_PointUnderwater (listener_origin);
	*out_probe = sndac_cached_room;
}

void SNDAC_ReleaseChannel (int channel_index)
{
	sndac_channel_t zero_ch = {0};

	if (channel_index < 0 || channel_index >= MAX_CHANNELS)
		return;
	sndac_channels[channel_index] = zero_ch;
}

static qboolean SNDAC_ShouldRetraceSource (const sndac_channel_t *entry, const channel_t *ch,
                                           qboolean force_eval, qboolean need_snap)
{
	vec3_t delta_src;
	vec3_t delta_lst;

	if (force_eval || need_snap)
		return true;
	if (sndac_rays_budget <= 0)
		return false;

	VectorSubtract (ch->origin, entry->last_src_origin, delta_src);
	VectorSubtract (listener_origin, entry->last_listener_origin, delta_lst);
	if (sndac_frame_counter - entry->last_trace_frame >= 4u)
		return true;
	if (DotProduct (delta_src, delta_src) > (4.0f * 4.0f))
		return true;
	return DotProduct (delta_lst, delta_lst) > (4.0f * 4.0f);
}

static float SNDAC_ComputeWallOcclusion (hull_t *hull, vec3_t src_pos, unsigned int mask,
                                         const trace_t *fwd, float total_dist)
{
	trace_t  rev;
	qboolean rev_open;
	float    blocked_u;

	if (fwd->startsolid || total_dist < 1.0f)
		return 1.0f;

	rev_open = Q1BSP_TraceHull (hull, src_pos, listener_origin, &rev, mask);
	if (rev.startsolid || rev.allsolid || rev_open)
	{
		blocked_u = 128.0f;
	}
	else
	{
		float empty_frac = fwd->fraction + rev.fraction;
		blocked_u = total_dist * CLAMP (0.0f, 1.0f - empty_frac, 1.0f);
	}
	return CLAMP (0.35f, 0.35f + 0.65f * (blocked_u / 128.0f), 1.0f);
}

static void SNDAC_TraceSourceOcclusion (const channel_t *ch, sndac_channel_t *entry)
{
	hull_t      *hull = &cl.worldmodel->hulls[0];
	unsigned int mask = CONTENTMASK_FROMQ1 (CONTENTS_SOLID) | CONTENTMASK_FROMQ1 (CONTENTS_CLIP);
	vec3_t       src_pos;
	vec3_t       delta_src;
	trace_t      trace;
	qboolean     open;
	int          listener_water;

	if (sndac_rays_budget > 0)
		sndac_rays_budget--;
	entry->last_trace_frame = sndac_frame_counter;

	VectorCopy (ch->origin, src_pos);
	open = Q1BSP_TraceHull (hull, listener_origin, src_pos, &trace, mask);
	VectorSubtract (src_pos, listener_origin, delta_src);

	if (open && !trace.startsolid && !trace.allsolid)
		entry->target_occlusion = 0.0f;
	else
		entry->target_occlusion = SNDAC_ComputeWallOcclusion (hull, src_pos, mask, &trace, VectorLength (delta_src));

	listener_water = sndac_room_valid ? sndac_cached_room.underwater : SNDAC_PointUnderwater (listener_origin);
	entry->across_water = (SNDAC_PointUnderwater (src_pos) != listener_water) ? 1 : 0;
	entry->last_sfx = ch->sfx;
	VectorCopy (src_pos, entry->last_src_origin);
	VectorCopy (listener_origin, entry->last_listener_origin);
}

static qboolean SNDAC_FillSourceMeta (int channel_index, const channel_t *ch, QrAudioSourceAcoustic *out_ac)
{
	sndac_sound_class_t sound_class;

	out_ac->is_ambient = (channel_index >= 0 && channel_index < NUM_AMBIENTS) ? 1 : 0;
	out_ac->is_ui = ch->is_ui ? 1 : 0;
	out_ac->is_first_person = (!out_ac->is_ambient && !out_ac->is_ui && ch->entnum == cl.viewentity) ? 1 : 0;
	if (out_ac->is_ambient || out_ac->is_ui || out_ac->is_first_person)
		return false;

	sound_class = SNDAC_ClassifySound (ch->sfx ? ch->sfx->name : NULL);
	out_ac->reverb_weight = SNDAC_ReverbWeight (sound_class);
	out_ac->is_explosive = (sound_class == SNDAC_CLASS_EXPLOSION) ? 1 : 0;
	return true;
}

static void SNDAC_UpdateSmoothOcclusion (sndac_channel_t *entry, float dt, qboolean need_snap)
{
	if (need_snap)
	{
		entry->smooth_occlusion = entry->target_occlusion;
		entry->initialized = true;
		return;
	}
	if (dt > 0.0f && isfinite (dt))
	{
		float alpha = 1.0f - expf (-CLAMP (dt, 0.0f, 0.1f) / SNDAC_OCC_TAU_SEC);
		entry->smooth_occlusion += (entry->target_occlusion - entry->smooth_occlusion) * alpha;
	}
}

void SNDAC_EvalSource (int channel_index, const channel_t *ch, float dt, qboolean force_eval, QrAudioSourceAcoustic *out_ac)
{
	QrAudioSourceAcoustic zero_ac = {0};
	sndac_channel_t      *entry;
	qboolean              need_snap;

	if (!out_ac)
		return;

	*out_ac = zero_ac;
	if (!ch || !SNDAC_FillSourceMeta (channel_index, ch, out_ac))
		return;
	if (!SNDAC_WorldReady () || channel_index < 0 || channel_index >= MAX_CHANNELS)
		return;

	entry = &sndac_channels[channel_index];
	need_snap = (!entry->initialized || entry->last_sfx != ch->sfx) ? true : false;
	if (SNDAC_ShouldRetraceSource (entry, ch, force_eval, need_snap))
		SNDAC_TraceSourceOcclusion (ch, entry);

	SNDAC_UpdateSmoothOcclusion (entry, dt, need_snap);
	out_ac->occlusion = CLAMP (0.0f, entry->smooth_occlusion, 1.0f);
	out_ac->across_water = entry->across_water;
}
