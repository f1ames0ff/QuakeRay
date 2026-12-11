/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2010-2014 QuakeSpasm developers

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
// r_light.c

#include "quakedef.h"
#include "atomics.h"
#include "rt_lights.h"
#include "rt_light_admit.h"

extern cvar_t r_flatlightstyles; // johnfitz
extern cvar_t r_lerplightstyles;
extern cvar_t r_gpulightmapupdate;

extern SDL_mutex *lightcache_mutex;

/*
==================
R_AnimateLight
==================
*/
void R_AnimateLight (void)
{
	int    i, j, k, n;
	double f;

	//
	// light animations
	// 'm' is normal light, 'a' is no light, 'z' is double bright
	i = f = cl.time * 10;
	for (j = 0; j < MAX_LIGHTSTYLES; j++)
	{
		if (!cl_lightstyle[j].length)
		{
			d_lightstylevalue[j] = 256;
			continue;
		}
		// johnfitz -- r_flatlightstyles
		if (r_flatlightstyles.value == 2)
			k = n = cl_lightstyle[j].peak - 'a';
		else if (r_flatlightstyles.value == 1)
			k = n = cl_lightstyle[j].average - 'a';
		else
		{
			k = cl_lightstyle[j].map[i % cl_lightstyle[j].length] - 'a';
			n = cl_lightstyle[j].map[(i + 1) % cl_lightstyle[j].length] - 'a';
		}
		if (!r_gpulightmapupdate.value || !r_lerplightstyles.value || (r_lerplightstyles.value < 2 && abs (n - k) >= ('m' - 'a') / 2))
			n = k;
		d_lightstylevalue[j] = (k + (n - k) * (f - i)) * 22;
		// johnfitz
	}
}

/*
=============================================================================
LIGHT SAMPLING

=============================================================================
*/

static void InterpolateLightmap (vec3_t color, msurface_t *surf, int ds, int dt)
{
	byte *lightmap;
	int   maps, line3, dsfrac = ds & 15, dtfrac = dt & 15, r00 = 0, g00 = 0, b00 = 0, r01 = 0, g01 = 0, b01 = 0, r10 = 0, g10 = 0, b10 = 0, r11 = 0, g11 = 0,
					 b11 = 0;
	int scale;
	line3 = ((surf->extents[0] >> 4) + 1) * 3;

	lightmap = surf->samples + ((dt >> 4) * ((surf->extents[0] >> 4) + 1) + (ds >> 4)) * 3; // LordHavoc: *3 for color

	for (maps = 0; maps < MAXLIGHTMAPS && surf->styles[maps] != 255; maps++)
	{
		scale = d_lightstylevalue[surf->styles[maps]];
		r00 += lightmap[0] * scale;
		g00 += lightmap[1] * scale;
		b00 += lightmap[2] * scale;
		r01 += lightmap[3] * scale;
		g01 += lightmap[4] * scale;
		b01 += lightmap[5] * scale;
		r10 += lightmap[line3 + 0] * scale;
		g10 += lightmap[line3 + 1] * scale;
		b10 += lightmap[line3 + 2] * scale;
		r11 += lightmap[line3 + 3] * scale;
		g11 += lightmap[line3 + 4] * scale;
		b11 += lightmap[line3 + 5] * scale;
		lightmap += ((surf->extents[0] >> 4) + 1) * ((surf->extents[1] >> 4) + 1) * 3; // LordHavoc: *3 for colored lighting
	}

	color[0] = ((((((((r11 - r10) * dsfrac) >> 4) + r10) - ((((r01 - r00) * dsfrac) >> 4) + r00)) * dtfrac) >> 4) + ((((r01 - r00) * dsfrac) >> 4) + r00)) *
	           (1.f / 256.f);
	color[1] = ((((((((g11 - g10) * dsfrac) >> 4) + g10) - ((((g01 - g00) * dsfrac) >> 4) + g00)) * dtfrac) >> 4) + ((((g01 - g00) * dsfrac) >> 4) + g00)) *
	           (1.f / 256.f);
	color[2] = ((((((((b11 - b10) * dsfrac) >> 4) + b10) - ((((b01 - b00) * dsfrac) >> 4) + b00)) * dtfrac) >> 4) + ((((b01 - b00) * dsfrac) >> 4) + b00)) *
	           (1.f / 256.f);
}

/*
=============
RecursiveLightPoint -- johnfitz -- replaced entire function for lit support via lordhavoc
=============
*/
int RecursiveLightPoint (lightcache_t *cache, mnode_t *node, vec3_t rayorg, vec3_t start, vec3_t end, float *maxdist)
{
	float  front, back, frac;
	vec3_t mid;

loc0:
	if (node->contents < 0)
		return false; // didn't hit anything

	// calculate mid point
	if (node->plane->type < 3)
	{
		front = start[node->plane->type] - node->plane->dist;
		back = end[node->plane->type] - node->plane->dist;
	}
	else
	{
		front = DotProduct (start, node->plane->normal) - node->plane->dist;
		back = DotProduct (end, node->plane->normal) - node->plane->dist;
	}

	// LordHavoc: optimized recursion
	if ((back < 0) == (front < 0))
	//		return RecursiveLightPoint (cache, node->children[front < 0], rayorg, start, end, maxdist);
	{
		node = node->children[front < 0];
		goto loc0;
	}

	frac = front / (front - back);
	mid[0] = start[0] + (end[0] - start[0]) * frac;
	mid[1] = start[1] + (end[1] - start[1]) * frac;
	mid[2] = start[2] + (end[2] - start[2]) * frac;

	// go down front side
	if (RecursiveLightPoint (cache, node->children[front < 0], rayorg, start, mid, maxdist))
		return true; // hit something
	else
	{
		unsigned int i;
		int          ds, dt;
		msurface_t  *surf;

		surf = cl.worldmodel->surfaces + node->firstsurface;
		for (i = 0; i < node->numsurfaces; i++, surf++)
		{
			float  sfront, sback, dist;
			vec3_t raydelta;

			if (surf->flags & SURF_DRAWTILED)
				continue; // no lightmaps

			// ericw -- added double casts to force 64-bit precision.
			// Without them the zombie at the start of jam3_ericw.bsp was
			// incorrectly being lit up in SSE builds.
			ds = (int)((double)DoublePrecisionDotProduct (mid, surf->texinfo->vecs[0]) + surf->texinfo->vecs[0][3]);
			dt = (int)((double)DoublePrecisionDotProduct (mid, surf->texinfo->vecs[1]) + surf->texinfo->vecs[1][3]);

			if (ds < surf->texturemins[0] || dt < surf->texturemins[1])
				continue;

			ds -= surf->texturemins[0];
			dt -= surf->texturemins[1];

			if (ds > surf->extents[0] || dt > surf->extents[1])
				continue;

			if (surf->plane->type < 3)
			{
				sfront = rayorg[surf->plane->type] - surf->plane->dist;
				sback = end[surf->plane->type] - surf->plane->dist;
			}
			else
			{
				sfront = DotProduct (rayorg, surf->plane->normal) - surf->plane->dist;
				sback = DotProduct (end, surf->plane->normal) - surf->plane->dist;
			}
			VectorSubtract (end, rayorg, raydelta);
			dist = sfront / (sfront - sback) * VectorLength (raydelta);

			if (!surf->samples)
			{
				// We hit a surface that is flagged as lightmapped, but doesn't have actual lightmap info.
				// Instead of just returning black, we'll keep looking for nearby surfaces that do have valid samples.
				// This fixes occasional pitch-black models in otherwise well-lit areas in DOTM (e.g. mge1m1, mge4m1)
				// caused by overlapping surfaces with mixed lighting data.
				const float nearby = 8.f;
				dist += nearby;
				*maxdist = q_min (*maxdist, dist);
				continue;
			}

			if (dist < *maxdist)
			{
				cache->surfidx = surf - cl.worldmodel->surfaces + 1;
				cache->ds = ds;
				cache->dt = dt;
			}
			else
			{
				cache->surfidx = -1;
			}

			return true; // success
		}

		// go down back side
		return RecursiveLightPoint (cache, node->children[front >= 0], rayorg, mid, end, maxdist);
	}
}

/*
=============
R_LightPoint -- johnfitz -- replaced entire function for lit support via lordhavoc
=============
*/
int R_LightPoint (vec3_t p, lightcache_t *cache, vec3_t *lightcolor)
{
	vec3_t end;
	float  maxdist = 8192.f; // johnfitz -- was 2048

	if (!cl.worldmodel->lightdata)
	{
		(*lightcolor)[0] = (*lightcolor)[1] = (*lightcolor)[2] = 255;
		return 255;
	}

	end[0] = p[0];
	end[1] = p[1];
	end[2] = p[2] - maxdist;

	(*lightcolor)[0] = (*lightcolor)[1] = (*lightcolor)[2] = 0;

	SDL_mutex *mtx = cache->mutex ? cache->mutex : lightcache_mutex;
	SDL_LockMutex (mtx);
	if (!cache || cache->surfidx <= 0 // no cache or pitch black
	    || cache->surfidx > cl.worldmodel->numsurfaces || fabsf (cache->pos[0] - p[0]) >= 1.f || fabsf (cache->pos[1] - p[1]) >= 1.f ||
	    fabsf (cache->pos[2] - p[2]) >= 1.f)
	{
		cache->surfidx = 0;
		VectorCopy (p, cache->pos);
		RecursiveLightPoint (cache, cl.worldmodel->nodes, p, p, end, &maxdist);
	}

	if (cache && cache->surfidx > 0)
		InterpolateLightmap (*lightcolor, cl.worldmodel->surfaces + cache->surfidx - 1, cache->ds, cache->dt);
	SDL_UnlockMutex (mtx);

	return (((*lightcolor)[0] + (*lightcolor)[1] + (*lightcolor)[2]) * (1.0f / 3.0f));
}



extern cvar_t rt_elight_normaliz, rt_elight_default, rt_elight_default_mdl, rt_elight_radius, rt_elight_threshold;
extern cvar_t rt_truelight;
extern cvar_t rt_materials_only;
extern cvar_t rt_poi_trigger, rt_poi_func, rt_poi_weapon, rt_poi_pwrup, rt_poi_armor, rt_poi_key, rt_poi_health, rt_poi_ammo;
extern cvar_t rt_poi_distthresh, rt_poi_distthresh_super;
extern cvar_t rt_light_reach_static;
extern cvar_t rt_light_reach_dynamic;
extern cvar_t rt_light_grid;
extern cvar_t rt_light_report_filter;


static qboolean StartsWith (const char *val, const char *begin)
{
	return strncmp (val, begin, strlen (begin)) == 0;
}


// look https://www.gamers.org/dEngine/quake/QDP/qmapspec.html#2.3.1
// for classnames

static qboolean IsClassname_Light (const char *classname)
{
	return StartsWith (classname, "light");
}

static qboolean IsClassname_LightWithModel (const char *classname)
{
	// For example,
	//    "light_fluoro"
	//    "light_fluorospark"
	//    "light_globe"
	//    "light_torch_small_walltorch"
	//    "light_flame_small_yellow"
	//    "light_flame_large_yellow"
	//    "light_flame_small_white"
	// but not just "light"
	
	return StartsWith (classname, "light_");
}

static qboolean IsClassname_Offsetted (const char *classname)
{
	// to prevent light source being inside the flame model
	return strcmp (classname, "light_torch_small_walltorch") == 0;
}

static qboolean IsClassname_PointOfInterest (const char *classname, qboolean *out_superimportant)
{
	if (CVAR_TO_BOOL (rt_poi_trigger))
	{
		if (StartsWith (classname, "trigger") || strcmp (classname, "info_teleport_destination") == 0)
		{
			*out_superimportant = true;
			return true;
		}
	}

	if (CVAR_TO_BOOL (rt_poi_func))
	{
		if (StartsWith (classname, "func"))
		{
			*out_superimportant = true;
			return true;
		}
	}

	if (CVAR_TO_BOOL (rt_poi_weapon))
	{
		if (strcmp (classname, "item_weapon") == 0 ||
			StartsWith(classname, "weapon"))
		{
			return true;
		}
	}

	if (StartsWith (classname, "item"))
	{
		if (CVAR_TO_BOOL (rt_poi_pwrup))
		{
			if (StartsWith (classname, "item_artifact"))
			{
				return true;
			}
		}

		if (CVAR_TO_BOOL (rt_poi_armor))
		{
			if (StartsWith (classname, "item_armor"))
			{
				return true;
			}
		}

		if (CVAR_TO_BOOL (rt_poi_key))
		{
			if (strcmp (classname, "item_sigil") == 0 || 
				StartsWith (classname, "item_key"))
			{
				*out_superimportant = true;
				return true;
			}
		}

		if (CVAR_TO_BOOL (rt_poi_ammo))
		{
			if (strcmp (classname, "item_cells") == 0 || 
				strcmp (classname, "item_rockets") == 0 || 
				strcmp (classname, "item_shells") == 0 ||
			    strcmp (classname, "item_spikes") == 0)
			{
				return true;
			}
		}

		if (CVAR_TO_BOOL (rt_poi_health))
		{
			if (strcmp (classname, "item_health") == 0)
			{
				return true;
			}
		}
	}

	return false;
}



typedef struct rt_poi_s
{
	vec3_t origin;
	qboolean is_super_imporant;
} rt_poi_t;

rt_poi_t *rt_poi = NULL;
int       rt_poi_count = 0;
int       rt_poi_allocated = 0;

static void RT_ParsePointsOfInterest ()
{
	rt_poi_count = 0;

    char key[128], value[4096];

    if (!cl.worldmodel)
	{
		return;
	}

	const char* data = cl.worldmodel->entities;
	if (!data)
	{
		return;
	}
	
	rt_poi_t cur_values = {0};
	int      cur_state = 0;

    #define CUR_STRUCT_STARTED 1
    #define CUR_IS_POI         2
    #define CUR_FOUND_ORIGIN   4
	    
	while (1)
	{
		data = COM_Parse (data);
		if (!data)
			return; // error

	    if (com_token[0] == '{')
	    {
			memset (&cur_values, 0, sizeof (cur_values));
			cur_state = CUR_STRUCT_STARTED;
            continue;
	    }
	    else if (com_token[0] == '}')
		{
			if ((cur_state & CUR_STRUCT_STARTED) &&
			    (cur_state & CUR_IS_POI) &&
			    (cur_state & CUR_FOUND_ORIGIN))
			{
				if (rt_poi_count >= rt_poi_allocated)
				{
					rt_poi_allocated += 256;
					rt_poi = Mem_Realloc (rt_poi, sizeof (rt_poi_t) * rt_poi_allocated);
				}

				rt_poi[rt_poi_count] = cur_values;
				rt_poi_count++;
			}

			cur_state = 0; // end of struct
			continue;
		}

		if (com_token[0] == '_')
			q_strlcpy (key, com_token + 1, sizeof (key));
		else
			q_strlcpy (key, com_token, sizeof (key));
		while (key[0] && key[strlen (key) - 1] == ' ') // remove trailing spaces
			key[strlen (key) - 1] = 0;
		data = COM_Parse (data);
		if (!data)
			return; // error
		q_strlcpy (value, com_token, sizeof (value));

		
		if (strcmp (key, "classname") == 0)
		{
			qboolean is_super = 0;

			if (IsClassname_PointOfInterest (value, &is_super))
			{
				cur_state |= CUR_IS_POI;
				cur_values.is_super_imporant = is_super;
			}
		}
		else if (strcmp (key, "origin") == 0)
		{
			vec3_t tmpvec;
			int    components = sscanf (value, "%f %f %f", &tmpvec[0], &tmpvec[1], &tmpvec[2]);

			if (components == 3)
			{
				cur_values.origin[0] = tmpvec[0];
				cur_values.origin[1] = tmpvec[1];
				cur_values.origin[2] = tmpvec[2];
				cur_state |= CUR_FOUND_ORIGIN;
			}
		}
	}

}

static qboolean IsAroundPOI (vec3_t origin)
{
	float threshold = METRIC_TO_QUAKEUNIT (CVAR_TO_FLOAT (rt_poi_distthresh));
	float threshold_loose = METRIC_TO_QUAKEUNIT (CVAR_TO_FLOAT (rt_poi_distthresh_super));

	threshold *= threshold;
	threshold_loose *= threshold_loose;

	for (int i = 0; i < rt_poi_count;i++)
	{
		const rt_poi_t *src = &rt_poi[i];

		vec3_t v;
		VectorSubtract (src->origin, origin, v);

		float distsq_thresh = src->is_super_imporant ? threshold_loose : threshold;

		if (DotProduct (v, v) < distsq_thresh)
		{
			return true;
		}
	}

	return false;
}



typedef struct rt_elight_s
{
	int      state;
	vec3_t   origin;
	vec3_t   color;
	qboolean has_color;
	float    intensity;
	int      lightstyle;
	qboolean is_around_poi;
	char     classname[64]; // the map entity's classname: the light's name in lights.yaml
} rt_elight_t;

rt_elight_t *rt_elights = NULL;
int          rt_elights_count = 0;
int          rt_elights_allocated = 0;

/* rt_elights indexed by lightstyle; RT_NearestStyledLightDistance only reads one style. */
static int  rt_styled_elights[MAX_LIGHTSTYLES];
static int  rt_styled_elight_counts[MAX_LIGHTSTYLES];
static int *rt_styled_elight_index = NULL;
static int             rt_styled_elight_revision = -1;
static atomic_uint32_t rt_elights_revision;

#define STRUCT_STATE_STRUCT_STARTED       1
#define STRUCT_STATE_FOUND_LIGHTCLASSNAME 2
#define STRUCT_STATE_FOUND_ORIGIN         4
#define STRUCT_STATE_FOUND_INTENSITY      8
#define STRUCT_STATE_FOUND_WITH_MODEL     16
#define STRUCT_STATE_FOUND_LIGHTSTYLE     32
#define STRUCT_STATE_FOUND_APPLY_OFFSET   64

// Parse worldmodel->entities, to find static lights
void RT_ParseElights ()
{
	rt_elights_count = 0;
	Atomic_AddUInt32 (&rt_elights_revision, 1u);

	RT_ParsePointsOfInterest ();


	char key[128], value[4096];

    if (!cl.worldmodel)
	{
		return;
	}

	const char* data = cl.worldmodel->entities;
	if (!data)
	{
		return;
	}
	
	rt_elight_t struct_values = {0};

	while (1)
	{
		data = COM_Parse (data);
		if (!data)
			return; // error

	    if (com_token[0] == '{')
	    {
			memset (&struct_values, 0, sizeof (struct_values));
			struct_values.state = STRUCT_STATE_STRUCT_STARTED;
            continue;
	    }
	    else if (com_token[0] == '}')
		{
			if ((struct_values.state & STRUCT_STATE_STRUCT_STARTED) &&
			    (struct_values.state & STRUCT_STATE_FOUND_LIGHTCLASSNAME) &&
			    (struct_values.state & STRUCT_STATE_FOUND_ORIGIN))
			{
				struct_values.is_around_poi = IsAroundPOI (struct_values.origin);


				if (rt_elights_count >= rt_elights_allocated)
				{
					rt_elights_allocated += 256;
					rt_elights = Mem_Realloc (rt_elights, sizeof (rt_elight_t) * rt_elights_allocated);
				}
				rt_elights[rt_elights_count] = struct_values;
				rt_elights_count++;
			}

			struct_values.state = 0; // end of struct
			continue;
		}

		if (com_token[0] == '_')
			q_strlcpy (key, com_token + 1, sizeof (key));
		else
			q_strlcpy (key, com_token, sizeof (key));
		while (key[0] && key[strlen (key) - 1] == ' ') // remove trailing spaces
			key[strlen (key) - 1] = 0;
		data = COM_Parse (data);
		if (!data)
			return; // error
		q_strlcpy (value, com_token, sizeof (value));

		
		if (strcmp (key, "classname") == 0)
		{
			q_strlcpy (struct_values.classname, value, sizeof (struct_values.classname));

			if (IsClassname_Light (value))
			{
				struct_values.state |= STRUCT_STATE_FOUND_LIGHTCLASSNAME;
			}

			if (IsClassname_LightWithModel (value))
			{
				struct_values.state |= STRUCT_STATE_FOUND_WITH_MODEL;

				if (IsClassname_Offsetted (value))
				{
					struct_values.state |= STRUCT_STATE_FOUND_APPLY_OFFSET;
				}
			}
		}
		else if (strcmp (key, "origin") == 0)
		{
			vec3_t tmpvec;
			int    components = sscanf (value, "%f %f %f", &tmpvec[0], &tmpvec[1], &tmpvec[2]);

			if (components == 3)
			{
				struct_values.origin[0] = tmpvec[0];
				struct_values.origin[1] = tmpvec[1];
				struct_values.origin[2] = tmpvec[2];
				struct_values.state |= STRUCT_STATE_FOUND_ORIGIN;
			}
		}
		else if (strcmp (key, "light") == 0)
		{
			float tmpval = strtof(value, NULL);

		    if (tmpval > 0.0f)
			{
				struct_values.intensity = tmpval;
				struct_values.state |= STRUCT_STATE_FOUND_INTENSITY;
			}
		}
		else if (strcmp (key, "style") == 0)
		{
			int tmpval = strtol (value, NULL, 10);

			if (tmpval >= 0 && tmpval < MAX_LIGHTSTYLES)
			{
				struct_values.lightstyle = tmpval;
				struct_values.state |= STRUCT_STATE_FOUND_LIGHTSTYLE;
			}
		}
		else if (strcmp (key, "color") == 0)
		{
			vec3_t tmpcolor;

			if (sscanf (value, "%f %f %f", &tmpcolor[0], &tmpcolor[1], &tmpcolor[2]) == 3)
			{
				VectorCopy (tmpcolor, struct_values.color);
				struct_values.has_color = true;
			}
		}
	}
}

int RT_MapLightCount (void)
{
	return rt_elights_count;
}

qboolean RT_MapLightInfo (int index, vec3_t origin, vec3_t color, qboolean *hasColor,
                          float *intensity, int *style)
{
	const rt_elight_t *src;
	float              quake_intensity;

	if (index < 0 || index >= rt_elights_count)
		return false;

	src = &rt_elights[index];

	VectorCopy (src->origin, origin);

	if (src->state & STRUCT_STATE_FOUND_APPLY_OFFSET)
		origin[2] += METRIC_TO_QUAKEUNIT (0.75f);

	if (color)
		VectorCopy (src->color, color);

	if (hasColor)
		*hasColor = src->has_color;

	if (src->state & STRUCT_STATE_FOUND_INTENSITY)
		quake_intensity = src->intensity;
	else if (src->state & STRUCT_STATE_FOUND_WITH_MODEL)
		quake_intensity = CVAR_TO_FLOAT (rt_elight_default_mdl);
	else
		quake_intensity = CVAR_TO_FLOAT (rt_elight_default);

	if (intensity)
		*intensity = quake_intensity / q_max (CVAR_TO_FLOAT (rt_elight_normaliz), 1.0f);

	if (style)
		*style = (src->state & STRUCT_STATE_FOUND_LIGHTSTYLE) ? src->lightstyle : 0;

	return true;
}

qboolean RT_MapLightIsLevelClass (int index)
{
	return index >= 0 && index < rt_elights_count &&
	       (rt_elights[index].state & STRUCT_STATE_FOUND_WITH_MODEL) != 0;
}

qboolean RT_AllowFakeLights (void)
{
	return !CVAR_TO_BOOL (rt_materials_only) && CVAR_TO_FLOAT (rt_truelight) < 2;
}

int RT_GetFlameElightOrigins (vec3_t *out_origins, uint8_t *out_large, int max_count)
{
	if (out_origins == NULL || max_count <= 0)
	{
		return 0;
	}

	int count = 0;
	for (int i = 0; i < rt_elights_count && count < max_count; i++)
	{
		const rt_elight_t *src = &rt_elights[i];
		if (!src->classname[0])
		{
			continue;
		}
		if (strstr (src->classname, "torch") == NULL && strstr (src->classname, "flame") == NULL)
		{
			continue;
		}

		VectorCopy (src->origin, out_origins[count]);
		out_origins[count][2] += (src->state & STRUCT_STATE_FOUND_APPLY_OFFSET) ? 8.0f : 4.0f;

		if (out_large != NULL)
		{
			out_large[count] = (strstr (src->classname, "large") != NULL ||
			                    strstr (src->classname, "braz") != NULL ||
			                    strstr (src->classname, "pyre") != NULL)
			                       ? 1u
			                       : 0u;
		}
		count++;
	}

	return count;
}

void RT_BuildStyledLightIndex (void)
{
	int starts[MAX_LIGHTSTYLES + 1];
	int counts[MAX_LIGHTSTYLES];
	int fill[MAX_LIGHTSTYLES];

	memset (counts, 0, sizeof (counts));

	for (int i = 0; i < rt_elights_count; i++)
	{
		const rt_elight_t *src = &rt_elights[i];

		if (src->state & STRUCT_STATE_FOUND_LIGHTSTYLE)
			counts[src->lightstyle]++;
	}

	starts[0] = 0;
	for (int s = 0; s < MAX_LIGHTSTYLES; s++)
	{
		rt_styled_elights[s]       = starts[s];
		rt_styled_elight_counts[s] = counts[s];
		starts[s + 1]              = starts[s] + counts[s];
	}

	const int total = starts[MAX_LIGHTSTYLES];

	if (total > 0)
	{
		rt_styled_elight_index = Mem_Realloc (rt_styled_elight_index, sizeof (int) * total);
	}

	memcpy (fill, starts, sizeof (fill));

	/* Ascending source order: a style's list visits the entities the full scan used to. */
	for (int i = 0; i < rt_elights_count; i++)
	{
		const rt_elight_t *src = &rt_elights[i];

		if (!(src->state & STRUCT_STATE_FOUND_LIGHTSTYLE))
			continue;

		rt_styled_elight_index[fill[src->lightstyle]++] = i;
	}

	rt_styled_elight_revision = (int)Atomic_LoadUInt32 (&rt_elights_revision);
}

float RT_NearestStyledLightDistance (int style, const vec3_t point)
{
	if (style < 0 || style >= MAX_LIGHTSTYLES)
	{
		return -1.0f;
	}

	assert (rt_styled_elight_revision == (int)Atomic_LoadUInt32 (&rt_elights_revision));

	const int start = rt_styled_elights[style];
	const int count = rt_styled_elight_counts[style];
	float     nearest = -1.0f;

	for (int k = 0; k < count; k++)
	{
		const rt_elight_t *src = &rt_elights[rt_styled_elight_index[start + k]];

		vec3_t delta;
		VectorSubtract (src->origin, point, delta);

		const float dist = VectorLength (delta);

		if (nearest < 0.0f || dist < nearest)
			nearest = dist;
	}

	return nearest;
}

void RT_UploadAllElights ()
{
	if (CVAR_TO_FLOAT (rt_truelight) > 0 || CVAR_TO_BOOL (rt_materials_only))
	{
		return;
	}

	if (CVAR_TO_FLOAT (rt_elight_normaliz) < 0.5f)
	{
		return;
	}

	for (int i = 0; i < rt_elights_count; i++)
	{
		const rt_elight_t *src = &rt_elights[i];

		assert (src->state & STRUCT_STATE_STRUCT_STARTED);
		assert (src->state & STRUCT_STATE_FOUND_LIGHTCLASSNAME);
		assert (src->state & STRUCT_STATE_FOUND_ORIGIN);

		float quake_intensity;
		if (src->state & STRUCT_STATE_FOUND_INTENSITY)
		{
			quake_intensity = src->intensity;
		}
		else
		{
			quake_intensity = src->state & STRUCT_STATE_FOUND_WITH_MODEL ? CVAR_TO_FLOAT (rt_elight_default_mdl) : CVAR_TO_FLOAT (rt_elight_default);
		}

		qboolean accept = 
			quake_intensity >= CVAR_TO_FLOAT (rt_elight_threshold) &&
			CVAR_TO_FLOAT (rt_elight_threshold) >= 0;

		if (src->state & STRUCT_STATE_FOUND_WITH_MODEL)
		{
			accept = true;
		}

	    if ((src->state & STRUCT_STATE_FOUND_LIGHTSTYLE) && src->lightstyle > 0)
		{
			accept = true;
		}

		if (src->is_around_poi)
		{
			accept = true;
		}

		if (accept)
		{
			rt_emitter_light_t light;

			memset (&light, 0, sizeof (light));
			light.name = src->classname;
			light.uniqueID = (uint64_t)UINT16_MAX + i;
			light.kind = RT_LIGHT_KIND_MAP;
			VectorCopy (src->origin, light.position);
			RT_INIT_DEFAULT_LIGHT_COLOR (light.color);
			light.intensity = quake_intensity / CVAR_TO_FLOAT (rt_elight_normaliz);
			light.radius = CVAR_TO_FLOAT (rt_elight_radius);
			light.style = (src->state & STRUCT_STATE_FOUND_LIGHTSTYLE) ? src->lightstyle : -1;

			// offset up a bit, so light is not inside the model itself
			if (src->state & STRUCT_STATE_FOUND_APPLY_OFFSET)
			{
				light.position[2] += METRIC_TO_QUAKEUNIT (0.75f);
			}

			RT_LIGHT_Emit (&light);
		}
	}
}

#define RT_LIGHT_GRID_MAX_LIGHTS    QR_MAX_REGISTERED_LIGHTS
#define RT_LIGHT_GRID_UID_HINTS     4096

static uint64_t rt_grid_reach_uids[RT_LIGHT_GRID_MAX_LIGHTS];
static float    rt_grid_reach_values[RT_LIGHT_GRID_MAX_LIGHTS];
static int      rt_grid_reach_count;
static uint16_t rt_grid_uid_hint[RT_LIGHT_GRID_UID_HINTS];

static uint32_t RT_GridUidHint (uint64_t uniqueID)
{
	return (uint32_t) ((uniqueID * 0x9E3779B97F4A7C15ull) >> 52) & (RT_LIGHT_GRID_UID_HINTS - 1);
}

static rt_light_budget_t rt_light_budget;
static SDL_mutex *rt_light_reg_mutex;

void RT_LightGridReachReset (void)
{
	if (rt_light_reg_mutex == NULL)
		rt_light_reg_mutex = SDL_CreateMutex ();

	rt_grid_reach_count = 0;
	RT_LightBudgetInit (&rt_light_budget);
}

int RT_LightBudgetAvailable (void)
{
	return RT_LightBudgetRemaining (&rt_light_budget);
}

qboolean RT_LightBudgetTake (int count)
{
	qboolean taken;

	if (rt_light_reg_mutex == NULL)
		rt_light_reg_mutex = SDL_CreateMutex ();

	SDL_LockMutex (rt_light_reg_mutex);
	taken = RT_LightBudgetClaim (&rt_light_budget, count) != 0;
	SDL_UnlockMutex (rt_light_reg_mutex);

	return taken;
}

void RT_LightBudgetRelease (int count)
{
	if (count <= 0)
		return;

	if (rt_light_reg_mutex == NULL)
		rt_light_reg_mutex = SDL_CreateMutex ();

	SDL_LockMutex (rt_light_reg_mutex);
	RT_LightBudgetRefund (&rt_light_budget, count);
	SDL_UnlockMutex (rt_light_reg_mutex);
}

float RT_LightReachDynamic (void)
{
	return METRIC_TO_QUAKEUNIT (CVAR_TO_FLOAT (rt_light_reach_dynamic));
}

float RT_LightReachStatic (void)
{
	const float reach = CVAR_TO_FLOAT (rt_light_reach_static);

	return METRIC_TO_QUAKEUNIT ((reach > 0.0f) ? reach : CVAR_TO_FLOAT (rt_light_reach_dynamic));
}

void RT_LightGridReachAdd (uint64_t uniqueID, float reach)
{
	if (rt_light_reg_mutex != NULL)
		SDL_LockMutex (rt_light_reg_mutex);

	const uint32_t hint = RT_GridUidHint (uniqueID);
	int index = -1;

	if (rt_grid_uid_hint[hint] < rt_grid_reach_count &&
	    rt_grid_reach_uids[rt_grid_uid_hint[hint]] == uniqueID)
	{
		index = rt_grid_uid_hint[hint];
	}
	else
	{
		for (int i = 0; i < rt_grid_reach_count; i++)
		{
			if (rt_grid_reach_uids[i] == uniqueID)
			{
				index = i;
				rt_grid_uid_hint[hint] = (uint16_t)i;
				break;
			}
		}
	}

	if (index < 0)
	{
		if (rt_grid_reach_count >= RT_LIGHT_GRID_MAX_LIGHTS)
		{
			if (rt_light_reg_mutex != NULL)
				SDL_UnlockMutex (rt_light_reg_mutex);
			return;
		}

		rt_grid_uid_hint[hint] = (uint16_t)rt_grid_reach_count;
		index = rt_grid_reach_count++;
		rt_grid_reach_uids[index] = uniqueID;
	}

	rt_grid_reach_values[index] = reach;

	if (rt_light_reg_mutex != NULL)
		SDL_UnlockMutex (rt_light_reg_mutex);
}

void RT_LightGridReachFlush (void)
{
	if (vulkan_globals.instance == NULL)
		return;

	if (CVAR_TO_BOOL (rt_light_grid))
	{
		QrResult r = qrSetLightGridReachOverrides (
			vulkan_globals.instance,
			rt_grid_reach_count > 0 ? rt_grid_reach_uids : NULL,
			rt_grid_reach_count > 0 ? rt_grid_reach_values : NULL,
			(uint32_t)rt_grid_reach_count);
		QR_CHECK (r);
	}
	else
	{
		(void)qrSetLightGridReachOverrides (vulkan_globals.instance, NULL, NULL, 0u);
	}
}

static mleaf_t *RT_ResolveOpenLeaf (const vec3_t origin, qmodel_t *wm)
{
	static const vec3_t probeDirs[6] = {
		{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
	};
	static const float probeDists[3] = {2.0f, 8.0f, 24.0f};

	if (wm == NULL || wm->leafs == NULL)
		return NULL;

	mleaf_t *leaf = Mod_PointInLeaf ((float *)origin, wm);
	if (leaf && leaf != wm->leafs && leaf->contents != CONTENTS_SOLID)
		return leaf;

	for (int d = 0; d < 3; d++)
	{
		for (int i = 0; i < 6; i++)
		{
			vec3_t probe;
			probe[0] = origin[0] + probeDists[d] * probeDirs[i][0];
			probe[1] = origin[1] + probeDists[d] * probeDirs[i][1];
			probe[2] = origin[2] + probeDists[d] * probeDirs[i][2];
			leaf = Mod_PointInLeaf (probe, wm);
			if (leaf && leaf != wm->leafs && leaf->contents != CONTENTS_SOLID)
				return leaf;
		}
	}

	return NULL;
}

#define RT_POINT_CLUSTER_SETS 512
#define RT_POINT_CLUSTER_WAYS 4

typedef struct rt_point_cluster_slot_s
{
	int32_t  cell[3];
	uint32_t cluster;
	qboolean valid;
} rt_point_cluster_slot_t;

typedef struct rt_point_cluster_cache_s
{
	struct rt_point_cluster_cache_s *next;
	rt_point_cluster_slot_t slots[RT_POINT_CLUSTER_SETS][RT_POINT_CLUSTER_WAYS];
	qmodel_t *wm;
	mleaf_t  *leafs;
	int       numleafs;
	int       revision;
	qboolean  valid;
	qboolean  registered;
	uint64_t  hits;
	uint64_t  misses;
	uint64_t  timed_calls;
	double    total_ns;
} rt_point_cluster_cache_t;

static THREAD_LOCAL rt_point_cluster_cache_t rt_point_cluster_cache;
static rt_point_cluster_cache_t *rt_point_cluster_cache_list;
static atomic_uint32_t           rt_point_cluster_cache_spin;

static qboolean rt_point_cluster_cache_enabled = true;

static void RT_PointClusterCacheRegister (rt_point_cluster_cache_t *cache)
{
	uint32_t expected = 0;
	while (!Atomic_CompareExchangeUInt32 (&rt_point_cluster_cache_spin, &expected, 1))
		expected = 0;

	cache->next = rt_point_cluster_cache_list;
	rt_point_cluster_cache_list = cache;

	Atomic_StoreUInt32 (&rt_point_cluster_cache_spin, 0);
}

void RT_PointClusterCacheSetEnabled (qboolean enabled)
{
	rt_point_cluster_cache_enabled = enabled;
}

int RT_ResolvePointClusterUncached (const vec3_t p)
{
	qmodel_t *wm = cl.worldmodel;
	if (wm == NULL || wm->leafs == NULL)
		return 0;

	mleaf_t *leaf = RT_ResolveOpenLeaf (p, wm);

	return leaf ? RT_MapWorldCluster ((int)(leaf - wm->leafs)) : 0;
}

int RT_ResolvePointCluster (const vec3_t p)
{
	const double prof_start = RT_Prof_Begin ();
	qmodel_t *wm = cl.worldmodel;
	rt_point_cluster_cache_t *cache = &rt_point_cluster_cache;
	int cluster;

	if (!cache->registered)
	{
		RT_PointClusterCacheRegister (cache);
		cache->registered = true;
	}

	if (rt_point_cluster_cache_enabled)
	{
		const int elights_rev = (int)Atomic_LoadUInt32 (&rt_elights_revision);
		if (!cache->valid || cache->wm != wm ||
		    cache->leafs != (wm ? wm->leafs : NULL) ||
		    cache->numleafs != (wm ? wm->numleafs : 0) ||
		    cache->revision != elights_rev)
		{
			memset (cache->slots, 0, sizeof (cache->slots));
			cache->valid = true;
			cache->wm = wm;
			cache->leafs = wm ? wm->leafs : NULL;
			cache->numleafs = wm ? wm->numleafs : 0;
			cache->revision = elights_rev;
		}

		const int32_t cx = (int32_t)(p[0] * (1.0f / 16.0f));
		const int32_t cy = (int32_t)(p[1] * (1.0f / 16.0f));
		const int32_t cz = (int32_t)(p[2] * (1.0f / 16.0f));

		const uint32_t hash = ((uint32_t)cx * 73856093u) ^ ((uint32_t)cy * 19349663u) ^ ((uint32_t)cz * 83492791u);
		rt_point_cluster_slot_t *slot = &cache->slots[hash & (RT_POINT_CLUSTER_SETS - 1)][(hash >> 10) & (RT_POINT_CLUSTER_WAYS - 1)];

		if (slot->valid && slot->cell[0] == cx && slot->cell[1] == cy && slot->cell[2] == cz)
		{
			cluster = (int)slot->cluster;
			cache->hits++;
		}
		else
		{
			cluster = RT_ResolvePointClusterUncached (p);

			slot->valid = true;
			slot->cell[0] = cx;
			slot->cell[1] = cy;
			slot->cell[2] = cz;
			slot->cluster = (uint32_t)cluster;

			cache->misses++;
		}
	}
	else
	{
		cluster = RT_ResolvePointClusterUncached (p);
		cache->misses++;
	}


	if (prof_start != 0.0)
	{
		cache->total_ns += (Sys_DoubleTime () - prof_start) * 1e9;
		cache->timed_calls++;
	}

	return cluster;
}

void RT_PointClusterCacheStats (uint64_t *hits, uint64_t *misses, double *totalMs, double *avgNs)
{
	uint64_t hitTotal = 0;
	uint64_t missTotal = 0;
	uint64_t callTotal = 0;
	double   nsTotal = 0.0;

	for (rt_point_cluster_cache_t *cache = rt_point_cluster_cache_list; cache; cache = cache->next)
	{
		hitTotal += cache->hits;
		missTotal += cache->misses;
		callTotal += cache->timed_calls;
		nsTotal += cache->total_ns;
	}

	if (hits)
		*hits = hitTotal;
	if (misses)
		*misses = missTotal;
	if (totalMs)
		*totalMs = nsTotal * 1e-6;
	if (avgNs)
		*avgNs = callTotal ? nsTotal / (double)callTotal : 0.0;
}

// While a light-report dump is being written this points at the open log file; every
// report line is mirrored there so the dump and the console readout are identical.
FILE *rt_light_report_file = NULL;

void RT_LightReportPrint (const char *fmt, ...)
{
	va_list argptr;
	char    msg[2048];

	va_start (argptr, fmt);
	q_vsnprintf (msg, sizeof (msg), fmt, argptr);
	va_end (argptr);

	Con_Printf ("%s", msg);

	if (rt_light_report_file)
		fputs (msg, rt_light_report_file);
}

void RT_LightReportDumpHeader (FILE *f)
{
	char line[1024];

	if (f == NULL)
		return;

	q_snprintf (line, sizeof (line),
		"# viewpos (%.0f %.0f %.0f) (%.0f %.0f %.0f) | engine %.2f | frame %i\n",
		r_refdef.vieworg[0], r_refdef.vieworg[1], r_refdef.vieworg[2],
		cl.viewangles[0], cl.viewangles[1], cl.viewangles[2],
		ENGINE_VERSION, host_framecount);
	fputs (line, f);

	q_snprintf (line, sizeof (line),
		"# cvars rt_dtal_groups=%s rt_dtal_spacing=%s rt_dtal_maxgroups=%s "
		"rt_light_reach_static=%s rt_light_reach_dynamic=%s rt_denoiser=%s rt_restir=%s "
		"rt_antifirefly=%s rt_nee_samples=%s\n",
		Cvar_VariableString ("rt_dtal_groups"),
		Cvar_VariableString ("rt_dtal_spacing"),
		Cvar_VariableString ("rt_dtal_maxgroups"),
		Cvar_VariableString ("rt_light_reach_static"),
		Cvar_VariableString ("rt_light_reach_dynamic"),
		Cvar_VariableString ("rt_denoiser"),
		Cvar_VariableString ("rt_restir"),
		Cvar_VariableString ("rt_antifirefly"),
		Cvar_VariableString ("rt_nee_samples"));
	fputs (line, f);
}

static void RT_LightGridDumpCell (uint32_t requestedCell)
{
	uint64_t uids[128];
	uint32_t count = 0;

	if (qrGetLightGridList (vulkan_globals.instance, requestedCell, uids,
	                        (uint32_t)countof (uids), &count) != QR_SUCCESS)
	{
		RT_LightReportPrint ("  cell %u: the renderer did not return the list\n", requestedCell);
		return;
	}

	RT_LightReportPrint ("  cell %u ids %u:", requestedCell, count);
	for (uint32_t i = 0; i < count; i++)
		RT_LightReportPrint (" %llu", (unsigned long long)uids[i]);
	RT_LightReportPrint ("\n");
}

void RT_LightGridReport_f (void)
{
	QrLightGridStats st;
	const int        requestedCell = (Cmd_Argc () > 1) ? atoi (Cmd_Argv (1)) : -1;

	if (qrGetLightGridStats (vulkan_globals.instance, &st) != QR_SUCCESS)
	{
		RT_LightReportPrint ("rt_light_grid_report: the renderer did not return the grid\n");
		return;
	}

	RT_LightReportPrint ("light grid: enabled %u, sources %u, cells %u (%u cascades), occupied %u, "
	            "ids %u, cells_tail %u, tail_ids %u, dropped %u, candidates p50 %u p95 %u max %u, "
	            "build %.2f ms\n",
	            st.enabled, st.sources, st.cells, st.cascades, st.occupiedCells,
	            st.fastEntries, st.cellsWithTail, st.tailEntries, st.tailDropped,
	            st.candidateMedian, st.candidateP95, st.candidateMax, st.buildMs);
	RT_LightReportPrint ("  cell sizes:");

	for (uint32_t c = 0; c < st.cascades; c++)
		RT_LightReportPrint (" %.2f", st.cellSize[c]);
	RT_LightReportPrint ("\n");

	for (uint32_t c = 0; c < st.cascades; c++)
		RT_LightReportPrint ("  cascade %u origin %.2f %.2f %.2f\n", c,
		            st.origin[c].data[0], st.origin[c].data[1], st.origin[c].data[2]);

	if (requestedCell >= 0)
		RT_LightGridDumpCell ((uint32_t)requestedCell);

	QrIdTech8GpuTimings timings = {0};
	if (qrGetIdTech8GpuTimings (vulkan_globals.instance, &timings) == QR_SUCCESS)
	{
		RT_LightReportPrint ("idtech8 gpu: valid=%u async=%u fb_vram=%.1f MiB frame=%.2f grid=%.2f "
		            "lv=%.2f+%.2f+%.2f wrc=%.2f fg=%.2f+%.2f+%.2f spec=%.2f+%.2f+%.2f "
		            "ssdo=%.2f+%.2f froxels=%.2f direct=%.2f compose=%.2f ms\n",
		            timings.valid, timings.asyncComputeActive,
		            (double)timings.framebufferAllocatedBytes / (1024.0 * 1024.0),
		            timings.frameTotalMs, timings.lightGridMs,
		            timings.lightVolumeTraceMs, timings.lightVolumeShadeMs, timings.lightVolumeIntegrateMs,
		            timings.wrcWarmupMs,
		            timings.finalGatherMs, timings.giDenoiseMs, timings.giUpscaleMs,
		            timings.indSpecHiZMs, timings.indSpecTraceMs, timings.indSpecUpscaleMs,
		            timings.ssdoTraceMs, timings.ssdoDenoiseMs,
		            timings.froxelsMs, timings.directRestirMs, timings.streamlinedComposeMs);
	}
}
