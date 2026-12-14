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

#include "quakedef.h"
#include "gl_heap.h"
#include "rt_lights.h"
#include "rt_effects.h"
#include "rt_effects_bridge.h"
#include "r_gpu_part.h"
#include "photocam.h"
#include "observer.h"

static char     rt_effects_map[MAX_QPATH];
static double   rt_effects_last_time = -1.0;
static qboolean rt_effects_was_enabled = true;

cvar_t rt_sprite_effects = {"rt_sprite_effects", "1", CVAR_ARCHIVE};

#define RT_FX_MAX_OBSERVATIONS 1024
#define RT_FX_NORMAL_CACHE     256

static rtfx_observation_t rt_fx_obs[RT_FX_MAX_OBSERVATIONS];

// Static sprites do not move: the wall behind one is probed once and remembered.
typedef struct
{
	uint64_t id;
	vec3_t   origin;
	vec3_t   normal;
	qboolean valid;
} rt_fx_normal_t;

static rt_fx_normal_t rt_fx_normals[RT_FX_NORMAL_CACHE];

static int RT_Effects_PointInSolid (const float pos[3])
{
	if (cl.worldmodel == NULL || cl.worldmodel->nodes == NULL)
		return 0;

	return Mod_PointInLeaf ((float *)pos, cl.worldmodel)->contents == CONTENTS_SOLID;
}

static uint32_t RT_Effects_ClusterAt (const float pos[3])
{
	return (uint32_t)RT_ParticleClusterAt (pos);
}

static qboolean RT_Effects_IsDynamic (const entity_t *e)
{
	if (cl.entities != NULL && e >= cl.entities && e < cl.entities + cl.max_edicts)
		return true;

	return e >= cl_temp_entities && e < cl_temp_entities + MAX_TEMP_ENTITIES;
}

static qboolean RT_Effects_Frozen (void)
{
	return cl.paused || PhotoCam_Frozen () || Observer_Frozen ();
}

static qboolean RT_Effects_StaticWallNormal (uint64_t id, const vec3_t origin, vec3_t out)
{
	rt_fx_normal_t *slot = &rt_fx_normals[id % RT_FX_NORMAL_CACHE];

	if (!slot->valid || slot->id != id || !(slot->origin[0] == origin[0] && slot->origin[1] == origin[1] && slot->origin[2] == origin[2]))
	{
		slot->id = id;
		VectorCopy (origin, slot->origin);
		slot->valid = R_GpuParticles_ProbeWallNormal (origin, slot->normal) != 0;
		if (!slot->valid)
		{
			slot->normal[0] = slot->normal[1] = slot->normal[2] = 0.0f;
			slot->valid = true;
		}
	}

	VectorCopy (slot->normal, out);
	return DotProduct (out, out) > 0.0001f;
}

static void RT_Effects_ClearNormals (void)
{
	const rt_fx_normal_t empty = {0};

	for (int i = 0; i < RT_FX_NORMAL_CACHE; i++)
		rt_fx_normals[i] = empty;
}

static void RT_Effects_Reload_f (void)
{
	RT_CustomLights_ChangeMap (rt_effects_map);
	RTFX_Reset ();
	RTFX_RefreshClusters ();
	RT_Effects_ClearNormals ();
	Con_Printf ("qray.lights.yaml effects reloaded\n");
}

static void RT_Effects_List_f (void)
{
	int seen = 0;

	for (int i = 0; i < cl_numvisedicts; i++)
	{
		const entity_t *e = cl_visedicts[i];

		if (e == NULL || e->model == NULL || e->model->type != mod_sprite)
			continue;

		const uint64_t id = RT_GetSpriteModelUniqueId (RT_GetEntityUniqueId (e));
		Con_Printf ("%-32s %s  (%.0f %.0f %.0f)\n", e->model->name,
		            RTFX_ShouldHide (e->model->name, id, e->origin, NULL) ? "replaced" : "plain   ",
		            e->origin[0], e->origin[1], e->origin[2]);
		seen++;
	}
	Con_Printf ("%d sprite(s) in view, %d effect puff(s) live\n", seen, (int)RTFX_LivePuffs ());
}

void RT_Effects_Init (void)
{
	static qboolean initialized = false;

	if (initialized)
		return;
	initialized = true;

	Cvar_RegisterVariable (&rt_sprite_effects);
	Cmd_AddCommand ("rt_effects_reload", RT_Effects_Reload_f);
	Cmd_AddCommand ("rt_effects_list", RT_Effects_List_f);
	RTFX_Init (RT_Effects_PointInSolid, RT_Effects_ClusterAt);
}

void RT_Effects_Shutdown (void)
{
	RTFX_Shutdown ();
}

void RT_Effects_NewMap (const char *mapname)
{
	q_strlcpy (rt_effects_map, mapname ? mapname : "", sizeof (rt_effects_map));
	RT_Effects_ClearNormals ();
	rt_effects_last_time = -1.0;
	// Do NOT wipe loaded level effects here: RT_CustomLights_ChangeMap already parsed
	// `<level>: effects:` from qray.lights.yaml earlier in R_NewMap. Only reset live
	// simulation and bind BSP clusters now that cl.worldmodel is initialized.
	RTFX_Reset ();
	RTFX_RefreshClusters ();
}

qboolean RT_Effects_ShouldHideSprite (const entity_t *e, int entuniqueid, qboolean *keep_light)
{
	int keep = 0;
	int hide;

	if (keep_light != NULL)
		*keep_light = false;

	if (!CVAR_TO_BOOL (rt_sprite_effects) || e == NULL || e->model == NULL)
		return false;

	const uint64_t id = (entuniqueid >= 0) ? RT_GetSpriteModelUniqueId (entuniqueid)
	                                       : RT_GetSpriteModelUniqueId (RT_GetEntityUniqueId (e));
	hide = RTFX_ShouldHide (e->model->name, id, e->origin, &keep);
	if (keep_light != NULL)
		*keep_light = keep != 0;

	return hide != 0;
}

qboolean RT_Effects_ObserveClassicParticle (const vec3_t org)
{
	if (!CVAR_TO_BOOL (rt_sprite_effects) || org == NULL)
		return false;

	return RTFX_ObserveClassicParticle (cl.time, org) != 0;
}

static void RT_Effects_FillObservation (const entity_t *e, rtfx_observation_t *o)
{
	const msprite_t       *psprite = (const msprite_t *)e->model->extradata;
	const qboolean         dynamic = RT_Effects_IsDynamic (e);
	const uint64_t         id = RT_GetSpriteModelUniqueId (RT_GetEntityUniqueId (e));
	const double           server_dt = cl.mtime[0] - cl.mtime[1];

	const rtfx_observation_t empty = {0};
	*o = empty;
	o->asset = e->model->name;
	o->instance_id = id;
	o->alpha = ENTALPHA_DECODE (e->alpha);
	o->frame = (uint32_t)q_max (0, e->frame);
	o->cluster = (uint32_t)RT_ParticleClusterAt (e->origin);
	o->is_static = !dynamic;

	if (dynamic && e >= cl.entities && e < cl.entities + cl.max_edicts && server_dt > 0.001 && e->msgtime == cl.mtime[0])
	{
		VectorCopy (e->msg_origins[0], o->origin);
		VectorCopy (e->msg_origins[1], o->prev_origin);
		o->prev_dt = (float)server_dt;
	}
	else
	{
		VectorCopy (e->origin, o->origin);
		VectorCopy (e->origin, o->prev_origin);
	}

	if (psprite != NULL)
		o->radius = 0.5f * q_max (psprite->maxwidth, psprite->maxheight);

	if (psprite != NULL && psprite->type == SPR_ORIENTED)
	{
		vec3_t angles, right, up;
		VectorCopy (e->angles, angles);
		AngleVectors (angles, o->forward, right, up);
	}

	if (!dynamic)
	{
		vec3_t normal;
		if (RT_Effects_StaticWallNormal (id, e->origin, normal))
			VectorCopy (normal, o->wall_normal);
	}
}

static float RT_Effects_ComputeDt (void)
{
	double dt = 0.0;

	if (rt_effects_last_time >= 0.0)
		dt = cl.time - rt_effects_last_time;
	rt_effects_last_time = cl.time;
	if (dt < 0.0 || dt > 0.25)
		dt = 0.0;
	return (float)dt;
}

static size_t RT_Effects_CollectObservations (void)
{
	size_t count = 0;

	if (!r_drawentities.value)
		return 0;

	for (int i = 0; i < cl_numvisedicts && count < RT_FX_MAX_OBSERVATIONS; i++)
	{
		const entity_t *e = cl_visedicts[i];

		if (e == NULL || e->model == NULL || e->model->type != mod_sprite || ENTALPHA_DECODE (e->alpha) <= 0.0f)
			continue;

		const uint64_t id = RT_GetSpriteModelUniqueId (RT_GetEntityUniqueId (e));
		if (!RTFX_NeedsObservation (e->model->name, id, e->origin))
			continue;

		RT_Effects_FillObservation (e, &rt_fx_obs[count++]);
	}

	return count;
}

void RT_Effects_UploadFrame (void)
{
	const qboolean enabled = CVAR_TO_BOOL (rt_sprite_effects) && vulkan_globals.instance != NULL;
	const qboolean frozen = RT_Effects_Frozen ();

	if (!enabled)
	{
		if (rt_effects_was_enabled)
		{
			RTFX_Reset ();
			if (vulkan_globals.instance != NULL)
				RTFX_ClearGpu (vulkan_globals.instance);
		}
		rt_effects_was_enabled = false;
		return;
	}
	rt_effects_was_enabled = true;

	if (!RTFX_HasActiveEffects ())
	{
		RTFX_ClearGpu (vulkan_globals.instance);
		rt_effects_last_time = cl.time;
		return;
	}

	const float  dt = RT_Effects_ComputeDt ();
	const size_t count = RT_Effects_CollectObservations ();

	RTFX_Frame (vulkan_globals.instance, cl.time, dt, frozen, r_origin, rt_fx_obs, count);
}
