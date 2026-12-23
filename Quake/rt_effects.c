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
#include "rt_pkz.h"
#include "r_gpu_part.h"
#include "photocam.h"
#include "observer.h"

static char     rt_effects_map[MAX_QPATH];
static double   rt_effects_last_time = -1.0;
static qboolean rt_effects_was_enabled = true;

cvar_t rt_sprite_effects = {"rt_sprite_effects", "1", CVAR_ARCHIVE};
cvar_t rt_entity_effects = {"rt_entity_effects", "1", CVAR_ARCHIVE};

#define RT_FX_MAX_OBSERVATIONS 1024
#define RT_FX_NORMAL_CACHE     256
#define RT_FX_MAX_WATCH_PATHS  32

static rtfx_observation_t        rt_fx_obs[RT_FX_MAX_OBSERVATIONS];
static rtfx_entity_observation_t rt_fx_entity_obs[RT_FX_MAX_OBSERVATIONS];
static const entity_t           *rt_fx_entity_seen[RT_FX_MAX_OBSERVATIONS];

// Static sprites do not move: the wall behind one is probed once and remembered.
typedef struct
{
	uint64_t id;
	vec3_t   origin;
	vec3_t   normal;
	qboolean valid;
} rt_fx_normal_t;

static rt_fx_normal_t rt_fx_normals[RT_FX_NORMAL_CACHE];

typedef struct
{
	char   classname[64];
	char   model[64];
	vec3_t origin;
} rt_fx_bsp_entity_t;

typedef struct
{
	const entity_t *ent;
	char            classname[64];
} rt_fx_static_cls_t;

static rt_fx_bsp_entity_t *rt_fx_bsp_entities = NULL;
static int                 rt_fx_bsp_entity_count = 0;
static int                 rt_fx_bsp_entity_cap = 0;

static rt_fx_static_cls_t *rt_fx_static_cls = NULL;
static int                 rt_fx_static_cls_count = 0;
static int                 rt_fx_static_cls_cap = 0;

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

static const char *RT_Effects_Basename (const char *path)
{
	const char *slash;
	const char *bslash;

	if (path == NULL)
		return "";
	slash = strrchr (path, '/');
	bslash = strrchr (path, '\\');
	if (bslash != NULL && (slash == NULL || bslash > slash))
		slash = bslash;
	return slash != NULL ? slash + 1 : path;
}

static int RT_Effects_ModelMatchTier (const rt_fx_bsp_entity_t *be, const char *model_name)
{
	const char *want_base;

	if (model_name == NULL || model_name[0] == '\0')
		return 1;

	want_base = RT_Effects_Basename (model_name);
	if (be->model[0] != '\0')
	{
		if (q_strcasecmp (be->model, model_name) == 0 ||
		    q_strcasecmp (RT_Effects_Basename (be->model), want_base) == 0)
			return 3;
	}

	if (q_strcasecmp (want_base, "flame.mdl") == 0 &&
	    q_strcasecmp (be->classname, "light_torch_small_walltorch") == 0)
		return 2;
	if (q_strcasecmp (want_base, "flame2.mdl") == 0 &&
	    (q_strcasecmp (be->classname, "light_flame_large_yellow") == 0 ||
	     q_strcasecmp (be->classname, "light_flame_small_yellow") == 0 ||
	     q_strcasecmp (be->classname, "light_flame_small_white") == 0))
		return 2;
	if (q_strcasecmp (want_base, "s_light.spr") == 0 &&
	    q_strcasecmp (be->classname, "light_globe") == 0)
		return 2;

	return 1;
}

static const char *RT_Effects_MatchBspClassname (const vec3_t origin, const char *model_name)
{
	const char *best_cls = NULL;
	int         best_tier = 0;
	float       best_dist_sq = 16.0001f;

	for (int i = 0; i < rt_fx_bsp_entity_count; i++)
	{
		const rt_fx_bsp_entity_t *be = &rt_fx_bsp_entities[i];
		const float               dx = be->origin[0] - origin[0];
		const float               dy = be->origin[1] - origin[1];
		const float               dz = be->origin[2] - origin[2];
		const float               dist_sq = dx * dx + dy * dy + dz * dz;
		int                       tier;

		if (dist_sq > 16.0f)
			continue;

		tier = RT_Effects_ModelMatchTier (be, model_name);
		if (tier > best_tier || (tier == best_tier && dist_sq < best_dist_sq))
		{
			best_tier = tier;
			best_dist_sq = dist_sq;
			best_cls = be->classname;
		}
	}

	return best_cls;
}

static qboolean RT_Effects_PushBspEntity (const rt_fx_bsp_entity_t *cur)
{
	if (rt_fx_bsp_entity_count >= rt_fx_bsp_entity_cap)
	{
		const int new_cap = rt_fx_bsp_entity_cap > 0 ? rt_fx_bsp_entity_cap * 2 : 256;
		rt_fx_bsp_entity_t *grown = (rt_fx_bsp_entity_t *)Mem_Realloc (
			rt_fx_bsp_entities, sizeof (rt_fx_bsp_entity_t) * (size_t)new_cap);
		if (grown == NULL)
			return false;
		rt_fx_bsp_entities = grown;
		rt_fx_bsp_entity_cap = new_cap;
	}
	rt_fx_bsp_entities[rt_fx_bsp_entity_count++] = *cur;
	return true;
}

static void RT_Effects_ParseBspEntityKey (rt_fx_bsp_entity_t *cur, const char *key,
                                          const char *val, qboolean *has_cls,
                                          qboolean *has_org)
{
	if (q_strcasecmp (key, "classname") == 0)
	{
		q_strlcpy (cur->classname, val, sizeof (cur->classname));
		*has_cls = cur->classname[0] != '\0';
		return;
	}
	if (q_strcasecmp (key, "model") == 0)
	{
		q_strlcpy (cur->model, val, sizeof (cur->model));
		return;
	}
	if (q_strcasecmp (key, "origin") == 0)
	{
		char *end0 = NULL;
		char *end1 = NULL;
		char *end2 = NULL;
		const float ox = strtof (val, &end0);
		const float oy = (end0 != NULL && end0 != val) ? strtof (end0, &end1) : 0.0f;
		const float oz = (end1 != NULL && end1 != end0) ? strtof (end1, &end2) : 0.0f;
		if (end2 != NULL && end2 != end1)
		{
			cur->origin[0] = ox;
			cur->origin[1] = oy;
			cur->origin[2] = oz;
			*has_org = true;
		}
	}
}

static void RT_Effects_ParseBspEntities (void)
{
	const char              *data;
	const rt_fx_bsp_entity_t zero_ent = { 0 };
	rt_fx_bsp_entity_t       cur = zero_ent;
	qboolean                 has_cls = false;
	qboolean                 has_org = false;

	rt_fx_bsp_entity_count = 0;
	rt_fx_static_cls_count = 0;

	if (cl.worldmodel == NULL || cl.worldmodel->entities == NULL)
		return;

	data = cl.worldmodel->entities;

	while ((data = COM_Parse (data)) != NULL)
	{
		if (com_token[0] == '{')
		{
			cur = zero_ent;
			has_cls = false;
			has_org = false;
			continue;
		}
		if (com_token[0] == '}')
		{
			if (has_cls && has_org && !RT_Effects_PushBspEntity (&cur))
				break;
			continue;
		}

		char key[64];
		q_strlcpy (key, com_token, sizeof (key));
		data = COM_Parse (data);
		if (data == NULL)
			break;
		RT_Effects_ParseBspEntityKey (&cur, key, com_token, &has_cls, &has_org);
	}
}

static qboolean RT_Effects_StaticCacheValid (void)
{
	if (cl.static_entities == NULL || cl.num_statics != rt_fx_static_cls_count)
		return false;

	for (int i = 0; i < cl.num_statics; i++)
	{
		if (rt_fx_static_cls[i].ent != cl.static_entities[i])
			return false;
	}
	return true;
}

static void RT_Effects_RefreshStaticClassnames (void)
{
	if (cl.static_entities == NULL || cl.num_statics <= 0)
	{
		rt_fx_static_cls_count = 0;
		return;
	}

	if (RT_Effects_StaticCacheValid ())
		return;

	if (cl.num_statics > rt_fx_static_cls_cap)
	{
		const int           new_cap = cl.num_statics + 64;
		rt_fx_static_cls_t *grown = (rt_fx_static_cls_t *)Mem_Realloc (
			rt_fx_static_cls, sizeof (rt_fx_static_cls_t) * (size_t)new_cap);
		if (grown == NULL)
			return;
		rt_fx_static_cls = grown;
		rt_fx_static_cls_cap = new_cap;
	}

	for (int i = 0; i < cl.num_statics; i++)
	{
		const entity_t *e = cl.static_entities[i];
		rt_fx_static_cls[i].ent = e;
		rt_fx_static_cls[i].classname[0] = '\0';
		if (e != NULL && e->model != NULL)
		{
			const char *classname = RT_Effects_MatchBspClassname (e->origin, e->model->name);
			if (classname != NULL)
				q_strlcpy (rt_fx_static_cls[i].classname, classname,
				           sizeof (rt_fx_static_cls[i].classname));
		}
	}
	rt_fx_static_cls_count = cl.num_statics;
}

static const char *RT_Effects_ResolveQcvmString (int str)
{
	if (str >= 0 && str < sv.qcvm.stringssize && sv.qcvm.strings != NULL)
		return sv.qcvm.strings + str;
	if (str < 0 && str >= -sv.qcvm.numknownstrings && sv.qcvm.knownstrings != NULL)
		return sv.qcvm.knownstrings[-1 - str];
	return NULL;
}

// Lock-free read-only lookup from sv.qcvm without calling PR_SwitchQCVM.
static const char *RT_Effects_ServerClassname (const entity_t *e)
{
	int            entnum;
	const edict_t *ed;

	if (cl.entities == NULL || e < cl.entities || e >= cl.entities + cl.max_edicts)
		return NULL;

	entnum = (int)(e - cl.entities);
	if (!sv.active || sv.qcvm.edicts == NULL || entnum <= 0 || entnum >= sv.qcvm.num_edicts ||
	    sv.qcvm.edict_size <= 0)
		return NULL;

	ed = (const edict_t *)((const byte *)sv.qcvm.edicts +
	                       (size_t)entnum * (size_t)sv.qcvm.edict_size);
	if (ed->free || ed->v.classname == 0)
		return NULL;

	return RT_Effects_ResolveQcvmString (ed->v.classname);
}

static const char *RT_Effects_ResolveStaticClassname (const entity_t *e)
{
	if (e == NULL || e->model == NULL)
		return NULL;

	if (e->rt_static_index > 0)
	{
		const int idx = e->rt_static_index - 1;
		if (idx < rt_fx_static_cls_count && rt_fx_static_cls[idx].ent == e)
			return rt_fx_static_cls[idx].classname[0] != '\0' ? rt_fx_static_cls[idx].classname : NULL;
	}
	return RT_Effects_MatchBspClassname (e->origin, e->model->name);
}

static const char *RT_Effects_ResolveClassname (const entity_t *e)
{
	if (e == NULL || e->model == NULL)
		return NULL;

	if (RT_Effects_IsDynamic (e))
		return RT_Effects_ServerClassname (e);

	return RT_Effects_ResolveStaticClassname (e);
}

static char *RT_Effects_ReadPackFile (const pack_t *pak, const char *filename, int *out_len)
{
	int i;

	if (pak == NULL || filename == NULL)
		return NULL;

	for (i = 0; i < pak->numfiles; i++)
	{
		FILE  *f;
		char  *buf;
		size_t got;
		int    filelen;

		if (q_strcasecmp (pak->files[i].name, filename) != 0)
			continue;

		filelen = pak->files[i].filelen;
		if (filelen <= 0 || filelen > 8 * 1024 * 1024)
			return NULL;

		f = fopen (pak->filename, "rb");
		if (f == NULL)
			return NULL;
		if (fseek (f, pak->files[i].filepos, SEEK_SET) != 0)
		{
			fclose (f);
			return NULL;
		}
		buf = (char *)Mem_Alloc ((size_t)filelen + 1);
		got = fread (buf, 1, (size_t)filelen, f);
		fclose (f);
		if (out_len != NULL)
			*out_len = (got > (size_t)filelen) ? filelen : (int)got;
		buf[got <= (size_t)filelen ? got : (size_t)filelen] = '\0';
		return buf;
	}

	return NULL;
}

static searchpath_t **RT_Effects_BuildSearchOrder (int *out_count)
{
	int            count = 0;
	searchpath_t  *s;
	searchpath_t **order;
	int            i;

	for (s = com_searchpaths; s != NULL; s = s->next)
		count++;

	*out_count = count;
	if (count == 0)
		return NULL;

	order = (searchpath_t **)Mem_Alloc (sizeof (searchpath_t *) * (size_t)count);
	if (order == NULL)
	{
		*out_count = 0;
		return NULL;
	}
	i = count;
	for (s = com_searchpaths; s != NULL; s = s->next)
		order[--i] = s;
	return order;
}

static void RT_Effects_AppendWatchPath (char paths[RT_FX_MAX_WATCH_PATHS][MAX_OSPATH],
                                        size_t *io_count, const char *dir)
{
	char   cand[MAX_OSPATH];
	size_t i;

	if (dir == NULL || dir[0] == '\0' || *io_count >= RT_FX_MAX_WATCH_PATHS)
		return;

	q_snprintf (cand, sizeof (cand), "%s/qray.effects.yaml", dir);
	for (i = 0; i < *io_count; i++)
	{
		if (COM_PathMatches (paths[i], cand))
			return;
	}
	q_strlcpy (paths[*io_count], cand, MAX_OSPATH);
	(*io_count)++;
}

static void RT_Effects_LoadSearchPathEffects (searchpath_t *s,
                                             char          watch_paths[][MAX_OSPATH],
                                             size_t       *watch_count)
{
	if (s->rt_pkz != NULL)
	{
		int   len = 0;
		byte *buf = RT_PKZ_LoadFile (s->rt_pkz, "qray.effects.yaml", &len);
		if (buf != NULL)
		{
			if (len > 0)
				RTFX_AddEntityEffectsBaseYaml ((const char *)buf, (size_t)len);
			Mem_Free (buf);
		}
		return;
	}
	if (s->pack != NULL)
	{
		int   len = 0;
		char *buf = RT_Effects_ReadPackFile (s->pack, "qray.effects.yaml", &len);
		if (buf != NULL)
		{
			if (len > 0)
				RTFX_AddEntityEffectsBaseYaml (buf, (size_t)len);
			Mem_Free (buf);
		}
		return;
	}
	if (s->filename[0] != '\0' &&
	    (!com_gamedir[0] || !COM_PathMatches (s->filename, com_gamedir)))
	{
		RT_Effects_AppendWatchPath (watch_paths, watch_count, s->filename);
	}
}

static size_t RT_Effects_ReloadEntityEffects (void)
{
	char           watch_paths[RT_FX_MAX_WATCH_PATHS][MAX_OSPATH];
	const char    *watch_ptrs[RT_FX_MAX_WATCH_PATHS];
	size_t         watch_count = 0;
	searchpath_t **order;
	int            order_count = 0;
	int            i;
	size_t         bindings = 0;

	RTFX_ClearEntityEffects ();

	order = RT_Effects_BuildSearchOrder (&order_count);
	for (i = 0; i < order_count; i++)
		RT_Effects_LoadSearchPathEffects (order[i], watch_paths, &watch_count);
	if (order != NULL)
		Mem_Free ((const void *)order);

	for (i = 0; i < com_numbasedirs; i++)
	{
		char id1_dir[MAX_OSPATH];
		if (com_basedirs[i][0] == '\0')
			continue;
		q_snprintf (id1_dir, sizeof (id1_dir), "%s/id1", com_basedirs[i]);
		RT_Effects_AppendWatchPath (watch_paths, &watch_count, id1_dir);
	}
	if (com_basedir[0] != '\0')
	{
		char id1_dir[MAX_OSPATH];
		q_snprintf (id1_dir, sizeof (id1_dir), "%s/id1", com_basedir);
		RT_Effects_AppendWatchPath (watch_paths, &watch_count, id1_dir);
	}
	if (com_gamedir[0] != '\0')
		RT_Effects_AppendWatchPath (watch_paths, &watch_count, com_gamedir);

	for (size_t k = 0; k < watch_count; k++)
		watch_ptrs[k] = watch_paths[k];

	RTFX_SetEntityEffectsWatchPaths (watch_ptrs, watch_count);
	RTFX_EntityStats (&bindings, NULL, NULL, NULL, NULL);
	return bindings;
}

static void RT_Effects_Reload_f (void)
{
	size_t bindings;

	RT_CustomLights_ChangeMap (rt_effects_map);
	bindings = RT_Effects_ReloadEntityEffects ();
	RTFX_Reset ();
	RTFX_RefreshClusters ();
	RT_Effects_ClearNormals ();
	Con_Printf ("qray.lights.yaml effects & qray.effects.yaml (%lu binding(s)) reloaded\n",
	            (unsigned long)bindings);
}

static void RT_Effects_List_f (void)
{
	int    seen_sprites = 0;
	int    seen_entities = 0;
	size_t bindings = 0;
	size_t emitters = 0;
	size_t puffs = 0;
	size_t distortions = 0;
	size_t lights = 0;

	RT_Effects_RefreshStaticClassnames ();
	RTFX_EntityStats (&bindings, &emitters, &puffs, &distortions, &lights);

	for (int i = 0; i < cl_numvisedicts; i++)
	{
		const entity_t *e = cl_visedicts[i];

		if (e == NULL || e->model == NULL)
			continue;

		if (e->model->type == mod_sprite)
		{
			const uint64_t id = RT_GetSpriteModelUniqueId (RT_GetEntityUniqueId (e));
			Con_Printf ("%-32s %s  (%.0f %.0f %.0f)\n", e->model->name,
			            RTFX_ShouldHide (e->model->name, id, e->origin, NULL) ? "replaced" : "plain   ",
			            e->origin[0], e->origin[1], e->origin[2]);
			seen_sprites++;
		}
		else if (e->model != cl.worldmodel && e != &cl.viewent)
		{
			const char *classname = RT_Effects_ResolveClassname (e);
			if (RTFX_NeedsEntityObservation (classname, e->model->name))
			{
				Con_Printf ("[entity] %-28s %-24s (%.0f %.0f %.0f)\n",
				            classname != NULL ? classname : "<none>", e->model->name,
				            e->origin[0], e->origin[1], e->origin[2]);
				seen_entities++;
			}
		}
	}
	Con_Printf ("%d sprite(s) in view, %d effect puff(s) live\n", seen_sprites, (int)RTFX_LivePuffs ());
	Con_Printf ("entity fx: %lu binding(s), %d matched in view, %lu emitter(s), %lu puff(s), "
	            "%lu distortion(s), %lu light(s)\n",
	            (unsigned long)bindings, seen_entities, (unsigned long)emitters,
	            (unsigned long)puffs, (unsigned long)distortions, (unsigned long)lights);
}

void RT_Effects_Init (void)
{
	static qboolean initialized = false;

	if (initialized)
		return;
	initialized = true;

	Cvar_RegisterVariable (&rt_sprite_effects);
	Cvar_RegisterVariable (&rt_entity_effects);
	Cmd_AddCommand ("rt_effects_reload", RT_Effects_Reload_f);
	Cmd_AddCommand ("rt_effects_list", RT_Effects_List_f);
	RTFX_Init (RT_Effects_PointInSolid, RT_Effects_ClusterAt);
}

void RT_Effects_Shutdown (void)
{
	RTFX_Shutdown ();
	if (rt_fx_bsp_entities != NULL)
	{
		Mem_Free (rt_fx_bsp_entities);
		rt_fx_bsp_entities = NULL;
	}
	rt_fx_bsp_entity_count = 0;
	rt_fx_bsp_entity_cap = 0;
	if (rt_fx_static_cls != NULL)
	{
		Mem_Free (rt_fx_static_cls);
		rt_fx_static_cls = NULL;
	}
	rt_fx_static_cls_count = 0;
	rt_fx_static_cls_cap = 0;
}

void RT_Effects_NewMap (const char *mapname)
{
	size_t bindings;

	q_strlcpy (rt_effects_map, mapname ? mapname : "", sizeof (rt_effects_map));
	RT_Effects_ClearNormals ();
	rt_effects_last_time = -1.0;
	RT_Effects_ParseBspEntities ();
	// Do NOT wipe loaded level effects here: RT_CustomLights_ChangeMap already parsed
	// `<level>: effects:` from qray.lights.yaml earlier in R_NewMap. Only reset live
	// simulation and bind BSP clusters now that cl.worldmodel is initialized.
	bindings = RT_Effects_ReloadEntityEffects ();
	RTFX_Reset ();
	RTFX_RefreshClusters ();
	Con_DPrintf ("RT: loaded %lu entity FX binding(s) from qray.effects.yaml\n",
	             (unsigned long)bindings);
}

qboolean RT_Effects_ShouldHideEntity (const entity_t *e, qboolean *keep_light)
{
	int         keep = 0;
	const char *classname;
	int         hide;

	if (keep_light != NULL)
		*keep_light = false;

	if (!CVAR_TO_BOOL (rt_entity_effects) || e == NULL || e->model == NULL ||
	    e->model == cl.worldmodel || e == &cl.viewent || !RTFX_HasActiveEntityEffects ())
		return false;

	classname = RT_Effects_ResolveClassname (e);
	hide = RTFX_ShouldHideEntity (classname, e->model->name, &keep);
	if (keep_light != NULL)
		*keep_light = keep != 0;

	return hide != 0;
}

qboolean RT_Effects_ShouldHideSprite (const entity_t *e, int entuniqueid, qboolean *keep_light)
{
	int keep = 0;
	int hide = 0;

	if (keep_light != NULL)
		*keep_light = false;

	if (e == NULL || e->model == NULL)
		return false;

	if (CVAR_TO_BOOL (rt_sprite_effects))
	{
		const uint64_t id = (entuniqueid >= 0) ? RT_GetSpriteModelUniqueId (entuniqueid)
		                                       : RT_GetSpriteModelUniqueId (RT_GetEntityUniqueId (e));
		hide = RTFX_ShouldHide (e->model->name, id, e->origin, &keep);
		if (keep_light != NULL)
			*keep_light = keep != 0;
	}

	if (!hide)
		hide = RT_Effects_ShouldHideEntity (e, keep_light) ? 1 : 0;

	return hide != 0;
}

qboolean RT_Effects_ObserveClassicParticle (const vec3_t org)
{
	if (!CVAR_TO_BOOL (rt_sprite_effects) || org == NULL)
		return false;

	return RTFX_ObserveClassicParticle (cl.time, org) != 0;
}

void RT_Effects_TriggerEvent (const char *event_name, const char *classname, const char *model,
                              const vec3_t origin, const vec3_t normal)
{
	rtfx_event_trigger_t trig = {0};

	if (!CVAR_TO_BOOL (rt_entity_effects) || !RTFX_HasActiveEntityEffects () || origin == NULL)
		return;

	trig.event_name = event_name;
	trig.classname = classname;
	trig.model = model;
	VectorCopy (origin, trig.origin);
	if (normal != NULL)
	{
		VectorCopy (normal, trig.normal);
		VectorCopy (normal, trig.direction);
	}
	else
	{
		trig.normal[2] = 1.0f;
		trig.direction[2] = 1.0f;
	}
	trig.scale = 1.0f;
	trig.cluster = (uint32_t)RT_ParticleClusterAt (origin);
	RTFX_TriggerEvent (cl.time, &trig);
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

static void RT_Effects_FillEntityObservation (const entity_t *e, const char *classname,
                                              rtfx_entity_observation_t *o)
{
	const qboolean dynamic = RT_Effects_IsDynamic (e);
	const double   server_dt = cl.mtime[0] - cl.mtime[1];
	float          m[16];
	vec3_t         zero = {0.0f, 0.0f, 0.0f};
	vec3_t         ang;
	float          ext_x;
	float          ext_y;
	float          ext_z;
	float          max_ext;

	const rtfx_entity_observation_t empty = {0};
	*o = empty;
	o->classname = classname;
	o->model = e->model->name;
	o->instance_id = (uint64_t)RT_GetEntityUniqueId (e) + 1ull;
	o->cluster = (uint32_t)RT_ParticleClusterAt (e->origin);
	o->is_static = !dynamic;
	o->transform_valid = 1;

	VectorCopy (e->origin, o->origin);
	if (dynamic && cl.entities != NULL && e >= cl.entities && e < cl.entities + cl.max_edicts &&
	    server_dt > 0.001 && e->msgtime == cl.mtime[0])
	{
		VectorCopy (e->msg_origins[1], o->prev_origin);
		o->prev_dt = (float)server_dt;
		o->has_prev_origin = 1;
	}
	else
	{
		VectorCopy (e->origin, o->prev_origin);
	}

	VectorCopy (e->angles, ang);
	IdentityMatrix (m);
	R_RotateForEntity (m, zero, ang);
	// OpenGL column-major: col0 = forward (+X), col1 = left (+Y), col2 = up (+Z).
	o->forward[0] = m[0];
	o->forward[1] = m[1];
	o->forward[2] = m[2];
	o->left[0] = m[4];
	o->left[1] = m[5];
	o->left[2] = m[6];
	o->up[0] = m[8];
	o->up[1] = m[9];
	o->up[2] = m[10];
	o->surface_normal[0] = o->up[0];
	o->surface_normal[1] = o->up[1];
	o->surface_normal[2] = o->up[2];

	ext_x = e->model->maxs[0] - e->model->mins[0];
	ext_y = e->model->maxs[1] - e->model->mins[1];
	ext_z = e->model->maxs[2] - e->model->mins[2];
	max_ext = q_max (ext_x, q_max (ext_y, ext_z));
	o->radius = max_ext > 1.0f ? (0.5f * max_ext) : 10.0f;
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

static qboolean RT_Effects_EntityAlreadySeen (const entity_t *e, size_t seen_count)
{
	for (size_t i = 0; i < seen_count; i++)
	{
		if (rt_fx_entity_seen[i] == e)
			return true;
	}
	return false;
}

static size_t RT_Effects_CollectEntityObservations (void)
{
	size_t count = 0;

	if (!r_drawentities.value || !RTFX_HasActiveEntityEffects ())
		return 0;

	RT_Effects_RefreshStaticClassnames ();

	for (int i = 0; i < cl_numvisedicts && count < RT_FX_MAX_OBSERVATIONS; i++)
	{
		const entity_t *e = cl_visedicts[i];
		const char     *classname;

		if (e == NULL || e->model == NULL || e->model == cl.worldmodel || e == &cl.viewent ||
		    (e->eflags & EFLAGS_EXTERIORMODEL) || ENTALPHA_DECODE (e->alpha) <= 0.0f)
			continue;
		if (RT_Effects_EntityAlreadySeen (e, count))
			continue;

		classname = RT_Effects_ResolveClassname (e);
		if (!RTFX_NeedsEntityObservation (classname, e->model->name))
			continue;

		rt_fx_entity_seen[count] = e;
		RT_Effects_FillEntityObservation (e, classname, &rt_fx_entity_obs[count]);
		count++;
	}

	return count;
}

void RT_Effects_UploadFrame (void)
{
	const qboolean sprite_enabled = CVAR_TO_BOOL (rt_sprite_effects) && vulkan_globals.instance != NULL;
	const qboolean entity_enabled = CVAR_TO_BOOL (rt_entity_effects) && vulkan_globals.instance != NULL;
	const qboolean enabled = sprite_enabled || entity_enabled;
	const qboolean frozen = RT_Effects_Frozen ();
	size_t         sprite_count = 0;
	size_t         entity_count = 0;
	float          dt;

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

	if (entity_enabled && RTFX_HasEntityWatchPaths ())
		RTFX_PollEntityEffectsHotReload (cl.time);

	if (!RTFX_HasActiveEffects () && !RTFX_HasActiveEntityEffects ())
	{
		RTFX_ClearGpu (vulkan_globals.instance);
		rt_effects_last_time = cl.time;
		return;
	}

	dt = RT_Effects_ComputeDt ();
	if (sprite_enabled)
		sprite_count = RT_Effects_CollectObservations ();
	if (entity_enabled)
		entity_count = RT_Effects_CollectEntityObservations ();

	rtfx_frame_desc_t frame_desc = {};
	frame_desc.sim_time = cl.time;
	frame_desc.dt = dt;
	frame_desc.frozen = frozen;
	frame_desc.cam_origin = r_origin;
	frame_desc.obs = rt_fx_obs;
	frame_desc.count = sprite_count;
	frame_desc.entity_obs = rt_fx_entity_obs;
	frame_desc.entity_count = entity_count;
	RTFX_FrameEx (vulkan_globals.instance, &frame_desc);
}
