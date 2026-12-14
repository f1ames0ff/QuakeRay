/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2007-2008 Kristian Duske
Copyright (C) 2010-2014 QuakeSpasm developers
Copyright (C) 2016 Axel Gneiting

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
// r_world.c: world model rendering

#include "quakedef.h"
#include "rt_brush_transform_cache.h"
#include "atomics.h"
#include "../shared/rt_frame_policy.h"
#include "rt_dtal_debug.h"
#include "rt_dtal_groups.h"
#include "rt_dtal_lod.h"
#include "rt_lights.h"
#include "rt_light_volume_local.h"
#include "rt_phase12_helpers.h"
#include "gl_heap.h"

extern cvar_t r_oldskyleaf;
extern cvar_t r_showtris;
extern cvar_t gl_zfix;

extern cvar_t rt_brush_metal;
extern cvar_t rt_brush_rough;
extern cvar_t rt_enable_pvs;
extern cvar_t rt_reflrefr_depth;
extern cvar_t rt_teleport_portals;
extern cvar_t rt_emis_light_intensity;
extern cvar_t rt_light_styles;
extern cvar_t rt_light_styles_reach;
extern cvar_t rt_wmodel_lights_batch;
extern cvar_t rt_model_lights;
extern cvar_t rt_level_lights;
extern cvar_t rt_level_light_maxpolys;
extern cvar_t rt_level_light_models;
extern cvar_t rt_dtal_model_maxpolys;
extern cvar_t rt_dtal_model_budget;
extern cvar_t rt_dtal_model_minarea;
extern cvar_t rt_dtal_minarea;
extern cvar_t rt_dtal_proxy;
extern cvar_t rt_dtal_proxy_minarea;
extern cvar_t rt_dtal_proxy_model_minarea;
extern cvar_t rt_dtal_maxpolys;
extern cvar_t rt_dtal_clearance;
extern cvar_t rt_dtal_groups;
extern cvar_t rt_dtal_spacing;
extern cvar_t rt_dtal_maxgroups;
extern cvar_t rt_dtal_lod;
extern cvar_t rt_dtal_lod_start;
extern cvar_t rt_dtal_lod_screen;
extern cvar_t rt_dtal_lod_maxbands;
extern cvar_t rt_dtal_lod_offscreen;
extern cvar_t rt_dtal_lod_hysteresis;
extern cvar_t rt_dtal_lod_dwell;
extern cvar_t rt_dtal_lod_interval;
extern cvar_t rt_world_batch_merge;
extern cvar_t rt_brush_persistent;

extern atomic_uint32_t rt_require_static_submit;
extern atomic_uint32_t rt_require_world_light_recollect;
extern cvar_t rt_truelight;
extern cvar_t rt_materials_only;
extern cvar_t rt_dtal_debug;
extern cvar_t rt_light_report_filter;
extern cvar_t rt_worldcensus;
extern cvar_t rt_worldclusters_grid;
extern cvar_t rt_particle_volume;
extern cvar_t rt_particle_volume_check;

cvar_t r_parallelmark = {"r_parallelmark", "1", CVAR_NONE};

byte *SV_FatPVS (vec3_t org, qmodel_t *worldmodel);

extern QrVertex *rtallbrushvertices;

#define MAX_WORLDLIGHTS_COUNT 8192

/* Polygons are emitted per texture repetition over the glow extents (see RT_AddEmissiveLight),
   so a face contributes as many lights as it has repetitions of the glow. This is not a
   fidelity limit but a hang guard: texture coordinates of a badly scaled surface can span
   hundreds of repetitions, and every one of them would cost a clip, a light and a cluster
   registry slot. Faces above it keep the whole-surface light. */
#define RT_MAX_EMISSIVE_POLYS_PER_FACE 64

/* A masked light has to keep the surface's own polygons, so a face with more corners than a light
   carries is cut into convex pieces instead of being replaced by a square (see RT_SplitUvPolygon).
   RT_MAX_UV_SPLIT_VERTS is how many corners a face may have and still be cut, and
   RT_UV_SPLIT_PIECE_VERTS how many corners each piece takes: six at a time leaves a convex
   remainder, so the largest accepted face comes apart in exactly the sixteen pieces
   RT_MAX_UV_SPLIT_PIECES allows, which is also what bounds the lights one face can add. A face
   past the split keeps the square, and its emission is then the mean of its mask. */
#define RT_MAX_UV_SPLIT_VERTS   68
#define RT_UV_SPLIT_PIECE_VERTS 6
#define RT_MAX_UV_SPLIT_PIECES  16

/* DTAL: the textured area lights an alias model builds from the triangles of its pose. The uv of
   a model and the glow extents of a skin frame do not move with the pose, so the pieces of a
   frame are collected once and cached per model (RT_AddAliasEmissiveLights): RT_DTAL_MAX_PIECES
   is how many ranked pieces one frame holds, and also the ceiling of rt_dtal_model_maxpolys, while
   RT_DTAL_CACHE_ENTRIES is how many skin frames a model keeps. The piece count is what the
   collection was made to save, and the entry count is a compromise: four covers the skins and
   animated skin groups the shipped models draw, and a model with more distinct frames than that
   rebuilds on the miss -- which costs the walk again, but never more than the walk alone. The
   cache is ~14 KB per alias model (4 entries of 32 pieces), paid once at model load. */
#define RT_DTAL_MAX_PIECES    32
#define RT_DTAL_CACHE_ENTRIES 4

static QrTexturedAreaLightUploadInfo rt_wldlights_emissive[MAX_WORLDLIGHTS_COUNT];
static int                           rt_wldlights_emissive_count = 0;

/* The map's small emitters, merged into one synthesized dlight each: a stored emitter is
   re-emitted every frame the way the per-piece world lights are, so the proxy keeps its
   identity while its surface stays put. See RT_EmitEmissiveProxyLight. */
#define RT_WLDPROXY_MAX 1024

static rt_emitter_light_t rt_wldlights_proxy[RT_WLDPROXY_MAX];
static int                rt_wldlights_proxy_count = 0;
static int                rt_wldlights_proxy_world_count = 0;
static const msurface_t  *rt_wldlights_proxy_surf[RT_WLDPROXY_MAX];
static vec3_t             rt_wldlights_proxy_color[RT_WLDPROXY_MAX];
static byte               rt_wldlights_proxy_style_accepted[RT_WLDPROXY_MAX][MAXLIGHTMAPS];

static const msurface_t *rt_wldlights_emissive_surf[MAX_WORLDLIGHTS_COUNT];
static gltexture_t      *rt_wldlights_emissive_tex[MAX_WORLDLIGHTS_COUNT];

/* The map's lights as handed to the renderer, and the center each one is placed by. */
static QrTexturedAreaLightUploadInfo rt_wldlights_emissive_upload[MAX_WORLDLIGHTS_COUNT];
static vec3_t                        rt_wldlights_emissive_center[MAX_WORLDLIGHTS_COUNT];
static int                           rt_wldlights_dynamic_idx[MAX_WORLDLIGHTS_COUNT];
static int                           rt_wldlights_dynamic_count = 0;
static qboolean                      rt_wldlights_upload_baked = false;
static float                         rt_wldlights_baked_emis_intensity = -1.0f;
static float                         rt_wldlights_baked_global_mult = -1.0f;
static float                         rt_wldlights_baked_brightness = -1.0f;
static qboolean                      rt_wldlights_baked_light_styles = false;
static vec3_t                        rt_wldlights_baked_light_color = { -1.0f, -1.0f, -1.0f };

/* Whether a style of a stored light is accepted by the reach test of RT_SurfaceLightStyleScale.
   The answer only changes with the light list itself or with the reach cvar, never per frame:
   the elight table is filled at map load and is not touched again. */
static byte     rt_wldlights_style_accepted[MAX_WORLDLIGHTS_COUNT][MAXLIGHTMAPS];
static qboolean rt_wldlights_style_accepted_dirty = true;
static float    rt_wldlights_style_accepted_reach = 0.0f;

typedef struct rt_emis_stats_s
{
	atomic_uint32_t surfaces;
	atomic_uint32_t no_material;
	atomic_uint32_t no_color;
	atomic_uint32_t style_off;
	atomic_uint32_t degenerate;
	atomic_uint32_t frame_off;
	atomic_uint32_t static_queued;
	atomic_uint32_t static_dropped;
	atomic_uint32_t proxy_dropped;
	atomic_uint32_t projector;
	atomic_uint32_t dynamic;
	atomic_uint32_t glow_lights;
	atomic_uint32_t glow_faces;
	atomic_uint32_t glow_no_support;
	atomic_uint32_t glow_fallback;
	atomic_uint32_t too_small;
	atomic_uint32_t poly_capped;
	atomic_uint32_t buried;
	atomic_uint32_t model_lights;
	atomic_uint32_t model_capped;
	atomic_uint32_t model_small;
	atomic_uint32_t proxy;
	atomic_uint32_t proxy_model;
} rt_emis_stats_t;

static rt_emis_stats_t rt_emis_stats;

/* Alias-model lights uploaded so far in this frame, counted with atomics because the entity
   passes that call RT_AddAliasEmissiveLights run in parallel. It is reset by
   RT_UploadAllWorldModelLights, which runs once per frame after every draw has uploaded. */
static atomic_uint32_t rt_modellights_frame_count;

#define RT_EMIS_SKIP_NAMES 8
static char rt_emis_skip_texture[RT_EMIS_SKIP_NAMES][32];
static char rt_emis_skip_reason[RT_EMIS_SKIP_NAMES][24];
static int  rt_emis_skip_count[RT_EMIS_SKIP_NAMES];
static int  rt_emis_skip_num;
static atomic_uint32_t rt_emis_skip_spin;

static void RT_EmisSkipLock (void)
{
	uint32_t expected = 0;
	while (!Atomic_CompareExchangeUInt32 (&rt_emis_skip_spin, &expected, 1))
		expected = 0;
}

static void RT_EmisSkipUnlock (void)
{
	Atomic_StoreUInt32 (&rt_emis_skip_spin, 0);
}

static void RT_EmisNoteSkip (const char *texture, const char *reason)
{
	RT_EmisSkipLock ();

	for (int i = 0; i < rt_emis_skip_num; i++)
	{
		if (!strcmp (rt_emis_skip_texture[i], texture) && !strcmp (rt_emis_skip_reason[i], reason))
		{
			rt_emis_skip_count[i]++;
			RT_EmisSkipUnlock ();
			return;
		}
	}

	if (rt_emis_skip_num < RT_EMIS_SKIP_NAMES)
	{
		q_snprintf (rt_emis_skip_texture[rt_emis_skip_num], sizeof (rt_emis_skip_texture[0]), "%s", texture);
		q_snprintf (rt_emis_skip_reason[rt_emis_skip_num], sizeof (rt_emis_skip_reason[0]), "%s", reason);
		rt_emis_skip_count[rt_emis_skip_num] = 1;
		rt_emis_skip_num++;
	}

	RT_EmisSkipUnlock ();
}

#define RT_EMIS_WATCH_MAX 16
typedef struct rt_emis_watch_s
{
	char name[32];
	atomic_uint32_t surfaces;
	atomic_uint32_t lights;
	atomic_uint32_t no_material;
	atomic_uint32_t no_color;
	atomic_uint32_t style_off;
	atomic_uint32_t degenerate;
	atomic_uint32_t frame_off;
	int  hist_frames;
	int  hist_lit;
	int  hist_dark;
	int  hist_style_off;
	int  hist_frame_off;
	int  hist_min_lights;
	int  hist_max_lights;
	float min_style_scale;
	int   style_count;
	byte  styles[MAXLIGHTMAPS];
} rt_emis_watch_t;

static rt_emis_watch_t rt_emis_watch[RT_EMIS_WATCH_MAX];
static int             rt_emis_watch_num;
static char            rt_emis_watch_filter[64];

static rt_emis_watch_t *RT_EmisWatch (const char *texture)
{
	const char      *filter = rt_light_report_filter.string;
	rt_emis_watch_t *result = NULL;

	if (!filter[0] || !texture)
		return NULL;

	RT_EmisSkipLock ();

	if (strcmp (filter, rt_emis_watch_filter))
	{
		memset (rt_emis_watch, 0, sizeof (rt_emis_watch));
		rt_emis_watch_num = 0;
		q_snprintf (rt_emis_watch_filter, sizeof (rt_emis_watch_filter), "%s", filter);
	}

	if (strstr (texture, filter))
	{
		for (int i = 0; i < rt_emis_watch_num; i++)
		{
			if (!strcmp (rt_emis_watch[i].name, texture))
			{
				result = &rt_emis_watch[i];
				break;
			}
		}

		if (result == NULL && rt_emis_watch_num < RT_EMIS_WATCH_MAX)
		{
			rt_emis_watch_t *watch = &rt_emis_watch[rt_emis_watch_num++];
			memset (watch, 0, sizeof (*watch));
			watch->hist_min_lights = 0x7FFFFFFF;
			watch->min_style_scale = 1.0f;
			q_snprintf (watch->name, sizeof (watch->name), "%s", texture);
			result = watch;
		}
	}

	RT_EmisSkipUnlock ();

	return result;
}

static void RT_EmisWatchFrameEnd (void)
{
	for (int i = 0; i < rt_emis_watch_num; i++)
	{
		rt_emis_watch_t *w = &rt_emis_watch[i];
		const uint32_t   surfaces = Atomic_LoadUInt32 (&w->surfaces);
		const uint32_t   lights = Atomic_LoadUInt32 (&w->lights);
		const uint32_t   style_off = Atomic_LoadUInt32 (&w->style_off);
		const uint32_t   frame_off = Atomic_LoadUInt32 (&w->frame_off);

		if (surfaces > 0)
		{
			w->hist_frames++;
			/* A frame that carries no light of its own is a dark frame: the surface is still
			   there and still visible, it just does not glow on that frame. Counting it as lit
			   would hide the blinks of a lamp behind a steady "lit" history. */
			if (lights > 0 && frame_off == 0)
				w->hist_lit++;
			else
				w->hist_dark++;
			if (style_off > 0)
				w->hist_style_off++;
			if (frame_off > 0)
				w->hist_frame_off++;
			if ((int) lights < w->hist_min_lights)
				w->hist_min_lights = (int) lights;
			if ((int) lights > w->hist_max_lights)
				w->hist_max_lights = (int) lights;
		}

		Atomic_StoreUInt32 (&w->surfaces, 0);
		Atomic_StoreUInt32 (&w->lights, 0);
		Atomic_StoreUInt32 (&w->no_material, 0);
		Atomic_StoreUInt32 (&w->no_color, 0);
		Atomic_StoreUInt32 (&w->style_off, 0);
		Atomic_StoreUInt32 (&w->degenerate, 0);
		Atomic_StoreUInt32 (&w->frame_off, 0);
		w->min_style_scale = 1.0f;
		w->style_count = 0;
	}
}


/*
===============
mark_surfaces_state_t
===============
*/
typedef struct
{
	byte *vis;
} mark_surfaces_state_t;
static mark_surfaces_state_t mark_surfaces_state;

//==============================================================================
//
// SETUP CHAINS
//
//==============================================================================

/*
================
R_ClearTextureChains -- ericw

clears texture chains for all textures used by the given model, and also
clears the lightmap chains
================
*/
void R_ClearTextureChains (qmodel_t *mod, texchain_t chain)
{
	int i;

	// set all chains to null
	for (i = 0; i < mod->numtextures; i++)
	{
		if (mod->textures[i])
		{
			mod->textures[i]->texturechains[chain] = NULL;
			mod->textures[i]->chain_size[chain] = 0;
		}
	}
}

/*
================
R_ChainSurface -- ericw -- adds the given surface to its texture chain
================
*/
void R_ChainSurface (msurface_t *surf, texchain_t chain)
{
	surf->texturechains[chain] = surf->texinfo->texture->texturechains[chain];
	surf->texinfo->texture->texturechains[chain] = surf;
	surf->texinfo->texture->chain_size[chain] += 1;
}

/*
================
R_BackFaceCull -- johnfitz -- returns true if the surface is facing away from vieworg
================
*/
static inline qboolean R_BackFaceCull (msurface_t *surf)
{
	double dot;

	if (surf->plane->type < 3)
		dot = r_refdef.vieworg[surf->plane->type] - surf->plane->dist;
	else
		dot = DotProduct (r_refdef.vieworg, surf->plane->normal) - surf->plane->dist;

	if ((dot < 0) ^ !!(surf->flags & SURF_PLANEBACK))
		return true;

	return false;
}


#define RT_MARK_CHUNKS 64

static uint32_t  rt_mark_numtextures;
static uint32_t *rt_mark_tex_start;
static uint32_t *rt_mark_tex_surfaces;
static uint32_t *rt_mark_tex_polys;
static qboolean  rt_mark_parallel_built;
static qboolean  rt_mark_parallel_frame;
static uint32_t *rt_chain_textures;
static uint8_t  *rt_chain_consumed;
static uint32_t  rt_chain_count;
static qboolean  rt_chain_full_frame = true;

static int RT_MarkChunkFirstLeaf (int chunk, int numleafs)
{
	return (int)((int64_t)chunk * numleafs / RT_MARK_CHUNKS);
}

static void RT_MarkParallel_Free (void)
{
	if (rt_mark_tex_start)
		Mem_Free (rt_mark_tex_start);
	if (rt_mark_tex_surfaces)
		Mem_Free (rt_mark_tex_surfaces);
	if (rt_mark_tex_polys)
		Mem_Free (rt_mark_tex_polys);
	if (rt_chain_textures)
		Mem_Free (rt_chain_textures);
	if (rt_chain_consumed)
		Mem_Free (rt_chain_consumed);

	rt_mark_tex_start = NULL;
	rt_mark_tex_surfaces = NULL;
	rt_mark_tex_polys = NULL;
	rt_chain_textures = NULL;
	rt_chain_consumed = NULL;
	rt_chain_count = 0;
	rt_chain_full_frame = true;
	rt_mark_numtextures = 0;
	rt_mark_parallel_built = false;
}

static qboolean RT_IsStaticWorldWarpSurface (const msurface_t *surf, const texture_t *tex)
{
	if (surf == NULL || tex == NULL)
		return false;
	if (!(surf->flags & SURF_DRAWTURB))
		return false;
	if (surf->flags & SURF_DRAWTELE)
		return false;
	if (tex->anim_total != 0)
		return false;
	return (surf->flags & (SURF_DRAWWATER | SURF_DRAWSLIME | SURF_DRAWLAVA)) != 0;
}

static void RT_MarkConsumedSurfaceTexture (const msurface_t *surf, byte *consumed, int numtextures)
{
	if (!(surf->flags & (SURF_DRAWSKY | SURF_DRAWTURB)))
		return;

	const texture_t *tex = surf->texinfo->texture;
	if (RT_IsStaticWorldWarpSurface (surf, tex))
		return;

	if (tex && tex->rt_chain_index >= 0 && tex->rt_chain_index < numtextures)
		consumed[tex->rt_chain_index] = 1;
}

void RT_MarkParallel_NewMap (void)
{
	RT_MarkParallel_Free ();

	const int numtextures = cl.worldmodel ? cl.worldmodel->numtextures : 0;
	const int numsurfaces = cl.worldmodel ? cl.worldmodel->numsurfaces : 0;

	if (numtextures <= 0 || numsurfaces <= 0)
		return;

	rt_chain_consumed = Mem_Alloc ((size_t)numtextures);
	memset (rt_chain_consumed, 0, (size_t)numtextures);

	for (int i = 0; i < numsurfaces; ++i)
		RT_MarkConsumedSurfaceTexture (&cl.worldmodel->surfaces[i], rt_chain_consumed, numtextures);

	for (int t = 0; t < numtextures; ++t)
		if (cl.worldmodel->textures[t] && cl.worldmodel->textures[t]->anim_total)
			rt_chain_consumed[t] = 1;

	rt_chain_count = 0;
	for (int t = 0; t < numtextures; ++t)
		if (rt_chain_consumed[t])
			++rt_chain_count;

	if (rt_chain_count > 0)
	{
		rt_chain_textures = Mem_Alloc ((size_t)rt_chain_count * sizeof (uint32_t));

		uint32_t cursor = 0;
		for (int t = 0; t < numtextures; ++t)
			if (rt_chain_consumed[t])
				rt_chain_textures[cursor++] = (uint32_t)t;
	}

	rt_mark_numtextures = (uint32_t)numtextures;
	rt_mark_tex_start = Mem_Alloc ((size_t)(numtextures + 1) * sizeof (uint32_t));
	rt_mark_tex_surfaces = Mem_Alloc ((size_t)numsurfaces * sizeof (uint32_t));
	rt_mark_tex_polys = Mem_Alloc ((size_t)numtextures * sizeof (uint32_t));

	uint32_t *cursor = Mem_Alloc ((size_t)(numtextures + 1) * sizeof (uint32_t));
	uint32_t  placed = 0;

	for (int i = 0; i < numsurfaces; ++i)
	{
		const texture_t *tex = cl.worldmodel->surfaces[i].texinfo->texture;
		const int        t = tex ? tex->rt_chain_index : -1;

		if (t >= 0 && t < numtextures)
			++rt_mark_tex_start[t + 1];
	}

	for (int t = 0; t < numtextures; ++t)
		rt_mark_tex_start[t + 1] += rt_mark_tex_start[t];

	for (int t = 0; t <= numtextures; ++t)
		cursor[t] = rt_mark_tex_start[t];

	for (int i = 0; i < numsurfaces; ++i)
	{
		const texture_t *tex = cl.worldmodel->surfaces[i].texinfo->texture;
		const int        t = tex ? tex->rt_chain_index : -1;

		if (t >= 0 && t < numtextures)
		{
			rt_mark_tex_surfaces[cursor[t]++] = (uint32_t)i;
			++placed;
		}
	}

	Mem_Free (cursor);

	if (placed != (uint32_t)numsurfaces)
	{
		Con_DWarning ("r_parallelmark: %u of %d surfaces have no texture index, falling back to the serial marker\n", placed, numsurfaces);
		RT_MarkParallel_Free ();
		return;
	}

	rt_mark_parallel_built = true;
}

static void R_MarkLeafsChunked (int index, void *unused)
{
	double prof_start = RT_Prof_Begin ();

	const int        numleafs = cl.worldmodel->numleafs;
	const int        lo = RT_MarkChunkFirstLeaf (index, numleafs);
	const int        hi = RT_MarkChunkFirstLeaf (index + 1, numleafs);
	const qboolean   use_pvs = CVAR_TO_BOOL (rt_enable_pvs);
	const qboolean   oldskyleaf = r_oldskyleaf.value != 0.0f;
	const uint32_t  *vis = (const uint32_t *)mark_surfaces_state.vis;
	atomic_uint32_t *surfvis = (atomic_uint32_t *)cl.worldmodel->surfvis;
	unsigned int     run_word = 0;
	uint32_t         run_bits = 0;

	for (int i = lo; i < hi; ++i)
	{
		mleaf_t *leaf = &cl.worldmodel->leafs[1 + i];

		if (use_pvs)
		{
			if (!(vis[i / 32] & (1u << (i % 32))))
				continue;

			if (R_CullBox (leaf->minmaxs, leaf->minmaxs + 3))
				continue;
		}

		if (!oldskyleaf && leaf->contents == CONTENTS_SKY)
			continue;

		for (int j = 0; j < leaf->nummarksurfaces; ++j)
		{
			const unsigned int surf_index = (unsigned int)leaf->firstmarksurface[j];
			const unsigned int word = surf_index >> 5;

			if (word != run_word)
			{
				if (run_bits != 0)
					Atomic_OrUInt32 (&surfvis[run_word], run_bits);
				run_word = word;
				run_bits = 0;
			}

			run_bits |= 1u << (surf_index & 31);
		}
	}

	if (run_bits != 0)
		Atomic_OrUInt32 (&surfvis[run_word], run_bits);

	RT_Prof_End (RT_PROF_MARK, prof_start);
}

static void R_StoreMarkedEFrags (void *unused)
{
	double prof_start = RT_Prof_Begin ();

	const int       numleafs = cl.worldmodel->numleafs;
	const qboolean  use_pvs = CVAR_TO_BOOL (rt_enable_pvs);
	const uint32_t *vis = (const uint32_t *)mark_surfaces_state.vis;

	for (int i = 0; i < numleafs; ++i)
	{
		mleaf_t *leaf = &cl.worldmodel->leafs[1 + i];

		if (use_pvs)
		{
			if (!(vis[i / 32] & (1u << (i % 32))))
				continue;

			if (R_CullBox (leaf->minmaxs, leaf->minmaxs + 3))
				continue;
		}

		if (leaf->efrags)
			R_StoreEfrags (&leaf->efrags);
	}

	RT_Prof_End (RT_PROF_EFRAGS, prof_start);
}

static void R_ChainTextureSlice (int index, void *unused)
{
	double prof_start = RT_Prof_Begin ();

	const uint32_t chain_count = rt_chain_full_frame ? rt_mark_numtextures : rt_chain_count;

	if ((uint32_t)index < chain_count)
	{
		const uint32_t  tindex = rt_chain_full_frame ? (uint32_t)index : rt_chain_textures[index];
		const qboolean  use_pvs = CVAR_TO_BOOL (rt_enable_pvs);
		const byte     *surfvis = (const byte *)cl.worldmodel->surfvis;
		uint32_t        polys = 0;

		for (uint32_t k = rt_mark_tex_start[tindex]; k < rt_mark_tex_start[tindex + 1]; ++k)
		{
			const unsigned int surf_index = rt_mark_tex_surfaces[k];
			const byte         bit = (byte)(1u << (surf_index & 7));

			if (!(surfvis[surf_index >> 3] & bit))
				continue;

			if (use_pvs && R_BackFaceCull (&cl.worldmodel->surfaces[surf_index]))
				continue;

			++polys;
			R_ChainSurface (&cl.worldmodel->surfaces[surf_index], chain_world);
		}

		rt_mark_tex_polys[tindex] = polys;
	}

	RT_Prof_End (RT_PROF_CHAIN, prof_start);
}

static void R_ChainTexturesFinish (void *unused)
{
	uint32_t polys = 0;

	if (rt_chain_full_frame)
	{
		for (uint32_t t = 0; t < rt_mark_numtextures; ++t)
			polys += rt_mark_tex_polys[t];
	}
	else
	{
		for (uint32_t i = 0; i < rt_chain_count; ++i)
			polys += rt_mark_tex_polys[rt_chain_textures[i]];
	}

	Atomic_AddUInt32 (&rs_brushpolys, polys);
}

/*
===============
R_MarkVisSurfaces
===============
*/
static void R_MarkVisSurfaces (void *unused)
{
	double prof_start = RT_Prof_Begin ();

	int         i, j;
	msurface_t *surf;
	mleaf_t    *leaf;
	uint32_t    brushpolys = 0;
	uint32_t   *vis = (uint32_t *)mark_surfaces_state.vis;

	leaf = &cl.worldmodel->leafs[1];
	for (i = 0; i < cl.worldmodel->numleafs; i++, leaf++)
	{
        if (CVAR_TO_BOOL (rt_enable_pvs))
        {
		    if (!(vis[i / 32] & 1u << i % 32))
                continue;

            if (R_CullBox (leaf->minmaxs, leaf->minmaxs + 3))
                continue;
        }

        if (r_oldskyleaf.value || leaf->contents != CONTENTS_SKY)
        {
            for (j = 0; j < leaf->nummarksurfaces; j++)
            {
                surf = &cl.worldmodel->surfaces[leaf->firstmarksurface[j]];

                if (surf->visframe == r_visframecount)
                    continue;

                surf->visframe = r_visframecount;

                if (CVAR_TO_BOOL (rt_enable_pvs))
                {		    
                    if (R_BackFaceCull (surf))
                        continue;
                }

                if (!rt_chain_full_frame)
                {
                    const int tindex = surf->texinfo->texture ? surf->texinfo->texture->rt_chain_index : -1;

                    if (tindex < 0 || tindex >= (int)rt_mark_numtextures || !rt_chain_consumed[tindex])
                        continue;
                }

                ++brushpolys;
                R_ChainSurface (surf, chain_world);
            }
        }

        // add static models
        if (leaf->efrags)
            R_StoreEfrags (&leaf->efrags);
    }

	Atomic_AddUInt32 (&rs_brushpolys, brushpolys); // count wpolys here

	RT_Prof_End (RT_PROF_MARK, prof_start);
}

qboolean RT_ChainFullFrame (void)
{
	return rt_chain_full_frame;
}

/*
===============
R_MarkSurfacesPrepare
===============
*/
static void R_MarkSurfacesPrepare (void *unused)
{
	int      i;
	qboolean nearwaterportal;
	int      numleafs = cl.worldmodel->numleafs;

	// check this leaf for water portals
	// TODO: loop through all water surfs and use distance to leaf cullbox
	nearwaterportal = false;
	for (i = 0; i < r_viewleaf->nummarksurfaces; i++)
		if (cl.worldmodel->surfaces[r_viewleaf->firstmarksurface[i]].flags & SURF_DRAWTURB)
			nearwaterportal = true;

	// choose vis data
	if (!CVAR_TO_BOOL (rt_enable_pvs) || r_viewleaf->contents == CONTENTS_SOLID || r_viewleaf->contents == CONTENTS_SKY)
		mark_surfaces_state.vis = Mod_NoVisPVS (cl.worldmodel);
	else if (nearwaterportal)
		mark_surfaces_state.vis = SV_FatPVS (r_origin, cl.worldmodel);
	else
		mark_surfaces_state.vis = Mod_LeafPVS (r_viewleaf, cl.worldmodel);

	uint32_t *vis = (uint32_t *)mark_surfaces_state.vis;
	if ((numleafs % 32) != 0)
		vis[numleafs / 32] &= (1u << (numleafs % 32)) - 1;

	r_visframecount++;

	R_ClearTextureChains (cl.worldmodel, chain_world);

	if (rt_mark_parallel_frame && rt_mark_parallel_built)
		memset (cl.worldmodel->surfvis, 0, (cl.worldmodel->numsurfaces + 31) / 8);
}

/*
===============
R_MarkSurfaces -- johnfitz -- mark surfaces based on PVS and rebuild texture chains
===============
*/
void R_MarkSurfaces (task_handle_t before_mark, task_handle_t *store_efrags, task_handle_t *cull_surfaces, task_handle_t *chain_surfaces)
{
	const qboolean full_chains = rt_chain_consumed == NULL || Atomic_LoadUInt32 (&rt_require_static_submit) != 0 ||
	                             Atomic_LoadUInt32 (&rt_require_world_light_recollect) != 0 || r_showtris.value != 0.0f;
	rt_chain_full_frame = full_chains;

	{
		const qboolean parallel_mark = (r_parallelmark.value != 0.0f) && rt_mark_parallel_built;
		rt_mark_parallel_frame = parallel_mark;

		task_handle_t prepare_mark = Task_AllocateAndAssignFunc (R_MarkSurfacesPrepare, NULL, 0);
		Task_AddDependency (before_mark, prepare_mark);
		Task_Submit (prepare_mark);

		if (parallel_mark)
		{
			task_handle_t mark_leafs = Task_AllocateAndAssignIndexedFunc (R_MarkLeafsChunked, RT_MARK_CHUNKS, NULL, 0);
			Task_AddDependency (prepare_mark, mark_leafs);

			*store_efrags = Task_AllocateAndAssignFunc (R_StoreMarkedEFrags, NULL, 0);
			Task_AddDependency (mark_leafs, *store_efrags);

			const uint32_t chain_slice_count = full_chains ? rt_mark_numtextures : rt_chain_count;
			task_handle_t chain_slices = Task_AllocateAndAssignIndexedFunc (R_ChainTextureSlice, chain_slice_count > 0 ? chain_slice_count : 1, NULL, 0);
			Task_AddDependency (mark_leafs, chain_slices);

			*chain_surfaces = Task_AllocateAndAssignFunc (R_ChainTexturesFinish, NULL, 0);
			Task_AddDependency (chain_slices, *chain_surfaces);
			Task_Submit (chain_slices);

			*cull_surfaces = mark_leafs;
		}
		else
		{
			task_handle_t mark_surfaces = Task_AllocateAndAssignFunc (R_MarkVisSurfaces, NULL, 0);
			Task_AddDependency (prepare_mark, mark_surfaces);
			*store_efrags = mark_surfaces;
			*chain_surfaces = mark_surfaces;
			*cull_surfaces = mark_surfaces;
		}
	}
}

//==============================================================================
//
// VBO SUPPORT
//
//==============================================================================

static void RT_ClearBatch (cb_context_t *cbx)
{
	cbx->batch_verts_count = 0;
	cbx->batch_indices_count = 0;
	cbx->batch_emission_ray_only = false;
}

QrTransform RT_GetBrushModelMatrix (entity_t *e)
{
	COMPILE_TIME_ASSERT (brush_transform_cache_size, sizeof (QrTransform) == sizeof (((rt_brush_transform_cache_t *) 0)->matrix));

	if (e == NULL)
	{
		const static QrTransform identity = RT_TRANSFORM_IDENTITY;
		return identity;
	}

	static THREAD_LOCAL rt_brush_transform_cache_t cache;
	QrTransform transform;
	if (RT_BrushTransformCacheGet (&cache, e, e->origin, e->angles, &transform))
		return transform;

	vec3_t e_angles;
	VectorCopy (e->angles, e_angles);
	e_angles[0] = -e_angles[0]; // stupid quake bug

	float model_matrix[16];
	IdentityMatrix (model_matrix);
	R_RotateForEntity (model_matrix, e->origin, e_angles);

	transform = RT_GetModelTransform (model_matrix);
	RT_BrushTransformCacheStore (&cache, e, e->origin, e->angles, &transform);
	return transform;
}

static qboolean  RT_FindNearestTeleport (const QrGeometryUploadInfo *info, uint8_t *result, qboolean *potentially_mirror);
static QrFloat3D ApplyTransform (const QrTransform *transform, const vec3_t v);
static gltexture_t *RT_CanonicalLightTex (texture_t *base, int alt);
void RT_KeepEmissiveLightColor (vec3_t color);

typedef struct rt_uploadsurf_state_t
{
	int          entuniqueid;
	entity_t    *ent;
	qmodel_t    *model;
	msurface_t  *surf;
	gltexture_t *diffuse_tex;
	gltexture_t *light_tex;
	gltexture_t *lightmap_tex;
	QrTransform  transform;
	qboolean     has_transform;
	qboolean     alpha_test;
	qboolean     alpha_transmission;
	float        alpha;
	qboolean     use_zbias;
	qboolean     is_warp;
	qboolean     is_water;
	qboolean     is_acid;
	qboolean     is_teleport;
	qboolean     is_animated;
	qboolean     has_light_styles;
	qboolean     emission_ray_only;
	qboolean     may_emit_light;
	qboolean     has_precomputed_flags;
} rt_uploadsurf_state_t;

static void RT_EmitEmissiveWireTriangle (const QrFloat3D *p0, const QrFloat3D *p1, const QrFloat3D *p2)
{
	const static uint32_t tri_indices[6] = {0, 1, 1, 2, 2, 0};
	const uint32_t        cyan        = RT_PackColorToUint32 (0, 255, 255, 255);

	QrVertex vertices[3] = {0};

	vertices[0].position[0] = p0->data[0];
	vertices[0].position[1] = p0->data[1];
	vertices[0].position[2] = p0->data[2];
	vertices[1].position[0] = p1->data[0];
	vertices[1].position[1] = p1->data[1];
	vertices[1].position[2] = p1->data[2];
	vertices[2].position[0] = p2->data[0];
	vertices[2].position[1] = p2->data[1];
	vertices[2].position[2] = p2->data[2];

	for (int i = 0; i < 3; i++)
		vertices[i].packedColor = cyan;

	QrRasterizedGeometryUploadInfo info = {
		.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT,
		.vertexCount = 3,
		.pVertices = vertices,
		.indexCount = countof (tri_indices),
		.pIndices = tri_indices,
		.transform = RT_TRANSFORM_IDENTITY,
		.color = RT_COLOR_WHITE,
		.material = QR_NO_MATERIAL,
		.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_FORCE_LINE_LIST,
		.blendFuncSrc = 0,
		.blendFuncDst = 0,
	};

	QrResult r = qrUploadRasterizedGeometry (vulkan_globals.instance, &info, NULL, NULL);
	QR_CHECK (r);
}

typedef struct
{
	uint32_t packed;
	float    reach;
	qboolean light_styles;
	qboolean set;
} rt_surfacepack_entry_t;

/* Faces of brush entities: the face cannot be found by index, and its reach answer follows the
   entity, so the transform it was computed for is kept next to it. */
typedef struct
{
	const entity_t   *ent;
	const msurface_t *surf;
	const texture_t  *tex;
	QrTransform       transform;
	uint32_t          packed;
	float             reach;
	qboolean          light_styles;
	qboolean          set;
} rt_surfacepackent_entry_t;

#define RT_SURFACEPACK_ENT_SIZE 2048

typedef struct
{
	uint32_t                  generation;
	rt_surfacepackent_entry_t entries[RT_SURFACEPACK_ENT_SIZE];
} rt_surfacepackent_cache_t;

static inline uint32_t RT_LoadNonZeroGeneration (atomic_uint32_t *gen)
{
	const uint32_t v = Atomic_LoadUInt32 (gen);
	return v ? v : 1u;
}

static inline void RT_BumpNonZeroGeneration (atomic_uint32_t *gen)
{
	uint32_t next = RT_LoadNonZeroGeneration (gen) + 1u;
	if (next == 0u)
		next = 1u;
	Atomic_StoreUInt32 (gen, next);
}

static rt_surfacepack_entry_t    *rt_surfacepack;
static atomic_uint32_t            rt_surfacepack_generation;
static THREAD_LOCAL rt_surfacepackent_cache_t rt_surfacepack_ent;
static const qmodel_t            *rt_surfacepack_model;
static int                        rt_surfacepack_size;

/*
================
RT_SurfacePacksReset

Every face of the world packs the same light styles each time it is drawn: the face does not
move, the lights its reach test reads change only with the map, and the test itself looks at
nothing but where those lights stand. The answers are therefore kept per face until the faces
themselves go, which RT_BrushClusterCacheReset marks off the render tasks.
================
*/
static void RT_SurfacePacksReset (void)
{
	Mem_Free (rt_surfacepack);
	rt_surfacepack = NULL;
	rt_surfacepack_model = NULL;
	rt_surfacepack_size = 0;
	RT_BumpNonZeroGeneration (&rt_surfacepack_generation);

	const qmodel_t *model = cl.worldmodel;

	if (!model || !model->surfaces || model->numsurfaces <= 0)
		return;

	rt_surfacepack = Mem_Alloc (sizeof (rt_surfacepack[0]) * (size_t) model->numsurfaces);
	rt_surfacepack_model = model;
	rt_surfacepack_size = model->numsurfaces;
}

static uint32_t RT_SurfacePackLightStyles (
	const rt_uploadsurf_state_t *s, const QrVertex *verts, int num_verts, const QrTransform *transform, qboolean light_styles, float reach)
{
	uint32_t packed = 0;
	int      slot   = 0;

	gltexture_t *light_tex = RT_CanonicalLightTex (s->surf->texinfo->texture, 0);

	if (!light_tex || !light_tex->rtlightstyles || !light_styles)
		return 0;

	vec3_t accum = {0.0f, 0.0f, 0.0f};
	for (int i = 0; i < num_verts; i++)
		VectorAdd (accum, verts[i].position, accum);
	vec3_t center;
	VectorScale (accum, 1.0f / num_verts, center);
	const QrFloat3D world_center = ApplyTransform (transform, center);

	for (int i = 0; i < MAXLIGHTMAPS && s->surf->styles[i] != 255; i++)
	{
		const int style = s->surf->styles[i];

		if (reach >= 0.0f)
		{
			const float dist = RT_NearestStyledLightDistance (style, world_center.data);

			if (dist < 0.0f || dist > reach)
				continue;
		}

		packed |= (uint32_t)(style + 1) << (slot * 8);
		if (++slot == 4)
			break;
	}

	return packed;
}

static uint32_t RT_PackSurfaceLightStyles (const rt_uploadsurf_state_t *s, const QrVertex *verts, int num_verts, const QrTransform *transform)
{
	const qboolean light_styles = CVAR_TO_BOOL (rt_light_styles);
	const float    reach        = CVAR_TO_FLOAT (rt_light_styles_reach);

	rt_surfacepack_entry_t *entry = NULL;

	/* Only a face of the world that stands still is answered out of the table: the reach of a
	   face of a moving model moves with it. */
	if (rt_surfacepack && s->surf && !s->ent && s->model == rt_surfacepack_model)
	{
		const int index = (int) (s->surf - rt_surfacepack_model->surfaces);

		if (index >= 0 && index < rt_surfacepack_size)
			entry = &rt_surfacepack[index];
	}

	if (entry && entry->set && entry->light_styles == light_styles && entry->reach == reach)
		return entry->packed;

	if (!entry && s->surf && s->ent && s->model && s->model->surfaces && transform)
	{
		/* Direct mapped, as the brush cluster cache is: a collision only costs the lookup. The
		   faces of a model are visited in order, so a stride index keeps them in step, and the
		   entity moves the window so that two models do not share it. */
		const uint32_t             surfpack_gen = RT_LoadNonZeroGeneration (&rt_surfacepack_generation);
		const size_t               index = (((size_t) (s->surf - s->model->surfaces)) + ((uintptr_t) s->ent >> 4)) % RT_SURFACEPACK_ENT_SIZE;
		if (RT_CacheGenerationStale (rt_surfacepack_ent.generation, surfpack_gen))
		{
			memset (rt_surfacepack_ent.entries, 0, sizeof (rt_surfacepack_ent.entries));
			rt_surfacepack_ent.generation = surfpack_gen;
		}

		rt_surfacepackent_entry_t *ententry = &rt_surfacepack_ent.entries[index];

		if (ententry->set && ententry->ent == s->ent && ententry->surf == s->surf &&
		    ententry->tex == s->surf->texinfo->texture &&
		    ententry->light_styles == light_styles && ententry->reach == reach &&
		    memcmp (&ententry->transform, transform, sizeof (QrTransform)) == 0)
			return ententry->packed;

		const uint32_t entpacked = RT_SurfacePackLightStyles (s, verts, num_verts, transform, light_styles, reach);

		ententry->ent          = s->ent;
		ententry->surf         = s->surf;
		ententry->tex          = s->surf->texinfo->texture;
		ententry->transform    = *transform;
		ententry->packed       = entpacked;
		ententry->reach        = reach;
		ententry->light_styles = light_styles;
		ententry->set          = true;

		return entpacked;
	}

	const uint32_t packed = RT_SurfacePackLightStyles (s, verts, num_verts, transform, light_styles, reach);

	if (entry)
	{
		entry->packed       = packed;
		entry->reach        = reach;
		entry->light_styles = light_styles;
		entry->set          = true;
	}

	return packed;
}

#define RT_STATIC_BRUSH_MAX_GEOMS 512
#define RT_STATIC_BRUSH_MAX_VERTS 262144

static qboolean RT_BrushSurfaceCanEmitLight (const msurface_t *surf);
static void     RT_AddEmissiveLight (const rt_uploadsurf_state_t *s);

typedef struct rt_movable_model_s
{
	struct rt_movable_model_s *next;
	qmodel_t                  *model;
	int                        ownerIndex;
	int                        numBatches;
	int                        maxBatches;
	uint64_t                  *batchUniqueIDs;
	msurface_t               **emissiveSurfs;
	int                        numEmissiveSurfs;
	vec3_t                     lastOrigin;
	vec3_t                     lastAngles;
	QrTransform                lastTransform;
	qboolean                   hidden;
} rt_movable_model_t;

typedef struct rt_static_brush_entry_s
{
	entity_t    *ent;
	msurface_t **emissiveSurfs;
	int          numEmissiveSurfs;
} rt_static_brush_entry_t;

static rt_movable_model_t      *rt_movable_models;
static THREAD_LOCAL rt_movable_model_t *rt_movable_upload_entry;
static rt_static_brush_entry_t *rt_static_brushes;
static int                      rt_static_brush_count;
static int                      rt_static_brush_cap;
static uint32_t                 rt_static_brush_generation = 1u;
static int                      rt_static_brush_num_statics = -1;
static qboolean                 rt_static_brush_drawentities = false;
static qboolean                 rt_static_brush_lightmap = false;
static THREAD_LOCAL qboolean    rt_static_brush_upload_active;
static int                      rt_static_brush_uploaded_batches;
static int                      rt_static_brush_uploaded_verts;

static qboolean RT_StaticMovableEligible (const qmodel_t *model, const entity_t *owner)
{
	if (model->type != mod_brush || model->firstmodelsurface == 0 || model->nummodelsurfaces == 0)
		return false;

	if (owner == NULL || ENTALPHA_DECODE (owner->alpha) < 1.0f)
		return false;

	for (int i = 0; i < model->nummodelsurfaces; i++)
	{
		const msurface_t *surf = &model->surfaces[model->firstmodelsurface + i];

		if (surf->flags & (SURF_DRAWSKY | SURF_DRAWTURB | SURF_DRAWTILED | SURF_NOTEXTURE | SURF_DRAWTELE))
			return false;

		if (surf->texinfo->texture->anim_total != 0)
			return false;
	}

	return true;
}

static void RT_CollectBrushModelEmissiveSurfs (const qmodel_t *model, msurface_t ***out_surfs, int *out_count)
{
	if (*out_surfs != NULL)
	{
		Mem_Free ((void *) *out_surfs);
		*out_surfs = NULL;
	}
	*out_count = 0;

	if (model == NULL || model->nummodelsurfaces <= 0)
		return;

	int count = 0;
	for (int i = 0; i < model->nummodelsurfaces; i++)
	{
		const msurface_t *surf = &model->surfaces[model->firstmodelsurface + i];
		if (RT_BrushSurfaceCanEmitLight (surf))
			count++;
	}

	if (count <= 0)
		return;

	msurface_t **list = (msurface_t **)Mem_Alloc (sizeof (uintptr_t) * (size_t)count);
	int          cursor = 0;
	for (int i = 0; i < model->nummodelsurfaces; i++)
	{
		msurface_t *surf = &model->surfaces[model->firstmodelsurface + i];
		if (RT_BrushSurfaceCanEmitLight (surf))
			list[cursor++] = surf;
	}

	*out_surfs = list;
	*out_count = cursor;
}

void RT_StaticMovableClear (void)
{
	extern qmodel_t mod_known[];
	extern int      mod_numknown;

	rt_movable_model_t *entry = rt_movable_models;

	while (entry != NULL)
	{
		rt_movable_model_t *next = entry->next;

		if (entry->model >= mod_known && entry->model < mod_known + mod_numknown)
			entry->model->rt_movable = NULL;

		if (entry->batchUniqueIDs != NULL)
			Mem_Free (entry->batchUniqueIDs);
		if (entry->emissiveSurfs != NULL)
			Mem_Free ((void *) entry->emissiveSurfs);

		Mem_Free (entry);
		entry = next;
	}

	rt_movable_models = NULL;
	rt_movable_upload_entry = NULL;

	if (rt_static_brushes != NULL)
	{
		for (int i = 0; i < rt_static_brush_count; i++)
		{
			if (rt_static_brushes[i].ent != NULL)
			{
				rt_static_brushes[i].ent->rt_static_brush_gen = 0u;
				rt_static_brushes[i].ent->rt_static_brush_entry = 0;
				rt_static_brushes[i].ent->rt_static_brush_emissive = 0;
			}
			if (rt_static_brushes[i].emissiveSurfs != NULL)
				Mem_Free ((void *) rt_static_brushes[i].emissiveSurfs);
		}
		Mem_Free (rt_static_brushes);
		rt_static_brushes = NULL;
	}

	rt_static_brush_count = 0;
	rt_static_brush_cap = 0;
	if (++rt_static_brush_generation == 0u)
		rt_static_brush_generation = 1u;
	rt_static_brush_num_statics = -1;
	rt_static_brush_upload_active = false;
}

qboolean RT_StaticBrushNeedsSubmit (void)
{
	if (!CVAR_TO_BOOL (rt_brush_persistent))
		return false;

	const qboolean drawentities = CVAR_TO_BOOL (r_drawentities);
	return cl.num_statics != rt_static_brush_num_statics ||
	       drawentities != rt_static_brush_drawentities ||
	       r_lightmap_cheatsafe != rt_static_brush_lightmap;
}

static void RT_StaticBrushPrepareEntities (void)
{
	if (!rt_static_brush_drawentities || rt_static_brush_lightmap ||
	    cl.static_entities == NULL || cl.num_statics <= 0)
		return;

	for (int i = 0; i < cl.num_statics; i++)
	{
		entity_t *e = cl.static_entities[i];
		if (e == NULL || e->model == NULL || e->model == cl.worldmodel || e->model->rt_movable != NULL)
			continue;
		if (!RT_StaticMovableEligible (e->model, e))
			continue;

		if (rt_static_brush_count == rt_static_brush_cap)
		{
			const int new_cap = rt_static_brush_cap > 0 ? rt_static_brush_cap * 2 : 64;
			rt_static_brush_entry_t *grown =
				(rt_static_brush_entry_t *)Mem_Realloc (
					(void *)rt_static_brushes, sizeof (rt_static_brush_entry_t) * (size_t)new_cap);
			if (grown == NULL)
				break;
			rt_static_brushes = grown;
			rt_static_brush_cap = new_cap;
		}

		rt_static_brush_entry_t *sb = &rt_static_brushes[rt_static_brush_count++];
		*sb = (rt_static_brush_entry_t){0};
		sb->ent = e;
	}
}

void RT_StaticMovablePrepare (void)
{
	extern qmodel_t mod_known[];
	extern int      mod_numknown;

	RT_StaticMovableClear ();

	if (!CVAR_TO_BOOL (rt_brush_persistent))
		return;

	rt_static_brush_num_statics = cl.num_statics;
	rt_static_brush_drawentities = CVAR_TO_BOOL (r_drawentities);
	rt_static_brush_lightmap = r_lightmap_cheatsafe;

	for (int m = 0; m < mod_numknown; m++)
	{
		qmodel_t *model = &mod_known[m];
		int       ownerIndex = -1;

		if (model->type != mod_brush || model->firstmodelsurface == 0 || model->nummodelsurfaces == 0)
			continue;

		for (int e = 1; e < cl.num_entities; e++)
		{
			if (cl.entities[e].model == model)
			{
				if (ownerIndex >= 0)
				{
					ownerIndex = -2;
					break;
				}

				ownerIndex = e;
			}
		}

		if (ownerIndex < 0 || !RT_StaticMovableEligible (model, &cl.entities[ownerIndex]))
			continue;

		rt_movable_model_t *entry = Mem_Alloc (sizeof (*entry));

		memset (entry, 0, sizeof (*entry));
		entry->model = model;
		entry->ownerIndex = ownerIndex;
		VectorCopy (cl.entities[ownerIndex].origin, entry->lastOrigin);
		VectorCopy (cl.entities[ownerIndex].angles, entry->lastAngles);
		entry->lastTransform = RT_GetBrushModelMatrix (&cl.entities[ownerIndex]);
		entry->hidden = false;
		entry->next = rt_movable_models;
		rt_movable_models = entry;
		model->rt_movable = entry;
	}

	RT_StaticBrushPrepareEntities ();
}

static void RT_StaticMovableRecordBatch (uint64_t uniqueID)
{
	rt_movable_model_t *entry = rt_movable_upload_entry;

	if (entry == NULL)
		return;

	if (entry->numBatches == entry->maxBatches)
	{
		entry->maxBatches = entry->maxBatches > 0 ? entry->maxBatches * 2 : 8;
		entry->batchUniqueIDs = Mem_Realloc (entry->batchUniqueIDs, sizeof (uint64_t) * entry->maxBatches);
	}

	entry->batchUniqueIDs[entry->numBatches++] = uniqueID;
}

static void RT_StaticBrushUploadEntities (cb_context_t *cbx)
{
	rt_static_brush_uploaded_batches = 0;
	rt_static_brush_uploaded_verts = 0;

	if (!CVAR_TO_BOOL (rt_brush_persistent) || !rt_static_brush_drawentities || rt_static_brush_lightmap)
		return;

	for (int i = 0; i < rt_static_brush_count; i++)
	{
		rt_static_brush_entry_t *sb = &rt_static_brushes[i];
		entity_t                *owner = sb->ent;

		if (owner == NULL || owner->model == NULL || !RT_StaticMovableEligible (owner->model, owner))
			continue;

		int model_verts = 0;
		for (int s = 0; s < owner->model->nummodelsurfaces; s++)
			model_verts += owner->model->surfaces[owner->model->firstmodelsurface + s].numedges;

		if (rt_static_brush_uploaded_batches + owner->model->nummodelsurfaces > RT_STATIC_BRUSH_MAX_GEOMS ||
		    rt_static_brush_uploaded_verts + model_verts > RT_STATIC_BRUSH_MAX_VERTS)
			continue;

		rt_static_brush_upload_active = true;
		R_ClearTextureChains (owner->model, chain_model_0);
		for (int s = 0; s < owner->model->nummodelsurfaces; s++)
			R_ChainSurface (&owner->model->surfaces[owner->model->firstmodelsurface + s], chain_model_0);

		R_DrawTextureChains (cbx, owner->model, owner, chain_model_0, RT_GetEntityUniqueId (owner));
		rt_static_brush_upload_active = false;

		RT_CollectBrushModelEmissiveSurfs (owner->model, &sb->emissiveSurfs, &sb->numEmissiveSurfs);
		owner->rt_static_brush_gen = rt_static_brush_generation;
		owner->rt_static_brush_entry = i + 1;
		owner->rt_static_brush_emissive = sb->numEmissiveSurfs > 0 ? 1 : 0;
	}
}

void RT_StaticMovableUpload (cb_context_t *cbx)
{
	for (rt_movable_model_t *entry = rt_movable_models; entry != NULL; entry = entry->next)
	{
		entity_t *owner;

		if (entry->ownerIndex <= 0 || entry->ownerIndex >= cl.num_entities)
			continue;

		owner = &cl.entities[entry->ownerIndex];

		if (owner->model != entry->model)
			continue;

		rt_movable_upload_entry = entry;
		entry->numBatches = 0;
		entry->hidden = false;
		VectorCopy (owner->origin, entry->lastOrigin);
		VectorCopy (owner->angles, entry->lastAngles);
		entry->lastTransform = RT_GetBrushModelMatrix (owner);

		R_ClearTextureChains (entry->model, chain_model_0);

		for (int i = 0; i < entry->model->nummodelsurfaces; i++)
			R_ChainSurface (&entry->model->surfaces[entry->model->firstmodelsurface + i], chain_model_0);

		R_DrawTextureChains (cbx, entry->model, owner, chain_model_0, RT_GetEntityUniqueId (owner));
		RT_CollectBrushModelEmissiveSurfs (entry->model, &entry->emissiveSurfs, &entry->numEmissiveSurfs);

		rt_movable_upload_entry = NULL;
	}

	RT_StaticBrushUploadEntities (cbx);
}

qboolean RT_StaticMovableCoversEntity (const entity_t *e)
{
	const rt_movable_model_t *entry;

	if (rt_movable_upload_entry != NULL || rt_static_brush_upload_active)
		return false;

	if (e == NULL || e->model == NULL || e->model == cl.worldmodel || e->model->type != mod_brush)
		return false;

	entry = e->model->rt_movable;
	if (entry == NULL || entry->numBatches == 0)
		return false;

	if (ENTALPHA_DECODE (e->alpha) < 1.0f)
		return false;

	if (entry->ownerIndex <= 0 || entry->ownerIndex >= cl.num_entities)
		return false;

	return &cl.entities[entry->ownerIndex] == e;
}

qboolean RT_StaticBrushCoversEntity (const entity_t *e)
{
	if (rt_movable_upload_entry != NULL || rt_static_brush_upload_active)
		return false;

	if (e == NULL || e->model == NULL || e->model == cl.worldmodel || e->model->type != mod_brush)
		return false;

	if (e->rt_static_brush_gen == 0u || e->rt_static_brush_gen != rt_static_brush_generation)
		return false;

	if (!CVAR_TO_BOOL (rt_brush_persistent) || ENTALPHA_DECODE (e->alpha) < 1.0f)
		return false;

	return e->rt_static_brush_entry > 0 && e->rt_static_brush_entry <= rt_static_brush_count &&
	       rt_static_brushes[e->rt_static_brush_entry - 1].ent == e;
}

static void RT_EmitBrushEmissiveSurfs (
	entity_t *e, int entuniqueid, msurface_t *const *surfs, int num_surfs, qmodel_t *model)
{
	if (num_surfs <= 0 || surfs == NULL)
		return;

	const QrTransform transf = RT_GetBrushModelMatrix (e);
	const float       entalpha = ENTALPHA_DECODE (e->alpha);
	const int         ent_frame = e->frame;
	const double      prof_lights = RT_Prof_Begin ();

	for (int i = 0; i < num_surfs; i++)
	{
		msurface_t  *s = surfs[i];
		texture_t   *t = s->texinfo->texture;
		gltexture_t *diffuse_tex = R_TextureAnimation (t, ent_frame)->gltexture;
		gltexture_t *light_tex = RT_CanonicalLightTex (t, ent_frame);

		rt_uploadsurf_state_t st = {
			.entuniqueid = entuniqueid,
			.ent = e,
			.model = model,
			.surf = s,
			.diffuse_tex = diffuse_tex,
			.light_tex = light_tex,
			.transform = transf,
			.has_transform = true,
			.alpha = entalpha,
		};

		RT_AddEmissiveLight (&st);
	}

	if (prof_lights != 0.0)
		Atomic_AddUInt32 (&rs_covered_emissive_us, (uint32_t)((Sys_DoubleTime () - prof_lights) * 1e6));

	RT_Prof_End (RT_PROF_BRUSH_LIGHTS, prof_lights);
}

qboolean RT_StaticMovableTryFastDraw (entity_t *e, int entuniqueid)
{
	if (rt_light_report_filter.string[0] != '\0' || !RT_StaticMovableCoversEntity (e))
		return false;

	const rt_movable_model_t *entry = e->model->rt_movable;
	const uint32_t            num_surfs = (uint32_t)e->model->nummodelsurfaces;

	Atomic_AddUInt32 (&rs_brushpolys, num_surfs);
	Atomic_AddUInt32 (&rs_covered_surfaces, num_surfs);
	Atomic_AddUInt32 (&rs_covered_models, 1u);

	RT_EmitBrushEmissiveSurfs (e, entuniqueid, entry->emissiveSurfs, entry->numEmissiveSurfs, e->model);
	return true;
}

qboolean RT_StaticBrushTryFastDraw (entity_t *e, int entuniqueid)
{
	if (rt_light_report_filter.string[0] != '\0' || !RT_StaticBrushCoversEntity (e))
		return false;

	const rt_static_brush_entry_t *sb = &rt_static_brushes[e->rt_static_brush_entry - 1];
	const uint32_t                 num_surfs = (uint32_t)e->model->nummodelsurfaces;

	Atomic_AddUInt32 (&rs_brushpolys, num_surfs);
	Atomic_AddUInt32 (&rs_covered_surfaces, num_surfs);
	Atomic_AddUInt32 (&rs_covered_models, 1u);

	RT_EmitBrushEmissiveSurfs (e, entuniqueid, sb->emissiveSurfs, sb->numEmissiveSurfs, e->model);
	return true;
}

qboolean RT_StaticBrushOrMovableFastSkipNoEmissive (entity_t *e)
{
	if (rt_light_report_filter.string[0] != '\0' || CVAR_TO_BOOL (rt_enable_pvs))
		return false;

	if (RT_StaticMovableCoversEntity (e))
		return e->model->rt_movable->numEmissiveSurfs == 0;

	if (RT_StaticBrushCoversEntity (e))
		return e->rt_static_brush_emissive == 0;

	return false;
}

static qboolean RT_StaticMovableCovers (const rt_uploadsurf_state_t *s)
{
	if (rt_movable_upload_entry != NULL || rt_static_brush_upload_active)
		return false;

	if (s->is_warp || s->is_teleport || s->alpha < 1.0f)
		return false;

	if (s->surf->texinfo->texture->anim_total != 0)
		return false;

	return RT_StaticMovableCoversEntity (s->ent) || RT_StaticBrushCoversEntity (s->ent);
}

static void RT_StaticMovableApplyTransform (const rt_movable_model_t *entry, const QrTransform *transform)
{
	for (int i = 0; i < entry->numBatches; i++)
	{
		QrUpdateTransformInfo updateInfo = {
			.movableStaticUniqueID = entry->batchUniqueIDs[i],
			.transform = *transform,
		};

		QrResult r = qrUpdateGeometryTransform (vulkan_globals.instance, &updateInfo);
		QR_CHECK (r);
	}
}

static QrTransform RT_StaticMovableHiddenTransform (const rt_movable_model_t *entry)
{
	vec3_t localCenter;
	for (int k = 0; k < 3; k++)
		localCenter[k] = 0.5f * (entry->model->mins[k] + entry->model->maxs[k]);

	const QrFloat3D worldCenter = ApplyTransform (&entry->lastTransform, localCenter);
	QrTransform     hidden = {0};
	hidden.matrix[0][3] = worldCenter.data[0];
	hidden.matrix[1][3] = worldCenter.data[1];
	hidden.matrix[2][3] = worldCenter.data[2];
	return hidden;
}

void RT_StaticMovableUpdate (void)
{
	const qboolean drawEntities = CVAR_TO_BOOL (r_drawentities);

	for (rt_movable_model_t *entry = rt_movable_models; entry != NULL; entry = entry->next)
	{
		if (entry->numBatches == 0 || entry->ownerIndex <= 0)
			continue;

		entity_t      *owner = (entry->ownerIndex < cl.num_entities) ? &cl.entities[entry->ownerIndex] : NULL;
		const qboolean shouldHide = !drawEntities ||
		                            owner == NULL ||
		                            owner->model != entry->model ||
		                            ENTALPHA_DECODE (owner->alpha) < 1.0f;

		if (shouldHide)
		{
			if (!entry->hidden)
			{
				const QrTransform hidden = RT_StaticMovableHiddenTransform (entry);
				RT_StaticMovableApplyTransform (entry, &hidden);
				entry->hidden = true;
			}
			continue;
		}

		if (!entry->hidden &&
		    VectorCompare (owner->origin, entry->lastOrigin) &&
		    VectorCompare (owner->angles, entry->lastAngles))
			continue;

		const QrTransform transform = RT_GetBrushModelMatrix (owner);
		RT_StaticMovableApplyTransform (entry, &transform);

		VectorCopy (owner->origin, entry->lastOrigin);
		VectorCopy (owner->angles, entry->lastAngles);
		entry->lastTransform = transform;
		entry->hidden = false;
	}
}

static QrGeometryUploadFlags RT_BrushDecalUploadFlag (const rt_uploadsurf_state_t *s)
{
	if (s->is_warp || s->is_teleport)
		return 0u;
	return QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT;
}

static qboolean RT_IsStaticBatchGeometry (const rt_uploadsurf_state_t *s)
{
	if (s->model != cl.worldmodel || s->is_animated || s->is_teleport)
		return false;
	if (!s->is_warp)
		return true;
	return s->surf != NULL && s->surf->texinfo != NULL &&
	       RT_IsStaticWorldWarpSurface (s->surf, s->surf->texinfo->texture);
}

static void RT_FlushRasterizedBatch (cb_context_t *cbx, const rt_uploadsurf_state_t *s,
                                     gltexture_t *diffuse_tex, float alpha)
{
	QrRasterizedGeometryUploadInfo info = {
		.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT,
		.vertexCount = cbx->batch_verts_count,
		.pVertices = cbx->batch_verts,
		.indexCount = cbx->batch_indices_count,
		.pIndices = cbx->batch_indices,
		.transform = s->has_transform ? s->transform : RT_GetBrushModelMatrix (s->ent),
		.color = RT_COLOR_WHITE,
		.texCoordScale = {diffuse_tex ? diffuse_tex->rtuvscale[0] : 1.0f,
		                  diffuse_tex ? diffuse_tex->rtuvscale[1] : 1.0f},
		.texCoordOffset = {diffuse_tex ? diffuse_tex->rtuvoffset[0] : 0.0f,
		                   diffuse_tex ? diffuse_tex->rtuvoffset[1] : 0.0f},
		.material = diffuse_tex ? RT_RASTER_MATERIAL (diffuse_tex) : greytexture->rtmaterial,
		.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
		                 (RT_UV_TRANSFORM_ACTIVE (diffuse_tex) ? QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM : 0),
		.blendFuncSrc = 0,
		.blendFuncDst = 0,
	};

	if (s->alpha_test)
		info.pipelineState |= QR_RASTERIZED_GEOMETRY_STATE_ALPHA_TEST;

	if (alpha < 1.0f)
	{
		info.color.data[3] = alpha;
		info.pipelineState |= QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
		info.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA;
		info.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	}
	else
	{
		info.pipelineState |= QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE;
	}

	const double prof_upload = RT_Prof_Begin ();
	QrResult     r = qrUploadRasterizedGeometry (vulkan_globals.instance, &info, NULL, NULL);
	RT_Prof_End (RT_PROF_BRUSH_UPLOAD, prof_upload);
	QR_CHECK (r);
}

static QrGeometryType RT_ResolveBatchGeomType (qboolean is_static_geom)
{
	if (rt_movable_upload_entry != NULL)
		return QR_GEOMETRY_TYPE_STATIC_MOVABLE;
	if (is_static_geom || rt_static_brush_upload_active)
		return QR_GEOMETRY_TYPE_STATIC;
	return QR_GEOMETRY_TYPE_DYNAMIC;
}

static void RT_RecordBatchFlushStats (
	const rt_uploadsurf_state_t *s, const QrGeometryUploadInfo *info, int num_surf_verts)
{
	if (RT_Bench_Active () && info->geomType == QR_GEOMETRY_TYPE_DYNAMIC)
	{
		if (s->ent != NULL)
		{
			RT_Bench_AddChurn (RT_CHURN_DYN_BRUSH_BATCHES, 1u);
			RT_Bench_AddChurn (RT_CHURN_DYN_BRUSH_VERTS, (uint32_t)num_surf_verts);
		}
		else if (s->is_warp)
		{
			RT_Bench_AddChurn (RT_CHURN_WATER_BATCHES, 1u);
			RT_Bench_AddChurn (RT_CHURN_WATER_VERTS, (uint32_t)num_surf_verts);
		}
		else if (s->is_animated)
		{
			RT_Bench_AddChurn (RT_CHURN_ANIM_BATCHES, 1u);
			RT_Bench_AddChurn (RT_CHURN_ANIM_VERTS, (uint32_t)num_surf_verts);
		}
	}

	if (rt_movable_upload_entry != NULL)
		RT_StaticMovableRecordBatch (info->uniqueID);

	if (rt_static_brush_upload_active)
	{
		rt_static_brush_uploaded_batches++;
		rt_static_brush_uploaded_verts += num_surf_verts;
	}
}

static void RT_FlushBatch (cb_context_t *cbx, const rt_uploadsurf_state_t *s, uint32_t *brushpasses)
{
	if (cbx->batch_verts_count == 0 || cbx->batch_indices_count == 0)
	{
		return;
	}

    const QrVertex *vertices = cbx->batch_verts;
	const uint32_t *indices = cbx->batch_indices;
	const int       num_surf_verts = cbx->batch_verts_count;
	const int       num_surf_indices = cbx->batch_indices_count;

	// i.e. uploaded once at the level load
	const qboolean is_static_geom = RT_IsStaticBatchGeometry (s);

	gltexture_t *diffuse_tex = r_lightmap_cheatsafe ? NULL : s->diffuse_tex;

	const qboolean is_teleport_portal =
		s->is_teleport && CVAR_TO_BOOL (rt_teleport_portals);

	if (is_teleport_portal && CVAR_TO_INT32 (rt_reflrefr_depth) > 0)
	{
		diffuse_tex = NULL;
	}

	float alpha = CLAMP (0.0f, s->alpha, 1.0f);
	uint8_t portalindex = 0;

	/* Glass outranks mirror -- the shipped window materials are mirrors -- and
	   it keeps the traced path even where an entity alpha would blend it. */
	qboolean is_glass = diffuse_tex && diffuse_tex->rtglass;
	qboolean is_watermat = diffuse_tex && diffuse_tex->rtwater;
	qboolean is_mirror = diffuse_tex && diffuse_tex->rtmirror && !is_glass && !is_watermat;
	qboolean rasterize = (alpha < 1.0f) && !s->is_warp && !is_glass && !is_watermat;

	if (rasterize)
	{
		if (rt_movable_upload_entry != NULL)
		{
			RT_ClearBatch (cbx);
			return;
		}

		// worldmodel must be uploaded only once
		assert (!is_static_geom);
		RT_FlushRasterizedBatch (cbx, s, diffuse_tex, alpha);
	}
	else
	{
		QrGeometryUploadInfo info = {
			.uniqueID = RT_GetBrushSurfUniqueId (s->entuniqueid, s->model, s->surf, 0),
			.flags = 
			    RT_BrushDecalUploadFlag (s) |
			    (is_mirror ? QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_MULTIPLY_BIT : 0) |
			    (is_teleport_portal ? QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_ADD_BIT : 0) |
			    // water and slime already churn through the RT wave normals
			    (s->is_warp && !s->is_water && !s->is_acid ? QR_GEOMETRY_UPLOAD_TURB_WARP_BIT : 0) |
			    (s->alpha_transmission ? QR_GEOMETRY_UPLOAD_ALPHA_TRANSMISSION_BIT : 0) |
			    (is_glass && s->alpha_test ? QR_GEOMETRY_UPLOAD_GLASS_CUTOUT_BIT : 0) |
			    (RT_UV_TRANSFORM_ACTIVE (diffuse_tex) ? QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT : 0) |
			    (cbx->batch_emission_ray_only ? QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT : 0) |
                QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT,
			.geomType = RT_ResolveBatchGeomType (is_static_geom),
			.passThroughType = 
			    is_mirror ? QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR :
			    s->is_water ? QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT :
			    s->is_acid ? QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT :
			    is_teleport_portal ? QR_GEOMETRY_PASS_THROUGH_TYPE_PORTAL :
			    is_glass ? QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT :
			    is_watermat ? QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT :
			    // A fence texture keeps its alpha only in the traced path: the rasterized
			    // one is reserved for translucent surfaces, which a fence is not.
			    s->alpha_test ? QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED :
		        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
			.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
			.vertexCount = num_surf_verts,
			.pVertices = vertices,
			.indexCount = num_surf_indices,
			.pIndices = indices,
			.layerColors =
				{
					RT_COLOR_WHITE,
					{is_glass && diffuse_tex ? diffuse_tex->rtglasscolor[0] : 0.0f, is_glass && diffuse_tex ? diffuse_tex->rtglasscolor[1] : 0.0f, is_glass && diffuse_tex ? diffuse_tex->rtglasscolor[2] : 0.0f, 0.0f},
					{is_glass && diffuse_tex ? diffuse_tex->rtglassior : 0.0f,
					 is_glass && diffuse_tex ? diffuse_tex->rtglassthickness : 0.0f, 0.0f, 0.0f},
				},
			.layerBlendingTypes =
				{
					QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE,
				},
			.texCoordScale =
				{
					diffuse_tex ? diffuse_tex->rtuvscale[0] : 1.0f,
					diffuse_tex ? diffuse_tex->rtuvscale[1] : 1.0f,
				},
			.texCoordOffset =
				{
					diffuse_tex ? diffuse_tex->rtuvoffset[0] : 0.0f,
					diffuse_tex ? diffuse_tex->rtuvoffset[1] : 0.0f,
				},
			.geomMaterial =
				{
					diffuse_tex ? diffuse_tex->rtmaterial : greytexture->rtmaterial,
					is_glass && diffuse_tex ? diffuse_tex->rtoverlaymaterial : QR_NO_MATERIAL,
				},
			.defaultRoughness = CVAR_TO_FLOAT (rt_brush_rough),
			.defaultMetallicity = CVAR_TO_FLOAT (rt_brush_metal),
			.defaultEmission = 0,
			.transform = s->has_transform ? s->transform : RT_GetBrushModelMatrix (s->ent),
			.stainObjectId = (s->ent != NULL && s->model != cl.worldmodel) ? ((uint32_t)s->entuniqueid + 1u) : 0u,
		};

		if (is_teleport_portal)
		{
			qboolean portal_is_mirror = false;

			if (RT_FindNearestTeleport (&info, &portalindex, &portal_is_mirror))
			{
				if (portal_is_mirror)
				{
					info.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR;
				}
				else
				{
				    info.pPortalIndex = &portalindex;
				}
			}
		}

		TexMgr_FillSubsurfaceUpload (diffuse_tex, &info);

		const double prof_upload = RT_Prof_Begin ();
		QrResult r = qrUploadGeometry (vulkan_globals.instance, &info);
		RT_Prof_End (RT_PROF_BRUSH_UPLOAD, prof_upload);
		QR_CHECK (r);

		RT_RecordBatchFlushStats (s, &info, num_surf_verts);
	}

	RT_ClearBatch (cbx);
	++(*brushpasses);
}

static void RT_TexturedAreaLightCenter (const QrTexturedAreaLightUploadInfo *lt, vec3_t out)
{
	float s = 0.0f, t = 0.0f;
	const int n = lt->numVerts;

	for (int i = 0; i < n; i++)
	{
		s += lt->uvVerts[i].data[0];
		t += lt->uvVerts[i].data[1];
	}

	const float inv = n > 0 ? 1.0f / (float) n : 0.0f;
	s *= inv;
	t *= inv;

	out[0] = lt->A.data[0] * s + lt->B.data[0] * t + lt->C.data[0];
	out[1] = lt->A.data[1] * s + lt->B.data[1] * t + lt->C.data[1];
	out[2] = lt->A.data[2] * s + lt->B.data[2] * t + lt->C.data[2];
}

static void RT_EmitEmissiveWirePolygon (const QrTexturedAreaLightUploadInfo *lt)
{
	QrFloat3D wv[MAX_TEXTURED_AREA_LIGHT_VERTS];
	const int n = lt->numVerts;

	if (n < 3)
		return;

	for (int i = 0; i < n; i++)
	{
		const float s = lt->uvVerts[i].data[0];
		const float t = lt->uvVerts[i].data[1];
		wv[i].data[0] = lt->A.data[0] * s + lt->B.data[0] * t + lt->C.data[0];
		wv[i].data[1] = lt->A.data[1] * s + lt->B.data[1] * t + lt->C.data[1];
		wv[i].data[2] = lt->A.data[2] * s + lt->B.data[2] * t + lt->C.data[2];
	}

	for (int i = 1; i < n - 1; i++)
		RT_EmitEmissiveWireTriangle (&wv[0], &wv[i], &wv[i + 1]);
}

#define RT_DTAL_DEBUG_MAX 4096

enum
{
	RT_DTAL_DEBUG_KIND_NORMAL = 0,
	RT_DTAL_DEBUG_KIND_PROJECTOR = 1,
	RT_DTAL_DEBUG_KIND_NODE = 2,
	RT_DTAL_DEBUG_KIND_MERGED = 3,
	RT_DTAL_DEBUG_KIND_LINK = 4,
	RT_DTAL_DEBUG_KIND_INDIVIDUAL = 5,
};

typedef struct
{
	vec3_t   center;
	vec3_t   normal;
	float    len;
	int      kind;
} rt_dtal_debug_arrow_t;

static rt_dtal_debug_arrow_t rt_dtal_debug_arrow[RT_DTAL_DEBUG_MAX];
static int                   rt_dtal_debug_num;
static int                   rt_dtal_debug_frame = -1;
static atomic_uint32_t       rt_dtal_debug_spin;

static void RT_DtalDebugLock (void)
{
	uint32_t expected = 0;
	while (!Atomic_CompareExchangeUInt32 (&rt_dtal_debug_spin, &expected, 1))
		expected = 0;
}

static void RT_DtalDebugUnlock (void)
{
	Atomic_StoreUInt32 (&rt_dtal_debug_spin, 0);
}

static void RT_DtalDebugAddArrow (const vec3_t center, const vec3_t normal, float len, int kind)
{
	RT_DtalDebugLock ();

	if (rt_dtal_debug_frame != r_framecount)
	{
		rt_dtal_debug_frame = r_framecount;
		rt_dtal_debug_num = 0;
	}

	if (rt_dtal_debug_num < RT_DTAL_DEBUG_MAX)
	{
		rt_dtal_debug_arrow_t *arrow = &rt_dtal_debug_arrow[rt_dtal_debug_num++];

		VectorCopy (center, arrow->center);
		VectorCopy (normal, arrow->normal);

		arrow->kind = kind;
		arrow->len = len;
	}

	RT_DtalDebugUnlock ();
}

static float RT_DtalDebugArrowLen (float area)
{
	return (float) CLAMP (12.0, 0.5 * sqrt (fmax (area, 0.0)), 64.0);
}

static void RT_DtalDebugAdd (const vec3_t center, const vec3_t normal, float area, qboolean projector)
{
	RT_DtalDebugAddArrow (center, normal, RT_DtalDebugArrowLen (area),
	                      projector ? RT_DTAL_DEBUG_KIND_PROJECTOR : RT_DTAL_DEBUG_KIND_NORMAL);
}

int RT_DtalDebugBuildArrows (float *out, int max_arrows, int fb_w, int fb_h)
{
	const float mode = CVAR_TO_FLOAT (rt_dtal_debug);

	if ((mode != 2.0f && mode != 3.0f) || rt_dtal_debug_frame != r_framecount || fb_w <= 0 || fb_h <= 0)
		return 0;

	const float *m = vulkan_globals.view_projection_matrix;
	int          num = 0;

	for (int i = 0; i < rt_dtal_debug_num && num < max_arrows; i++)
	{
		const rt_dtal_debug_arrow_t *arrow = &rt_dtal_debug_arrow[i];

		const float cx = m[0] * arrow->center[0] + m[4] * arrow->center[1] + m[8] * arrow->center[2] + m[12];
		const float cy = m[1] * arrow->center[0] + m[5] * arrow->center[1] + m[9] * arrow->center[2] + m[13];
		const float cw = m[3] * arrow->center[0] + m[7] * arrow->center[1] + m[11] * arrow->center[2] + m[15];

		if (cw <= 0.05f)
			continue;

		const float tx = arrow->center[0] + arrow->normal[0] * arrow->len;
		const float ty = arrow->center[1] + arrow->normal[1] * arrow->len;
		const float tz = arrow->center[2] + arrow->normal[2] * arrow->len;

		const float nx = m[0] * tx + m[4] * ty + m[8] * tz + m[12];
		const float ny = m[1] * tx + m[5] * ty + m[9] * tz + m[13];
		const float nw = m[3] * tx + m[7] * ty + m[11] * tz + m[15];

		if (nw <= 0.05f)
			continue;

		const float sx0 = (cx / cw * 0.5f + 0.5f) * (float) fb_w;
		const float sy0 = (cy / cw * 0.5f + 0.5f) * (float) fb_h;
		const float sx1 = (nx / nw * 0.5f + 0.5f) * (float) fb_w;
		const float sy1 = (ny / nw * 0.5f + 0.5f) * (float) fb_h;

		if ((sx0 < -64.0f && sx1 < -64.0f) || (sx0 > fb_w + 64.0f && sx1 > fb_w + 64.0f) ||
		    (sy0 < -64.0f && sy1 < -64.0f) || (sy0 > fb_h + 64.0f && sy1 > fb_h + 64.0f))
			continue;

		float *o = out + num * RT_DTAL_DEBUG_FLOATS_PER_ARROW;

		o[0] = sx0;
		o[1] = sy0;
		o[2] = sx1;
		o[3] = sy1;
		o[7] = 0.0f;

		switch (arrow->kind)
		{
		case RT_DTAL_DEBUG_KIND_NODE:
			o[4] = 0.25f;
			o[5] = 0.85f;
			o[6] = 1.0f;
			break;
		case RT_DTAL_DEBUG_KIND_MERGED:
			o[4] = 1.0f;
			o[5] = 0.45f;
			o[6] = 0.1f;
			break;
		case RT_DTAL_DEBUG_KIND_LINK:
			o[4] = 1.0f;
			o[5] = 0.55f;
			o[6] = 0.15f;
			o[7] = 1.0f;
			break;
		case RT_DTAL_DEBUG_KIND_INDIVIDUAL:
			o[4] = 0.35f;
			o[5] = 1.0f;
			o[6] = 0.35f;
			break;
		case RT_DTAL_DEBUG_KIND_PROJECTOR:
			o[4] = 1.0f;
			o[5] = 0.2f;
			o[6] = 1.0f;
			break;
		default:
			o[4] = (float) fabs (arrow->normal[0]);
			o[5] = (float) fabs (arrow->normal[1]);
			o[6] = (float) fabs (arrow->normal[2]);
			break;
		}

		num++;
	}

	return num;
}

static void RT_ScaleEmissiveLightColor (vec3_t color)
{
	VectorScale (color, RT_EMIS_INTENSITY_TO_RAW (CVAR_TO_FLOAT (rt_emis_light_intensity)), color);
	RT_FIXUP_LIGHT_INTENSITY (color, true);
}

/* rt_truelight 0 renders the original Quake light sources only (legacy entity lights,
   classic dlights, and model/sprite light_color spheres) and disables textured area
   lights -- the emissive-texture (TAL) lights -- entirely. rt_truelight 1 (default) and
   2 keep them on. rt_materials_only always keeps them on, as they are what that mode
   previews. */
static qboolean RT_AllowTexturedAreaLights (void)
{
	return CVAR_TO_BOOL (rt_materials_only) || CVAR_TO_FLOAT (rt_truelight) > 0.0f;
}

#define RT_DTAL_BURIED_CACHE 1024

typedef struct
{
	vec3_t   center;
	vec3_t   normal;
	float    clearance;
	qboolean buried;
} rt_dtal_buried_entry_t;

typedef struct
{
	uint32_t                generation;
	rt_dtal_buried_entry_t  entries[RT_DTAL_BURIED_CACHE];
} rt_dtal_buried_cache_t;

static atomic_uint32_t rt_dtal_buried_generation;
static THREAD_LOCAL rt_dtal_buried_cache_t rt_dtal_buried_cache;

static atomic_uint32_t rt_buried_traces;
static atomic_uint32_t rt_buried_hits;
static atomic_uint32_t rt_buried_model_traces;
static atomic_uint32_t rt_buried_model_hits;

static rt_dtal_buried_entry_t *RT_BuriedCacheEntry (size_t index)
{
	const uint32_t buried_gen = RT_LoadNonZeroGeneration (&rt_dtal_buried_generation);
	if (RT_CacheGenerationStale (rt_dtal_buried_cache.generation, buried_gen))
	{
		memset (rt_dtal_buried_cache.entries, 0, sizeof (rt_dtal_buried_cache.entries));
		rt_dtal_buried_cache.generation = buried_gen;
	}

	return &rt_dtal_buried_cache.entries[index];
}

static void RT_BuriedCacheReset (void)
{
	RT_BumpNonZeroGeneration (&rt_dtal_buried_generation);

	Atomic_StoreUInt32 (&rt_buried_traces, 0);
	Atomic_StoreUInt32 (&rt_buried_hits, 0);
	Atomic_StoreUInt32 (&rt_buried_model_traces, 0);
	Atomic_StoreUInt32 (&rt_buried_model_hits, 0);
}

static unsigned int RT_BuriedHash (const float *center, const float *normal, float clearance)
{
	unsigned int h = 2166136261u;

	for (int i = 0; i < 3; i++)
	{
		unsigned int bits;

		memcpy (&bits, &center[i], sizeof (bits));
		h = (h ^ bits) * 16777619u;

		memcpy (&bits, &normal[i], sizeof (bits));
		h = (h ^ bits) * 16777619u;
	}

	{
		unsigned int bits;

		memcpy (&bits, &clearance, sizeof (bits));
		h = (h ^ bits) * 16777619u;
	}

	return h % RT_DTAL_BURIED_CACHE;
}

static qboolean RT_LightBuried (vec3_t center, const float *normal, float clearance, qboolean *traced)
{
	vec3_t                  n = {normal[0], normal[1], normal[2]};
	rt_dtal_buried_entry_t *entry = RT_BuriedCacheEntry (RT_BuriedHash (center, n, clearance));

	if (entry->clearance == clearance && VectorCompare (entry->center, center) && VectorCompare (entry->normal, n))
	{
		*traced = false;
		return entry->buried;
	}

	vec3_t  start, end;
	trace_t trace;

	VectorMA (center, 0.5f, n, start);
	VectorMA (center, 0.5f + clearance, n, end);

	memset (&trace, 0, sizeof (trace));
	trace.fraction = 1.0f;
	trace.allsolid = true;

	SV_RecursiveHullCheck (cl.worldmodel->hulls, start, end, &trace, CONTENTMASK_ANYSOLID);

	*traced = true;

	const qboolean buried = trace.startsolid || trace.allsolid || trace.fraction < 1.0f;

	VectorCopy (center, entry->center);
	VectorCopy (n, entry->normal);
	entry->clearance = clearance;
	entry->buried    = buried;

	return buried;
}

static void RT_DtalGroups_Feed (const QrTexturedAreaLightUploadInfo *light_info, gltexture_t *light_tex,
                                const msurface_t *surf);

static void RT_UploadEmissiveLight (const QrTexturedAreaLightUploadInfo *light_info, qboolean is_static_geom,
                                    const msurface_t *surf, gltexture_t *light_tex)
{
	if (!is_static_geom)
	{
		if (!RT_LightBudgetTake (1))
		{
			return;
		}

		Atomic_AddUInt32 (&rt_emis_stats.dynamic, 1);

		QrTexturedAreaLightUploadInfo li = *light_info;
		RT_ScaleEmissiveLightColor (li.color.data);

		/* Same clamp as a stored light gets: without it a light dimmed to nothing by its
		   animation frame falls below the keep threshold of the light manager and is dropped
		   from the light array, which costs the cluster lists an id they name. */
		RT_KeepEmissiveLightColor (li.color.data);

		vec3_t center;
		RT_TexturedAreaLightCenter (&li, center);

		const float clearance = CVAR_TO_FLOAT (rt_dtal_clearance);

		if (clearance > 0.0f)
		{
			qboolean       traced = false;
			const qboolean buried = RT_LightBuried (center, li.normal.data, clearance, &traced);

			if (traced)
			{
				if (surf == NULL)
					Atomic_AddUInt32 (&rt_buried_model_traces, 1);
				else
					Atomic_AddUInt32 (&rt_buried_traces, 1);
			}
			else
			{
				if (surf == NULL)
					Atomic_AddUInt32 (&rt_buried_model_hits, 1);
				else
					Atomic_AddUInt32 (&rt_buried_hits, 1);
			}

			if (buried)
			{
				Atomic_AddUInt32 (&rt_emis_stats.buried, 1);
				RT_LightBudgetRelease (1);
				return;
			}
		}

		QrResult r = qrUploadTexturedAreaLight (vulkan_globals.instance, &li);
		QR_CHECK (r);

		if (CVAR_TO_FLOAT (rt_dtal_debug) == 1.0f)
		{
			RT_EmitEmissiveWirePolygon (&li);
		}
		else if (CVAR_TO_FLOAT (rt_dtal_debug) == 2.0f)
		{
			RT_DtalDebugAdd (center, li.normal.data, li.area, li.projector > 0.5f);
		}
	}
	else
	{
		const float clearance = CVAR_TO_FLOAT (rt_dtal_clearance);

		if (clearance > 0.0f)
		{
			vec3_t         center;
			qboolean       traced = false;
			RT_TexturedAreaLightCenter (light_info, center);

			if (RT_LightBuried (center, light_info->normal.data, clearance, &traced))
			{
				Atomic_AddUInt32 (&rt_emis_stats.buried, 1);
				return;
			}

			if (traced)
				Atomic_AddUInt32 (&rt_buried_traces, 1);
			else
				Atomic_AddUInt32 (&rt_buried_hits, 1);
		}

		RT_DtalGroups_Feed (light_info, light_tex, surf);

		if (rt_wldlights_emissive_count < MAX_WORLDLIGHTS_COUNT)
		{
			const int index = rt_wldlights_emissive_count++;
			rt_wldlights_emissive[index]      = *light_info;
			rt_wldlights_emissive_surf[index] = surf;
			rt_wldlights_emissive_tex[index]  = light_tex;
			/* The stored light does not move, so the center it is placed by is derived here and
			   not once per frame. */
			RT_TexturedAreaLightCenter (&rt_wldlights_emissive[index], rt_wldlights_emissive_center[index]);
			Atomic_AddUInt32 (&rt_emis_stats.static_queued, 1);
			if (light_info->projector > 0.5f)
				Atomic_AddUInt32 (&rt_emis_stats.projector, 1);
		}
		else
		{
			Atomic_AddUInt32 (&rt_emis_stats.static_dropped, 1);

			static qboolean warned = false;
			if (!warned)
			{
				warned = true;
				Con_DWarning ("RT: emissive world lights exceeded MAX_WORLDLIGHTS_COUNT (%i)\n",
				              MAX_WORLDLIGHTS_COUNT);
			}
		}
	}
}

static float RT_SurfaceLightStyleScale (const msurface_t *surf, const vec3_t center)
{
	const float reach = CVAR_TO_FLOAT (rt_light_styles_reach);
	float       scale = 1.0f;
	qboolean    dims  = false;

	for (int i = 0; i < MAXLIGHTMAPS && surf->styles[i] != 255; i++)
	{
		const int style = surf->styles[i];
		/* The style value is 8.8 fixed point. Normalised here so that the dimmest style
		   wins by comparison, exactly as the shader picks it for the visible material. */
		const float value = (float)d_lightstylevalue[style] * (1.0f / 256.0f);

		if (value >= 255.5f * (1.0f / 256.0f))
			continue;

		if (reach >= 0.0f)
		{
			const float dist = RT_NearestStyledLightDistance (style, center);

			if (dist < 0.0f || dist > reach)
				continue;
		}

		if (!dims || value < scale)
			scale = value;
		dims = true;
	}

	return dims ? scale : 1.0f;
}

/*
=================
RT_BuildWorldLightStyleAcceptance

Runs the reach test of RT_SurfaceLightStyleScale once per stored light and proxy and keeps the
answer.
=================
*/
static void RT_BuildWorldLightStyleAcceptance (void)
{
	const float reach = CVAR_TO_FLOAT (rt_light_styles_reach);

	memset (rt_wldlights_style_accepted, 0, sizeof (rt_wldlights_style_accepted));
	memset (rt_wldlights_proxy_style_accepted, 0, sizeof (rt_wldlights_proxy_style_accepted));

	for (int i = 0; i < rt_wldlights_emissive_count; i++)
	{
		const msurface_t *surf = rt_wldlights_emissive_surf[i];

		for (int k = 0; k < MAXLIGHTMAPS && surf->styles[k] != 255; k++)
		{
			if (reach < 0.0f)
			{
				/* No reach limit, every style of the surface is accepted. */
				rt_wldlights_style_accepted[i][k] = 1;
				continue;
			}

			const float dist = RT_NearestStyledLightDistance (surf->styles[k], rt_wldlights_emissive_center[i]);

			rt_wldlights_style_accepted[i][k] = (dist >= 0.0f && dist <= reach);
		}
	}

	for (int i = 0; i < rt_wldlights_proxy_world_count; i++)
	{
		const msurface_t *surf = rt_wldlights_proxy_surf[i];

		if (surf == NULL)
			continue;

		for (int k = 0; k < MAXLIGHTMAPS && surf->styles[k] != 255; k++)
		{
			if (reach < 0.0f)
			{
				rt_wldlights_proxy_style_accepted[i][k] = 1;
				continue;
			}

			const float dist = RT_NearestStyledLightDistance (surf->styles[k], rt_wldlights_proxy[i].position);

			rt_wldlights_proxy_style_accepted[i][k] = (dist >= 0.0f && dist <= reach);
		}
	}

	rt_wldlights_style_accepted_dirty = false;
	rt_wldlights_style_accepted_reach = reach;
}

/* RT_SurfaceLightStyleScale for a stored world light or proxy: the reach test is the cached
   answer, the style value is read per frame because it is what animates. */
static float RT_WorldLightStyleScale (const msurface_t *surf, const byte *accepted)
{
	float    scale = 1.0f;
	qboolean dims  = false;

	for (int k = 0; k < MAXLIGHTMAPS && surf->styles[k] != 255; k++)
	{
		const float value = (float)d_lightstylevalue[surf->styles[k]] * (1.0f / 256.0f);

		if (value >= 255.5f * (1.0f / 256.0f))
			continue;

		if (!accepted[k])
			continue;

		if (!dims || value < scale)
			scale = value;
		dims = true;
	}

	return dims ? scale : 1.0f;
}

static qboolean RT_IsStaticWorldSurface (const rt_uploadsurf_state_t *s)
{
	return s->model == cl.worldmodel && !s->is_warp && !s->is_animated;
}

typedef struct rt_emissive_params_s
{
	QrMaterial material;
	float      meanEmiss;
	float      angleInner;
	float      angleOuter;
	qboolean   projector;
	qboolean   light_shafts;
	float      light_shafts_power;
	float      light_shafts_distance;
	float      light_shafts_falloff;
	vec3_t     color;
	/* The texture glows over part of itself, so the light is built from polygons over those
	   extents instead of from the whole surface. */
	qboolean   glow;
	float      glow_uvmin[2];
	float      glow_uvmax[2];
	float      glow_mean;
} rt_emissive_params_t;

static void RT_FillDtalParentLightShafts (QrDtalGroupUploadInfo *parent, const rt_emissive_params_t *params)
{
	parent->lightShafts = params->light_shafts ? 1 : 0;
	parent->lightShaftsPower = params->light_shafts_power;
	parent->lightShaftsDistance = q_max (0.0f, params->light_shafts_distance);
	parent->lightShaftsFalloff = q_max (0.01f, params->light_shafts_falloff);
}

static void RT_FillAreaLightShafts (QrTexturedAreaLightUploadInfo *li, const rt_emissive_params_t *params)
{
	li->lightShafts = params->light_shafts ? 1 : 0;
	li->lightShaftsPower = params->light_shafts_power;
	li->lightShaftsDistance = q_max (0.0f, params->light_shafts_distance);
	li->lightShaftsFalloff = q_max (0.01f, params->light_shafts_falloff);
}

static qboolean RT_EmitEmissiveProxyLight (uint64_t uniqueID, const char *name, const vec3_t center,
                                           const vec3_t normal, const vec3_t offset, float area,
                                           const vec3_t color, const rt_emissive_params_t *params,
                                           float modelSize, qboolean is_static)
{
	rt_emitter_light_t  local;
	rt_emitter_light_t *light;
	vec3_t              position, direction;
	qboolean            traced;
	float               radius;
	int                 tries;

	if (!(area > 0.0f) || !isfinite (area))
		return false;

	/* An emitter is small enough to become a dlight only while the switch says so; off, the
	   thresholds drop their emitters the way they always did. */
	if (!CVAR_TO_BOOL (rt_dtal_proxy))
		return false;

	/* The equal-area sphere: the proxy carries the flux of the patches it stands for. */
	radius = sqrtf (area / 12.566370614f);

	if (radius < 1.0f)
		radius = 1.0f;

	VectorAdd (center, offset, position);
	VectorCopy (normal, direction);

	if (VectorNormalize (direction) <= 0.0f)
	{
		direction[0] = 0.0f;
		direction[1] = 0.0f;
		direction[2] = 1.0f;
	}

	/* A proxy that landed inside a wall walks out along its own normal; bounded, so a point
	   that cannot settle does not walk the map. */
	for (tries = 0; tries < 4; tries++)
	{
		traced = false;

		if (!RT_LightBuried (position, direction, radius, &traced))
			break;

		VectorMA (position, radius, direction, position);
	}

	if (is_static)
	{
		if (rt_wldlights_proxy_count >= RT_WLDPROXY_MAX)
		{
			Atomic_AddUInt32 (&rt_emis_stats.proxy_dropped, 1);
			return false;
		}

		light = &rt_wldlights_proxy[rt_wldlights_proxy_count++];
	}
	else
	{
		light = &local;
	}

	memset (light, 0, sizeof (*light));
	light->name = name;
	light->uniqueID = uniqueID;
	light->kind = RT_LIGHT_KIND_MAP;
	light->intensity = 1.0f;
	light->style = -1;
	VectorCopy (position, light->position);
	VectorCopy (color, light->color);

	/* The emitter's radius is metric. A light of a model states it the way the model's own
	   dlight does -- as a fraction of the model the resolver multiplies back -- so the size
	   slider means the same thing for a proxy as for the dlight the model would have cast. */
	if (modelSize > 0.0f)
	{
		light->modelSize = modelSize;
		light->radius = QUAKEUNIT_TO_METRIC (radius) / modelSize;
	}
	else
	{
		light->radius = QUAKEUNIT_TO_METRIC (radius);
	}

	if (params != NULL)
	{
		light->light_shafts = params->light_shafts;
		light->light_shafts_power = params->light_shafts_power;
		light->light_shafts_distance = params->light_shafts_distance;
		light->light_shafts_falloff = params->light_shafts_falloff;

		/* A source that casts in a cone keeps it: the proxy turns into a spot looking the way the
		   patches it stands for face, with the cone the source's material asks for. */
		if (params->angleOuter > 0.0f && params->angleOuter <= 1.5707963f)
		{
			light->spot = true;
			VectorCopy (direction, light->direction);
			light->angleInner = params->angleInner;
			light->angleOuter = params->angleOuter;
		}
	}

	if (!is_static)
		RT_LIGHT_Emit (light);

	Atomic_AddUInt32 (&rt_emis_stats.proxy, 1);

	return true;
}

static qboolean RT_EmissiveLightParamsForTex(gltexture_t *light_tex, rt_emissive_params_t *p)
{
	if (!light_tex || !light_tex->rtislight)
		return false;

	if (!(light_tex->rtlightgain > 0.0f))
		return false;

	/* Whether a mask is there is a question about the material, not about how bright the mask is:
	   a mask that is black everywhere is still there, and the light built from it emits nothing
	   instead of glowing evenly over its whole polygon. */
	const qboolean has_mask = light_tex->rtemissivetex;

	/* The luma factors scale how brightly the surface glows; the light itself answers to
	   light_brightness. Where a texture carries them it also carries a second mask, the shape
	   with none of the factors folded in, and that is the one the light reads. */
	const qboolean shape_split = has_mask && light_tex->rtlightmaterial != QR_NULL_HANDLE;
	const float    mean_base   = shape_split ? light_tex->rtemissivemeanbaseraw : light_tex->rtemissivemeanbase;

	if (!light_tex->rthaslightcolor && mean_base <= 0.0f)
		return false;

	/* The light has to glow where the surface glows, so a masked texture sends its material along
	   and the shader reads the mask at the point it sampled. Only a texture with no mask is
	   uniform over its polygon, and only there does meanEmiss describe the emission. */
	p->material  = has_mask ? (shape_split ? light_tex->rtlightmaterial : light_tex->rtmaterial) : QR_NO_MATERIAL;
	p->meanEmiss = has_mask ? (shape_split ? light_tex->rtemissivemeanraw : light_tex->rtemissivemean) : 1.0f;
	p->glow      = false;
	p->glow_mean = p->meanEmiss;
	p->angleInner = light_tex->rtemisangleinner;
	p->angleOuter = light_tex->rtemisangleouter;
	p->projector = light_tex->rtemisprojector;
	p->light_shafts = light_tex->rtlightshafts;
	p->light_shafts_power = q_max (0.0f, light_tex->rtlightshaftspower);
	p->light_shafts_distance = q_max (0.0f, light_tex->rtlightshaftsdistance);
	p->light_shafts_falloff = CLAMP (0.0f, light_tex->rtlightshaftsfalloff, 4.0f);

	if (light_tex->rthaslightcolor)
	{
		VectorCopy (light_tex->rtlightcolor, p->color);
	}
	else if (has_mask)
	{
		const float meanBase = mean_base > 1e-6f ? mean_base : 1e-6f;

		if (shape_split)
			VectorScale (light_tex->rtemissivecolorraw, 1.0f / meanBase, p->color);
		else
			VectorScale (light_tex->rtemissivecolor, 1.0f / meanBase, p->color);
	}
	else
	{
		VectorCopy (light_tex->rtemissivecolor, p->color);
	}

	if (has_mask && light_tex->rtemissiveglowtex && light_tex->rtemisglowfrac > 1e-6f)
	{
		p->glow          = true;
		p->glow_uvmin[0] = light_tex->rtemisuvmin[0];
		p->glow_uvmin[1] = light_tex->rtemisuvmin[1];
		p->glow_uvmax[0] = light_tex->rtemisuvmax[0];
		p->glow_uvmax[1] = light_tex->rtemisuvmax[1];
		/* Area mean over the glow extents: the polygon lights cover only those, so they carry
		   the emission the whole surface would have had over the glowing part. */
		p->glow_mean     = shape_split ? light_tex->rtemissivemeanraw / light_tex->rtemisglowfrac
		                               : light_tex->rtemissiveglow;
	}

	return true;
}

static qboolean RT_TextureRingHasLight (texture_t *start)
{
	rt_emissive_params_t params;

	for (texture_t *t = start; t != NULL; t = t->anim_next)
	{
		if (t->gltexture && RT_EmissiveLightParamsForTex (t->gltexture, &params))
			return true;

		if (!t->anim_next || t->anim_next == start)
			break;
	}

	return false;
}

static qboolean RT_BrushSurfaceCanEmitLight (const msurface_t *surf)
{
	texture_t *t = (surf && surf->texinfo) ? surf->texinfo->texture : NULL;

	if (!t)
		return false;

	if (RT_TextureRingHasLight (t))
		return true;

	if (t->alternate_anims && RT_TextureRingHasLight (t->alternate_anims))
		return true;

	return false;
}

/*
=================
RT_CanonicalLightTex

The frame of an animated texture the emissive light (and its light styles) is built from, or NULL
when the texture cannot host a light. The light is collected anew every frame
(RT_CollectWorldEmissiveLights, RT_AddEmissiveLight), so the frame the light comes from must not
depend on cl.time: with R_TextureAnimation every animated texture in the map steps to the next
frame at the same instant (relative = (int)(cl.time * 10) % anim_total), so a time-dependent pick
makes the whole set of emissive lights change colour, change size or drop out together, which
shifts the light array and, with it, every cluster light list. See plan.md, the section on the flicker
of the whole scene.

alt selects the alternate animation the entity is currently in (ent->frame), which is a state change
and not an animation step, so it is kept. The frame inside that cycle is the first one that can host
a light, in ring order from the base texture.
=================
*/
static gltexture_t *RT_CanonicalLightTex (texture_t *base, int alt)
{
	if (alt && base && base->alternate_anims)
		base = base->alternate_anims;

	if (!base || !base->gltexture)
		return NULL;

	rt_emissive_params_t params;
	gltexture_t         *fallback = base->gltexture;

	for (texture_t *f = base; f; f = f->anim_next)
	{
		gltexture_t *ft = f->gltexture;

		if (ft && RT_EmissiveLightParamsForTex (ft, &params))
			return ft;

		if (ft && ft->rthasmaterial && !fallback->rthasmaterial)
			fallback = ft;

		if (!f->anim_next || f->anim_next == base)
			break;
	}

	return fallback;
}

/*
=================
RT_AnimatedLightTex

The frame of an animated texture the surface currently shows, resolved at cl.time, or the base
frame when the current frame cannot host a light. It is the time-dependent counterpart of
RT_CanonicalLightTex: it is read only to re-derive a stored light's emission per frame, never to
pick the light's identity or geometry, so the time dependency does not shift the light array.
=================
*/
static gltexture_t *RT_AnimatedLightTex (texture_t *base)
{
	if (!base || !base->gltexture)
		return NULL;

	gltexture_t *frame = R_TextureAnimation (base, 0)->gltexture;

	return (frame && frame->rthasmaterial) ? frame : base->gltexture;
}

#define RT_DTAL_MAX_GROUP_SOURCES 65536

typedef struct rt_dtal_source_s
{
	texture_t         *base_tex;
	gltexture_t       *canonical_tex;
	const msurface_t  *surf;
	rt_emissive_params_t params;
	float              reach;
	float              normal[3];
	uint8_t            styles[MAXLIGHTMAPS];
	uint8_t            accepted[MAXLIGHTMAPS];
	int                style_count;
} rt_dtal_source_t;

static rt_dtal_builder_t     *rt_dtal_builder;
static const rt_dtal_build_t *rt_dtal_build;
static rt_dtal_source_t      *rt_dtal_sources;
static int                    rt_dtal_source_count;
static int                    rt_dtal_source_capacity;

static QrDtalGroupUploadInfo *rt_dtal_parents;
static int                    rt_dtal_parent_capacity;
static QrDtalMemberUpload    *rt_dtal_members;
static int                    rt_dtal_member_capacity;
static int32_t               *rt_dtal_parent_source;
static int                    rt_dtal_parent_source_capacity;
static int                   *rt_dtal_group_proxy;
static int                    rt_dtal_group_proxy_capacity;

static qboolean rt_dtal_groups_active;
static qboolean rt_dtal_groups_failed;
static qboolean rt_dtal_groups_rebuild_pending;

static int rt_dtal_group_inputs;
static int rt_dtal_group_oversized;
static int rt_dtal_group_budget_refused;
static int rt_dtal_group_builds;
static int rt_dtal_group_reuses;

static uint64_t rt_dtal_input_signature;
static uint64_t rt_dtal_build_signature;
static float    rt_dtal_build_spacing;
static float    rt_dtal_build_mode;

#define RT_DTAL_SIGNATURE_SEED 1469598103934665603ull

static uint64_t RT_DtalHashInput (uint64_t hash, const rt_dtal_input_t *input)
{
	const unsigned char *bytes = (const unsigned char *) input;

	for (size_t i = 0; i < sizeof (*input); i++)
	{
		hash ^= (uint64_t) bytes[i];
		hash *= 1099511628211ull;
	}

	return hash;
}

static int RT_DtalReserve (void **array, int *capacity, int needed, int elementSize)
{
	if (needed <= *capacity)
		return 1;

	int newCapacity = *capacity > 0 ? *capacity : 1024;

	while (newCapacity < needed)
	{
		if (newCapacity > (1 << 28))
			return 0;
		newCapacity *= 2;
	}

	void *grown = realloc (*array, (size_t)newCapacity * (size_t)elementSize);

	if (grown == NULL)
		return 0;

	memset ((unsigned char *)grown + (size_t)(*capacity) * (size_t)elementSize, 0,
	        (size_t)(newCapacity - *capacity) * (size_t)elementSize);

	*array = grown;
	*capacity = newCapacity;

	return 1;
}

static uint64_t RT_DtalMix (uint64_t hash, uint64_t value)
{
	hash ^= value + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
	return hash;
}

void RT_KeepEmissiveLightColor (vec3_t color);

#define RT_DTAL_LOD_TICK_BUDGET 256

static rt_dtal_lod_t       *rt_dtal_lod_state;
static rt_dtal_lod_input_t *rt_dtal_lod_inputs;
static int                  rt_dtal_lod_input_capacity;
static uint32_t            *rt_dtal_lod_visibility;
static int                  rt_dtal_lod_visibility_capacity;
static qboolean             rt_dtal_lod_active;
static qboolean             rt_dtal_lod_failed;
static qboolean             rt_dtal_lod_rebuild_pending;
static double               rt_dtal_lod_last_tick;
static int                  rt_dtal_lod_cursor;
static rt_dtal_lod_stats_t  rt_dtal_lod_last_stats;

typedef struct
{
	uint64_t uid;
	uint64_t stamp;
	uint32_t buried;
	uint32_t effective;
} rt_dtal_lod_node_state_t;

static rt_dtal_lod_node_state_t *rt_dtal_lod_node_states;
static int                       rt_dtal_lod_node_state_capacity;
static uint64_t                  rt_dtal_lod_node_generation = 1;
static uint8_t                  *rt_dtal_lod_group_merged;
static int                       rt_dtal_lod_group_merged_capacity;

static QrDtalGroupUploadInfo *rt_dtal_lod_upload_parents;
static int                    rt_dtal_lod_upload_parent_capacity;
static QrDtalMemberUpload    *rt_dtal_lod_upload_members;
static int                    rt_dtal_lod_upload_member_capacity;
static int                    rt_dtal_lod_upload_parent_count;
static int                    rt_dtal_lod_upload_member_count;

static int rt_dtal_lod_node_records;
static int rt_dtal_lod_group_records;
static int rt_dtal_lod_buried_refused;

void RT_DtalLodRequestRebuild (void)
{
	rt_dtal_lod_rebuild_pending = true;
	rt_dtal_lod_failed = false;
}

static qboolean RT_DtalSourceStyleAnimates (const rt_dtal_source_t *source)
{
	for (int i = 0; i < source->style_count; i++)
	{
		if (!source->accepted[i])
			continue;

		const int style = source->styles[i];

		if (style < 0 || style >= MAX_LIGHTSTYLES)
			continue;

		const lightstyle_t *ls = &cl_lightstyle[style];

		for (int j = 1; j < ls->length; j++)
		{
			if (ls->map[j] != ls->map[0])
				return true;
		}
	}

	return false;
}

static void RT_DtalLod_MakeConfig (rt_dtal_lod_config_t *config)
{
	memset (config, 0, sizeof (*config));
	config->startDistance = CVAR_TO_FLOAT (rt_dtal_lod_start);
	config->screenAngleDeg = CVAR_TO_FLOAT (rt_dtal_lod_screen);
	config->maxBands = (int) CVAR_TO_FLOAT (rt_dtal_lod_maxbands);
	config->offscreenShift = (int) CVAR_TO_FLOAT (rt_dtal_lod_offscreen);
	config->hysteresis = CVAR_TO_FLOAT (rt_dtal_lod_hysteresis);
	config->dwellSeconds = CVAR_TO_FLOAT (rt_dtal_lod_dwell);
}

static void RT_DtalLod_ResetState (void)
{
	if (rt_dtal_lod_state != NULL)
		RT_Dtal_Lod_Reset (rt_dtal_lod_state);

	rt_dtal_lod_active = false;
	rt_dtal_lod_failed = false;
	rt_dtal_lod_rebuild_pending = false;
	rt_dtal_lod_last_tick = 0.0;
	rt_dtal_lod_cursor = 0;
	memset (&rt_dtal_lod_last_stats, 0, sizeof (rt_dtal_lod_last_stats));

	if (rt_dtal_lod_group_merged != NULL && rt_dtal_lod_group_merged_capacity > 0)
		memset (rt_dtal_lod_group_merged, 0, (size_t) rt_dtal_lod_group_merged_capacity * sizeof (uint8_t));

	rt_dtal_lod_node_records = 0;
	rt_dtal_lod_group_records = 0;
	rt_dtal_lod_buried_refused = 0;
	rt_dtal_lod_node_generation++;
}

static void RT_DtalLod_BuildHierarchy (void)
{
	rt_dtal_lod_rebuild_pending = false;
	rt_dtal_lod_active = false;

	if (rt_dtal_lod_state == NULL)
		rt_dtal_lod_state = RT_Dtal_Lod_Create ();

	if (rt_dtal_lod_state == NULL || rt_dtal_build == NULL)
		return;

	const int groupCount = rt_dtal_build->groupCount;

	if (!RT_DtalReserve ((void **) &rt_dtal_lod_inputs, &rt_dtal_lod_input_capacity, groupCount,
	                     (int) sizeof (rt_dtal_lod_input_t)) ||
	    !RT_DtalReserve ((void **) &rt_dtal_lod_visibility, &rt_dtal_lod_visibility_capacity, groupCount,
	                     (int) sizeof (uint32_t)))
	{
		Con_DWarning ("RT: the DTAL LOD state could not be allocated; the merges stay off\n");
		return;
	}

	for (int gi = 0; gi < groupCount; gi++)
	{
		const rt_dtal_group_t  *group = &rt_dtal_build->groups[gi];
		const rt_dtal_source_t *source = &rt_dtal_sources[rt_dtal_parent_source[gi]];
		rt_dtal_lod_input_t    *input = &rt_dtal_lod_inputs[gi];

		memset (input, 0, sizeof (*input));

		input->uid = group->uid;
		input->emissionKey = group->emissionKey;
		input->styleKey = group->styleKey;
		input->axis = group->axis;
		input->passClass = 0u;
		VectorCopy (group->center, input->origin);
		VectorCopy (source->normal, input->normal);
		input->area = group->area;
		input->power = group->refPower;
		input->boundsRadius = group->boundsRadius;

		if (source->params.projector || source->params.light_shafts ||
		    (rt_dtal_group_proxy != NULL && rt_dtal_group_proxy[gi] >= 0) ||
		    RT_DtalSourceStyleAnimates (source))
			input->flags |= RT_DTAL_LOD_INPUT_SINGLETON;
	}

	rt_dtal_lod_config_t config;
	RT_DtalLod_MakeConfig (&config);

	if (!RT_Dtal_Lod_Build (rt_dtal_lod_state, &config, rt_dtal_lod_inputs, groupCount))
	{
		Con_DWarning ("RT: the DTAL LOD hierarchy refused this map (start %g, screen %g, bands %i); "
		              "the merges stay off\n",
		              config.startDistance, config.screenAngleDeg, config.maxBands);
		RT_Dtal_Lod_Reset (rt_dtal_lod_state);
		rt_dtal_lod_failed = true;
		return;
	}

	rt_dtal_lod_active = true;
	rt_dtal_lod_last_tick = 0.0;
	rt_dtal_lod_cursor = 0;
	memset (&rt_dtal_lod_last_stats, 0, sizeof (rt_dtal_lod_last_stats));
	rt_dtal_lod_node_generation++;
}

static void RT_DtalLod_MakeMemberQuad (const rt_dtal_lod_node_t *node, QrDtalMemberUpload *member)
{
	const float nx = node->normal[0];
	const float ny = node->normal[1];
	const float nz = node->normal[2];
	const float ax = (float) fabs (nx);
	const float ay = (float) fabs (ny);
	const float az = (float) fabs (nz);
	float       rx = 0.0f, ry = 0.0f, rz = 0.0f;
	vec3_t      tangentA, tangentB;

	if (ax <= ay && ax <= az)
		rx = 1.0f;
	else if (ay <= az)
		ry = 1.0f;
	else
		rz = 1.0f;

	tangentA[0] = ny * rz - nz * ry;
	tangentA[1] = nz * rx - nx * rz;
	tangentA[2] = nx * ry - ny * rx;

	float length = (float) sqrt ((double) (tangentA[0] * tangentA[0] + tangentA[1] * tangentA[1] + tangentA[2] * tangentA[2]));

	if (!(length > 1e-6f))
	{
		tangentA[0] = 1.0f;
		tangentA[1] = 0.0f;
		tangentA[2] = 0.0f;
		length = 1.0f;
	}

	tangentA[0] /= length;
	tangentA[1] /= length;
	tangentA[2] /= length;

	tangentB[0] = ny * tangentA[2] - nz * tangentA[1];
	tangentB[1] = nz * tangentA[0] - nx * tangentA[2];
	tangentB[2] = nx * tangentA[1] - ny * tangentA[0];

	const float side = (float) sqrt ((double) (node->area > 0.0f ? node->area : 1.0f));

	memset (member, 0, sizeof (*member));

	for (int i = 0; i < 3; i++)
	{
		member->A.data[i] = tangentA[i] * side;
		member->B.data[i] = tangentB[i] * side;
		member->C.data[i] = node->center[i] - 0.5f * (member->A.data[i] + member->B.data[i]);
		member->normal.data[i] = node->normal[i];
	}

	member->area = node->area;
	member->numVerts = 4.0f;
	member->prob = 1.0f;
	member->marginalProb = 1.0f;
	member->aliasIndex = 0;
	member->uv[0].data[0] = 0.0f;
	member->uv[0].data[1] = 0.0f;
	member->uv[1].data[0] = 1.0f;
	member->uv[1].data[1] = 0.0f;
	member->uv[2].data[0] = 1.0f;
	member->uv[2].data[1] = 1.0f;
	member->uv[3].data[0] = 0.0f;
	member->uv[3].data[1] = 1.0f;
}

static void RT_DtalLod_BuildEffective (void)
{
	const uint32_t nodeCount = RT_Dtal_Lod_NodeCount (rt_dtal_lod_state);
	const int      groupCount = rt_dtal_build != NULL ? rt_dtal_build->groupCount : 0;

	if (!RT_DtalReserve ((void **) &rt_dtal_lod_node_states, &rt_dtal_lod_node_state_capacity, (int) nodeCount,
	                     (int) sizeof (rt_dtal_lod_node_state_t)) ||
	    !RT_DtalReserve ((void **) &rt_dtal_lod_group_merged, &rt_dtal_lod_group_merged_capacity, groupCount,
	                     (int) sizeof (uint8_t)))
		return;

	if (groupCount > 0)
		memset (rt_dtal_lod_group_merged, 0, (size_t) groupCount * sizeof (uint8_t));

	rt_dtal_lod_buried_refused = 0;

	const rt_dtal_lod_node_t *nodes = RT_Dtal_Lod_Nodes (rt_dtal_lod_state);
	const uint32_t           *members = RT_Dtal_Lod_Members (rt_dtal_lod_state);
	const float               clearance = CVAR_TO_FLOAT (rt_dtal_clearance);

	(void)members;
	for (uint32_t n = 0; n < nodeCount; n++)
	{
		const rt_dtal_lod_node_t *node = &nodes[n];
		rt_dtal_lod_node_state_t *state = &rt_dtal_lod_node_states[n];

		state->effective = 1;

		if (clearance > 0.0f)
		{
			const qboolean traceCached = state->stamp == rt_dtal_lod_node_generation && state->uid == node->uid;
			qboolean       buried = 0;

			if (traceCached)
			{
				buried = state->buried != 0;
			}
			else
			{
				vec3_t   center;
				qboolean traced = false;

				VectorCopy (node->center, center);

				buried = RT_LightBuried (center, node->normal, clearance, &traced);
				state->buried = buried;
			}

			if (buried)
			{
				state->effective = 0;
				rt_dtal_lod_buried_refused++;
			}
		}

		state->uid = node->uid;
		state->stamp = rt_dtal_lod_node_generation;

		if (state->effective)
		{
			for (uint32_t m = 0; m < node->memberCount; m++)
				rt_dtal_lod_group_merged[members[node->firstMember + m]] = 1;
		}
	}
}

static qboolean RT_DtalGroupIsUnmergedNonProxy (int gi)
{
	if (rt_dtal_lod_group_merged != NULL && rt_dtal_lod_group_merged[gi])
		return false;
	if (rt_dtal_group_proxy != NULL && rt_dtal_group_proxy[gi] >= 0 &&
	    rt_dtal_group_proxy[gi] < rt_wldlights_proxy_count)
		return false;
	return true;
}

static void RT_AppendUnmergedLodGroups (int groupCount)
{
	for (int gi = 0; gi < groupCount; gi++)
	{
		if (!RT_DtalGroupIsUnmergedNonProxy (gi))
			continue;

		const rt_dtal_group_t *group = &rt_dtal_build->groups[gi];
		QrDtalGroupUploadInfo *parent = &rt_dtal_lod_upload_parents[rt_dtal_lod_upload_parent_count];

		*parent = rt_dtal_parents[gi];
		parent->memberBase = (uint32_t) rt_dtal_lod_upload_member_count;

		for (int32_t m = 0; m < group->memberCount; m++)
		{
			rt_dtal_lod_upload_members[rt_dtal_lod_upload_member_count + m] =
			    rt_dtal_members[group->firstMember + m];
		}

		rt_dtal_lod_upload_member_count += (int) group->memberCount;
		rt_dtal_lod_upload_parent_count++;
		rt_dtal_lod_group_records++;
	}
}

static int RT_DtalLod_BuildUpload (void)
{
	const uint32_t nodeCount = RT_Dtal_Lod_NodeCount (rt_dtal_lod_state);
	const int      groupCount = rt_dtal_build->groupCount;
	const int      memberBudget = rt_dtal_build->memberCount;

	rt_dtal_lod_upload_parent_count = 0;
	rt_dtal_lod_upload_member_count = 0;
	rt_dtal_lod_node_records = 0;
	rt_dtal_lod_group_records = 0;

	if (!RT_DtalReserve ((void **) &rt_dtal_lod_upload_parents, &rt_dtal_lod_upload_parent_capacity, groupCount,
	                     (int) sizeof (QrDtalGroupUploadInfo)) ||
	    !RT_DtalReserve ((void **) &rt_dtal_lod_upload_members, &rt_dtal_lod_upload_member_capacity, memberBudget,
	                     (int) sizeof (QrDtalMemberUpload)))
		return 0;

	const rt_dtal_lod_node_t *nodes = RT_Dtal_Lod_Nodes (rt_dtal_lod_state);
	const uint32_t           *members = RT_Dtal_Lod_Members (rt_dtal_lod_state);

	for (uint32_t n = 0; n < nodeCount; n++)
	{
		const rt_dtal_lod_node_state_t *state = &rt_dtal_lod_node_states[n];

		if (!state->effective)
			continue;

		const rt_dtal_lod_node_t *node = &nodes[n];
		QrDtalGroupUploadInfo    *parent = &rt_dtal_lod_upload_parents[rt_dtal_lod_upload_parent_count];
		double                    color[3] = { 0.0, 0.0, 0.0 };
		double                    meanEmiss = 0.0;
		double                    weight = 0.0;
		int                       first = -1;

		for (uint32_t m = 0; m < node->memberCount; m++)
		{
			const uint32_t               gi = members[node->firstMember + m];
			const QrDtalGroupUploadInfo *memberParent = &rt_dtal_parents[gi];
			const double                 w = (double) rt_dtal_build->groups[gi].refPower;

			if (first < 0)
				first = (int) gi;

			color[0] += w * (double) memberParent->color.data[0];
			color[1] += w * (double) memberParent->color.data[1];
			color[2] += w * (double) memberParent->color.data[2];
			meanEmiss += w * (double) memberParent->meanEmiss;
			weight += w;
		}

		if (first < 0)
			continue;

		if (!(weight > 0.0))
			weight = 1.0;

		memset (parent, 0, sizeof (*parent));

		parent->uniqueID = node->uid;
		parent->color.data[0] = (float) (color[0] / weight);
		parent->color.data[1] = (float) (color[1] / weight);
		parent->color.data[2] = (float) (color[2] / weight);
		RT_KeepEmissiveLightColor (parent->color.data);

		VectorCopy (node->center, parent->center.data);
		VectorCopy (node->normal, parent->normal.data);

		parent->material = rt_dtal_parents[first].material;
		parent->area = node->area;
		parent->meanEmiss = (float) (meanEmiss / weight);
		parent->angleInner = rt_dtal_parents[first].angleInner;
		parent->angleOuter = rt_dtal_parents[first].angleOuter;
		parent->projector = 0.0f;
		parent->lightShafts = rt_dtal_parents[first].lightShafts;
		parent->lightShaftsPower = rt_dtal_parents[first].lightShaftsPower;
		parent->lightShaftsDistance = rt_dtal_parents[first].lightShaftsDistance;
		parent->lightShaftsFalloff = rt_dtal_parents[first].lightShaftsFalloff;
		parent->reach = rt_dtal_parents[first].reach;
		parent->estimatedPower = node->power;
		parent->boundsRadius = node->boundsRadius;

		for (int i = 0; i < 3; i++)
		{
			parent->boundsMin.data[i] = node->center[i] - node->boundsRadius;
			parent->boundsMax.data[i] = node->center[i] + node->boundsRadius;
		}

		parent->memberBase = (uint32_t) rt_dtal_lod_upload_member_count;
		parent->memberCount = 1;

		RT_DtalLod_MakeMemberQuad (node, &rt_dtal_lod_upload_members[rt_dtal_lod_upload_member_count]);

		rt_dtal_lod_upload_member_count++;
		rt_dtal_lod_upload_parent_count++;
		rt_dtal_lod_node_records++;
	}

	RT_AppendUnmergedLodGroups (groupCount);

	return 1;
}

static void RT_DtalLod_Tick (void)
{
	if (!(CVAR_TO_FLOAT (rt_dtal_lod) > 0.0f))
	{
		if (rt_dtal_lod_active || rt_dtal_lod_failed || rt_dtal_lod_rebuild_pending)
			RT_DtalLod_ResetState ();

		return;
	}

	if (!rt_dtal_groups_active || rt_dtal_build == NULL)
	{
		if (rt_dtal_lod_active || rt_dtal_lod_failed || rt_dtal_lod_rebuild_pending)
			RT_DtalLod_ResetState ();

		return;
	}

	if (rt_dtal_lod_rebuild_pending || (!rt_dtal_lod_active && !rt_dtal_lod_failed))
		RT_DtalLod_BuildHierarchy ();

	if (!rt_dtal_lod_active)
		return;

	const double interval = (double) CVAR_TO_FLOAT (rt_dtal_lod_interval);

	if (rt_dtal_lod_last_tick != 0.0 && realtime - rt_dtal_lod_last_tick < interval)
		return;

	rt_dtal_lod_last_tick = realtime;

	const int groupCount = rt_dtal_build->groupCount;

	for (int gi = 0; gi < groupCount; gi++)
	{
		const rt_dtal_group_t *group = &rt_dtal_build->groups[gi];
		vec3_t                 boundsMin, boundsMax;

		VectorCopy (group->mins, boundsMin);
		VectorCopy (group->maxs, boundsMax);

		rt_dtal_lod_visibility[gi] = R_CullBox (boundsMin, boundsMax) ? RT_DTAL_LOD_OFF_FRUSTUM : RT_DTAL_LOD_VISIBLE;
	}

	rt_dtal_lod_config_t config;
	RT_DtalLod_MakeConfig (&config);

	const int transitions = RT_Dtal_Lod_Select (rt_dtal_lod_state, &config, rt_dtal_lod_inputs, groupCount,
	                                            rt_dtal_lod_visibility, r_refdef.vieworg, realtime,
	                                            RT_DTAL_LOD_TICK_BUDGET, &rt_dtal_lod_cursor);

	if (transitions >= 0)
	{
		const rt_dtal_lod_stats_t *stats = RT_Dtal_Lod_Stats (rt_dtal_lod_state);

		if (stats != NULL)
			rt_dtal_lod_last_stats = *stats;

		if (transitions > 0)
			rt_dtal_lod_node_generation++;

		RT_DtalLod_BuildEffective ();
	}
}

static uint64_t RT_DtalEmissionKey (const QrTexturedAreaLightUploadInfo *li, gltexture_t *light_tex,
                                    texture_t *base_tex)
{
	uint64_t hash = 0xCBF29CE484222325ull;

	hash = RT_DtalMix (hash, (uint64_t)(uintptr_t) base_tex);
	hash = RT_DtalMix (hash, (uint64_t)(uintptr_t) light_tex);
	hash = RT_DtalMix (hash, (uint64_t) li->material);
	hash = RT_DtalMix (hash, li->projector > 0.5f ? 1u : 0u);
	hash = RT_DtalMix (hash, (uint64_t)(int64_t)(li->angleInner * 1000.0f));
	hash = RT_DtalMix (hash, (uint64_t)(int64_t)(li->angleOuter * 1000.0f));
	hash = RT_DtalMix (hash, li->lightShafts != 0 ? 1u : 0u);
	hash = RT_DtalMix (hash, (uint64_t)(int64_t)(li->lightShaftsPower * 1000.0f));
	hash = RT_DtalMix (hash, (uint64_t)(int64_t)(li->lightShaftsDistance * 1000.0f));
	hash = RT_DtalMix (hash, (uint64_t)(int64_t)(li->lightShaftsFalloff * 1000.0f));

	if (li->projector > 0.5f)
		hash = RT_DtalMix (hash, li->uniqueID);

	return hash;
}

static uint32_t RT_DtalStyleKey (gltexture_t *light_tex, const msurface_t *surf, const vec3_t center,
                                 rt_dtal_source_t *source)
{
	source->style_count = 0;

	if (!CVAR_TO_BOOL (rt_light_styles) || surf == NULL)
		return 0;

	rt_light_t *ov = RT_LIGHT_Find (light_tex->name);

	if (ov && ov->has_style)
	{
		source->style_count = 1;
		source->styles[0] = (uint8_t) CLAMP (0, ov->style, 255);
		source->accepted[0] = 1;
		return (uint32_t) (0x10000u | source->styles[0]);
	}

	if (!light_tex->rtlightstyles)
		return 0;

	const float reach = CVAR_TO_FLOAT (rt_light_styles_reach);
	uint32_t    key = 0x20000u;

	for (int i = 0; i < MAXLIGHTMAPS && surf->styles[i] != 255; i++)
	{
		const int style = surf->styles[i];
		int       accepted = 1;

		if (reach >= 0.0f)
		{
			const float dist = RT_NearestStyledLightDistance (style, center);
			accepted = (dist >= 0.0f && dist <= reach);
		}

		source->styles[i] = (uint8_t) style;
		source->accepted[i] = (uint8_t) accepted;
		source->style_count = i + 1;
		key = (uint32_t) RT_DtalMix (key, (uint64_t) style | ((uint64_t) accepted << 8));
	}

	return key;
}

static float RT_DtalSourceStyleScale (const rt_dtal_source_t *source)
{
	if (!CVAR_TO_BOOL (rt_light_styles) || source->style_count == 0)
		return 1.0f;

	float    scale = 1.0f;
	qboolean dims = false;

	for (int i = 0; i < source->style_count; i++)
	{
		const float value = (float)d_lightstylevalue[source->styles[i]] * (1.0f / 256.0f);

		if (value >= 255.5f * (1.0f / 256.0f))
			continue;
		if (!source->accepted[i])
			continue;

		if (!dims || value < scale)
			scale = value;
		dims = true;
	}

	return dims ? scale : 1.0f;
}

static void RT_DtalGroups_BeginCollect (void)
{
	rt_dtal_groups_failed = false;
	rt_dtal_group_inputs = 0;
	rt_dtal_group_oversized = 0;
	rt_dtal_group_budget_refused = 0;
	rt_dtal_source_count = 0;
	rt_dtal_input_signature = RT_DTAL_SIGNATURE_SEED;

	if (rt_dtal_builder == NULL)
		rt_dtal_builder = RT_Dtal_BuilderCreate ();
	else
		RT_Dtal_BuilderResetInputs (rt_dtal_builder);
}

static void RT_DtalGroups_Feed (const QrTexturedAreaLightUploadInfo *light_info, gltexture_t *light_tex,
                                const msurface_t *surf)
{
	if (rt_dtal_builder == NULL || CVAR_TO_FLOAT (rt_dtal_groups) <= 0.0f)
		return;

	if (light_info->numVerts < 3 || light_info->numVerts > MAX_TEXTURED_AREA_LIGHT_VERTS)
		return;

	if (!(light_info->area > 0.0f) || !isfinite (light_info->area))
		return;

	if (rt_dtal_source_count >= RT_DTAL_MAX_GROUP_SOURCES)
	{
		rt_dtal_group_budget_refused++;
		return;
	}

	if (!RT_DtalReserve ((void **)&rt_dtal_sources, &rt_dtal_source_capacity, rt_dtal_source_count + 1,
	                     (int)sizeof (rt_dtal_source_t)))
	{
		rt_dtal_group_budget_refused++;
		return;
	}

	rt_dtal_source_t *source = &rt_dtal_sources[rt_dtal_source_count];
	memset (source, 0, sizeof (*source));

	source->base_tex = (surf != NULL && surf->texinfo != NULL) ? surf->texinfo->texture : NULL;
	source->canonical_tex = light_tex;
	source->surf = surf;
	source->params.material = light_info->material;
	source->params.meanEmiss = light_info->meanEmiss;
	source->params.angleInner = light_info->angleInner;
	source->params.angleOuter = light_info->angleOuter;
	source->params.projector = light_info->projector > 0.5f;
	source->params.light_shafts = light_info->lightShafts != 0;
	source->params.light_shafts_power = q_max (0.0f, light_info->lightShaftsPower);
	source->params.light_shafts_distance = q_max (0.0f, light_info->lightShaftsDistance);
	source->params.light_shafts_falloff =
		light_info->lightShaftsFalloff > 0.0f ? CLAMP (0.0f, light_info->lightShaftsFalloff, 4.0f) : 1.0f;
	VectorCopy (light_info->color.data, source->params.color);
	VectorCopy (light_info->normal.data, source->normal);
	source->reach = RT_LightReachStatic ();

	vec3_t center;
	RT_TexturedAreaLightCenter (light_info, center);

	const uint32_t styleKey = RT_DtalStyleKey (light_tex, surf, center, source);

	rt_dtal_input_t input;
	memset (&input, 0, sizeof (input));

	input.uid = light_info->uniqueID;
	input.emissionKey = RT_DtalEmissionKey (light_info, light_tex, source->base_tex);
	input.styleKey = styleKey;
	input.sourceIndex = (uint64_t) rt_dtal_source_count;
	VectorCopy (light_info->C.data, input.origin);
	VectorCopy (light_info->A.data, input.axisU);
	VectorCopy (light_info->B.data, input.axisV);
	VectorCopy (light_info->normal.data, input.normal);
	input.numVerts = light_info->numVerts;

	for (int i = 0; i < light_info->numVerts; i++)
	{
		input.uv[i][0] = light_info->uvVerts[i].data[0];
		input.uv[i][1] = light_info->uvVerts[i].data[1];
	}

	input.area = light_info->area;
	input.referenceWeight = light_info->meanEmiss;
	input.radiantPower = light_info->color.data[0] * 0.2125f + light_info->color.data[1] * 0.7154f +
	                     light_info->color.data[2] * 0.0721f;

	if (!RT_Dtal_BuilderAddInput (rt_dtal_builder, &input))
	{
		rt_dtal_group_budget_refused++;
		return;
	}

	rt_dtal_input_signature = RT_DtalHashInput (rt_dtal_input_signature, &input);
	rt_dtal_source_count++;
	rt_dtal_group_inputs++;
}

static void RT_DtalGroups_FillUpload (void)
{
	const rt_dtal_build_t *build = rt_dtal_build;

	const int groupCount = build->groupCount;
	const int memberCount = build->memberCount;

	if (!RT_DtalReserve ((void **)&rt_dtal_parents, &rt_dtal_parent_capacity, groupCount,
	                     (int)sizeof (QrDtalGroupUploadInfo)) ||
	    !RT_DtalReserve ((void **)&rt_dtal_members, &rt_dtal_member_capacity, memberCount,
	                     (int)sizeof (QrDtalMemberUpload)) ||
	    !RT_DtalReserve ((void **)&rt_dtal_parent_source, &rt_dtal_parent_source_capacity, groupCount,
	                     (int)sizeof (int32_t)) ||
	    !RT_DtalReserve ((void **)&rt_dtal_group_proxy, &rt_dtal_group_proxy_capacity, groupCount,
	                     (int)sizeof (int)))
	{
		rt_dtal_groups_failed = true;
		return;
	}

	for (int gi = 0; gi < groupCount; gi++)
	{
		const rt_dtal_group_t *group = &build->groups[gi];
		QrDtalGroupUploadInfo *parent = &rt_dtal_parents[gi];
		const int              sourceIndex = (int) group->sourceIndex;

		if (sourceIndex < 0 || sourceIndex >= rt_dtal_source_count)
		{
			rt_dtal_groups_failed = true;
			return;
		}

		const rt_dtal_source_t *source = &rt_dtal_sources[sourceIndex];

		memset (parent, 0, sizeof (*parent));

		parent->uniqueID = group->uid;
		VectorCopy (source->params.color, parent->color.data);
		VectorCopy (group->center, parent->center.data);
		VectorCopy (source->normal, parent->normal.data);
		VectorCopy (group->mins, parent->boundsMin.data);
		VectorCopy (group->maxs, parent->boundsMax.data);
		parent->material = source->params.material;
		parent->area = group->area;
		parent->meanEmiss = source->params.meanEmiss;
		parent->angleInner = source->params.angleInner;
		parent->angleOuter = source->params.angleOuter;
		parent->projector = source->params.projector ? 1.0f : 0.0f;
		RT_FillDtalParentLightShafts (parent, &source->params);
		parent->reach = source->reach;
		parent->estimatedPower = group->refPower;
		parent->boundsRadius = group->boundsRadius;
		parent->memberBase = (uint32_t) group->firstMember;
		parent->memberCount = (uint32_t) group->memberCount;

		rt_dtal_parent_source[gi] = sourceIndex;
		rt_dtal_group_proxy[gi] = -1;

		for (int mi = 0; mi < group->memberCount; mi++)
		{
			const int               index = group->firstMember + mi;
			const rt_dtal_member_t *member = &build->members[index];
			QrDtalMemberUpload     *dst = &rt_dtal_members[index];

			memset (dst, 0, sizeof (*dst));

			for (int k = 0; k < 3; k++)
			{
				dst->A.data[k] = member->A[k];
				dst->B.data[k] = member->B[k];
				dst->C.data[k] = member->C[k];
				dst->normal.data[k] = member->normal[k];
			}

			dst->area = member->area;
			dst->numVerts = (float) member->numVerts;

			for (int k = 0; k < MAX_TEXTURED_AREA_LIGHT_VERTS; k++)
			{
				dst->uv[k].data[0] = member->uv[k][0];
				dst->uv[k].data[1] = member->uv[k][1];
			}

			dst->prob = build->memberProb[index];
			dst->marginalProb = build->memberMarginal[index];
			dst->aliasIndex = build->memberAlias[index];
		}
	}
}

static void RT_DtalGroups_EmitProxies (void)
{
	if (!rt_dtal_groups_active || rt_dtal_build == NULL || rt_dtal_group_proxy == NULL)
		return;

	for (int gi = 0; gi < rt_dtal_build->groupCount; gi++)
	{
		const rt_dtal_group_t  *group = &rt_dtal_build->groups[gi];
		const rt_dtal_source_t *source = &rt_dtal_sources[rt_dtal_parent_source[gi]];

		rt_dtal_group_proxy[gi] = -1;

		if (CVAR_TO_BOOL (rt_dtal_proxy) && CVAR_TO_FLOAT (rt_dtal_minarea) > 0.0f &&
		    group->area < CVAR_TO_FLOAT (rt_dtal_minarea) &&
		    group->area >= q_min (CVAR_TO_FLOAT (rt_dtal_minarea), CVAR_TO_FLOAT (rt_dtal_proxy_minarea)))
		{
			vec3_t center = { 0.0f, 0.0f, 0.0f };
			vec3_t normal = { 0.0f, 0.0f, 0.0f };
			float  weight = 0.0f;

			for (int mi = 0; mi < group->memberCount; mi++)
			{
				const rt_dtal_member_t *member = &rt_dtal_build->members[group->firstMember + mi];
				const float             w = member->area * (member->refWeight > 0.0f ? member->refWeight : 1.0f);
				vec3_t                  member_center, member_normal;

				VectorCopy (member->center, member_center);
				VectorCopy (member->normal, member_normal);

				VectorMA (center, w, member_center, center);
				VectorMA (normal, w, member_normal, normal);
				weight += w;
			}

			if (weight > 0.0f)
			{
				vec3_t proxy_color;

				VectorScale (center, 1.0f / weight, center);

				VectorCopy (source->params.color, proxy_color);
				VectorScale (proxy_color, RT_DtalSourceStyleScale (source), proxy_color);

				if (RT_EmitEmissiveProxyLight (group->uid,
				                               source->canonical_tex ? source->canonical_tex->name : NULL,
				                               center, normal, vec3_origin, group->area, proxy_color,
				                               &source->params, 0.0f, true))
				{
					rt_dtal_group_proxy[gi] = rt_wldlights_proxy_count - 1;
				}
			}
		}
	}
}

static void RT_DtalGroups_Rebuild (void)
{
	const float mode = CVAR_TO_FLOAT (rt_dtal_groups);

	if (mode <= 0.0f || rt_dtal_builder == NULL)
	{
		rt_dtal_groups_active = false;
		rt_dtal_groups_failed = false;
		rt_dtal_groups_rebuild_pending = false;
		rt_dtal_build_signature = rt_dtal_input_signature;
		rt_dtal_build_mode = mode;
		return;
	}

	const float spacing = CVAR_TO_FLOAT (rt_dtal_spacing);

	if (!isfinite (spacing) || spacing <= 0.0f)
	{
		rt_dtal_groups_active = false;

		if (!(rt_dtal_groups_failed && rt_dtal_build_signature == rt_dtal_input_signature &&
		      rt_dtal_build_spacing == spacing && rt_dtal_build_mode == mode))
		{
			rt_dtal_groups_failed = true;
			Con_DWarning ("RT: rt_dtal_spacing %g is invalid; the DTAL groups are left off\n", spacing);
		}

		rt_dtal_build_signature = rt_dtal_input_signature;
		rt_dtal_build_spacing = spacing;
		rt_dtal_build_mode = mode;
		return;
	}

	/* The world draw path collects the static emissive set on every static-submit frame; the
	   geometry tables only have to be built when the collected inputs or the grid policy
	   actually differ from the installed generation. */
	if (!rt_dtal_groups_rebuild_pending && rt_dtal_build_signature == rt_dtal_input_signature &&
	    rt_dtal_build_spacing == spacing && rt_dtal_build_mode == mode)
	{
		rt_dtal_group_reuses++;
		return;
	}

	if (rt_dtal_group_budget_refused > 0)
	{
		rt_dtal_groups_active = false;
		rt_dtal_groups_failed = true;
		rt_dtal_groups_rebuild_pending = false;
		rt_dtal_build = NULL;
		rt_dtal_build_signature = rt_dtal_input_signature;
		rt_dtal_build_spacing = spacing;
		rt_dtal_build_mode = mode;
		Con_DWarning ("RT: the DTAL group collection was incomplete (%i refused); "
		              "the per-piece lights stay\n",
		              rt_dtal_group_budget_refused);
		return;
	}

	rt_dtal_groups_active = false;
	rt_dtal_groups_failed = false;
	rt_dtal_groups_rebuild_pending = false;
	rt_dtal_build_signature = rt_dtal_input_signature;
	rt_dtal_build_spacing = spacing;
	rt_dtal_build_mode = mode;

	const int groupBudget = (int) CVAR_TO_FLOAT (rt_dtal_maxgroups);

	RT_Dtal_BuilderSetGroupBudget (rt_dtal_builder, groupBudget);

	if (!RT_Dtal_BuilderBuild (rt_dtal_builder, spacing, mode >= 2.0f))
	{
		rt_dtal_groups_failed = true;
		Con_DWarning ("RT: DTAL grid grouping refused this map (inputs %i, group budget %i); "
		              "the per-piece lights stay\n",
		              rt_dtal_group_inputs, groupBudget);
		return;
	}

	rt_dtal_build = RT_Dtal_BuilderResult (rt_dtal_builder);

	if (rt_dtal_build == NULL || rt_dtal_build->memberCount > QR_DTAL_MAX_UPLOAD_MEMBERS)
	{
		const int members = rt_dtal_build != NULL ? rt_dtal_build->memberCount : 0;

		rt_dtal_groups_failed = true;
		rt_dtal_build = NULL;
		Con_DWarning ("RT: DTAL groups exceed the renderer member budget (%i); the per-piece lights stay\n",
		              members);
		return;
	}

	if (groupBudget > 0 && rt_dtal_build->groupCount > groupBudget)
	{
		const int groups = rt_dtal_build->groupCount;

		rt_dtal_groups_failed = true;
		rt_dtal_build = NULL;
		Con_DWarning ("RT: DTAL groups exceed the budget (%i of %i); the per-piece lights stay\n",
		              groups, groupBudget);
		return;
	}

	RT_DtalGroups_FillUpload ();

	if (rt_dtal_groups_failed)
	{
		rt_dtal_build = NULL;
		return;
	}

	rt_dtal_groups_active = true;
	rt_dtal_group_oversized = (int) rt_dtal_build->diag.oversizedPieces;
	rt_dtal_group_builds++;
	RT_DtalLodRequestRebuild ();
}

static void RT_DtalGroups_UpdateFrame (void)
{
	if (!rt_dtal_groups_active || rt_dtal_build == NULL)
		return;

	for (int gi = 0; gi < rt_dtal_build->groupCount; gi++)
	{
		const rt_dtal_group_t  *group = &rt_dtal_build->groups[gi];
		QrDtalGroupUploadInfo  *parent = &rt_dtal_parents[gi];
		const rt_dtal_source_t *source = &rt_dtal_sources[rt_dtal_parent_source[gi]];

		rt_emissive_params_t params = source->params;
		gltexture_t         *cur_tex = source->base_tex ? RT_AnimatedLightTex (source->base_tex) : NULL;

		if (cur_tex != NULL && cur_tex != source->canonical_tex)
		{
			rt_emissive_params_t frame_params;

			if (RT_EmissiveLightParamsForTex (cur_tex, &frame_params))
			{
				if ((frame_params.projector != params.projector) ||
				    ((frame_params.material != QR_NO_MATERIAL) != (params.material != QR_NO_MATERIAL)))
				{
					rt_dtal_groups_rebuild_pending = true;
				}
				else
				{
					params.material = frame_params.material;
					params.meanEmiss = frame_params.meanEmiss;
					params.angleInner = frame_params.angleInner;
					params.angleOuter = frame_params.angleOuter;
					params.light_shafts = frame_params.light_shafts;
					params.light_shafts_power = frame_params.light_shafts_power;
					params.light_shafts_distance = frame_params.light_shafts_distance;
					params.light_shafts_falloff = frame_params.light_shafts_falloff;
					VectorCopy (frame_params.color, params.color);
				}
			}
			else
			{
				VectorCopy (vec3_origin, params.color);
			}
		}

		vec3_t color;
		VectorCopy (params.color, color);
		VectorScale (color, RT_DtalSourceStyleScale (source), color);
		RT_ScaleEmissiveLightColor (color);

		parent->material = params.material;
		parent->meanEmiss = params.meanEmiss;
		parent->angleInner = params.angleInner;
		parent->angleOuter = params.angleOuter;
		parent->projector = params.projector ? 1.0f : 0.0f;
		RT_FillDtalParentLightShafts (parent, &params);
		parent->estimatedPower = group->refPower;

		if (rt_dtal_group_proxy != NULL && rt_dtal_group_proxy[gi] >= 0 &&
		    rt_dtal_group_proxy[gi] < rt_wldlights_proxy_count)
		{
			vec3_t proxy_color;

			VectorCopy (vec3_origin, parent->color.data);

			VectorCopy (params.color, proxy_color);
			VectorScale (proxy_color, RT_DtalSourceStyleScale (source), proxy_color);
			RT_KeepEmissiveLightColor (proxy_color);
			VectorCopy (proxy_color, rt_wldlights_proxy[rt_dtal_group_proxy[gi]].color);
		}
		else
		{
			RT_KeepEmissiveLightColor (color);
			VectorCopy (color, parent->color.data);
		}
	}
}

static void RT_DtalGroups_Register (qboolean lodUploaded)
{
	if (!rt_dtal_groups_active || rt_dtal_build == NULL)
		return;

	if (lodUploaded && rt_dtal_lod_state != NULL)
	{
		const rt_dtal_lod_node_t *nodes = RT_Dtal_Lod_Nodes (rt_dtal_lod_state);
		const uint32_t            nodeCount = RT_Dtal_Lod_NodeCount (rt_dtal_lod_state);
		const uint32_t           *members = RT_Dtal_Lod_Members (rt_dtal_lod_state);

		for (uint32_t n = 0; n < nodeCount; n++)
		{
			const rt_dtal_lod_node_state_t *state = &rt_dtal_lod_node_states[n];

			if (!state->effective)
				continue;

			const rt_dtal_lod_node_t *node = &nodes[n];
			const float               reach = rt_dtal_parents[members[node->firstMember]].reach;

			RT_LightGridReachAdd (node->uid, reach);
		}
	}

	for (int gi = 0; gi < rt_dtal_build->groupCount; gi++)
	{
		const rt_dtal_group_t  *group = &rt_dtal_build->groups[gi];
		const rt_dtal_source_t *source = &rt_dtal_sources[rt_dtal_parent_source[gi]];

		if (lodUploaded && rt_dtal_lod_group_merged != NULL &&
		    rt_dtal_lod_group_merged[gi])
			continue;

		if (rt_dtal_group_proxy != NULL && rt_dtal_group_proxy[gi] >= 0 &&
		    rt_dtal_group_proxy[gi] < rt_wldlights_proxy_count)
			continue;

		RT_LightGridReachAdd (group->uid, source->reach);
	}
}

static qboolean RT_DtalLodGroupMerged (int gi)
{
	return rt_dtal_lod_active && rt_dtal_lod_group_merged != NULL && rt_dtal_lod_group_merged[gi] != 0;
}

static void RT_DtalLodDebugWireNode (const rt_dtal_lod_node_t *node, int *drawn)
{
	QrDtalMemberUpload            up;
	QrTexturedAreaLightUploadInfo li = {0};

	RT_DtalLod_MakeMemberQuad (node, &up);

	for (int k = 0; k < 3; k++)
	{
		li.A.data[k] = up.A.data[k];
		li.B.data[k] = up.B.data[k];
		li.C.data[k] = up.C.data[k];
		li.normal.data[k] = up.normal.data[k];
	}

	li.area = up.area;
	li.numVerts = (int) up.numVerts;

	for (int k = 0; k < li.numVerts && k < MAX_TEXTURED_AREA_LIGHT_VERTS; k++)
	{
		li.uvVerts[k].data[0] = up.uv[k].data[0];
		li.uvVerts[k].data[1] = up.uv[k].data[1];
	}

	RT_EmitEmissiveWirePolygon (&li);
	(*drawn)++;
}

static void RT_DtalLodDebugArrowNode (const rt_dtal_lod_node_t *node)
{
	RT_DtalDebugAddArrow (node->center, node->normal, RT_DtalDebugArrowLen (node->area), RT_DTAL_DEBUG_KIND_NODE);
}

static void RT_DtalLodDebugArrows (void)
{
	if (rt_dtal_build == NULL)
		return;

	if (!rt_dtal_lod_active || rt_dtal_lod_state == NULL)
	{
		for (int gi = 0; gi < rt_dtal_build->groupCount; gi++)
		{
			const rt_dtal_group_t  *group = &rt_dtal_build->groups[gi];
			const rt_dtal_source_t *source = &rt_dtal_sources[rt_dtal_parent_source[gi]];

			if (rt_dtal_group_proxy != NULL && rt_dtal_group_proxy[gi] >= 0 && rt_dtal_group_proxy[gi] < rt_wldlights_proxy_count)
				continue;

			RT_DtalDebugAddArrow (group->center, source->normal, RT_DtalDebugArrowLen (group->area), RT_DTAL_DEBUG_KIND_INDIVIDUAL);
		}

		return;
	}

	const rt_dtal_lod_node_t *nodes = RT_Dtal_Lod_Nodes (rt_dtal_lod_state);
	const uint32_t           *members = RT_Dtal_Lod_Members (rt_dtal_lod_state);
	const uint32_t            nodeCount = RT_Dtal_Lod_NodeCount (rt_dtal_lod_state);

	for (uint32_t n = 0; n < nodeCount; n++)
	{
		const rt_dtal_lod_node_t *node = &nodes[n];

		if (!rt_dtal_lod_node_states[n].effective)
			continue;

		RT_DtalLodDebugArrowNode (node);

		for (uint32_t m = 0; m < node->memberCount; m++)
		{
			const uint32_t          gi = members[node->firstMember + m];
			const rt_dtal_group_t  *group = &rt_dtal_build->groups[gi];

			if (rt_dtal_group_proxy != NULL && rt_dtal_group_proxy[gi] >= 0 && rt_dtal_group_proxy[gi] < rt_wldlights_proxy_count)
				continue;

			const rt_dtal_source_t *source = &rt_dtal_sources[rt_dtal_parent_source[gi]];
			vec3_t                  dir;
			float                   dist;

			VectorSubtract (node->center, group->center, dir);
			dist = (float) sqrt ((double) (dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]));

			if (dist > 1.0f)
			{
				VectorScale (dir, 1.0f / dist, dir);
				RT_DtalDebugAddArrow (group->center, dir, dist, RT_DTAL_DEBUG_KIND_LINK);
			}

			RT_DtalDebugAddArrow (group->center, source->normal, RT_DtalDebugArrowLen (group->area), RT_DTAL_DEBUG_KIND_MERGED);
		}
	}

	for (int gi = 0; gi < rt_dtal_build->groupCount; gi++)
	{
		const rt_dtal_group_t  *group = &rt_dtal_build->groups[gi];
		const rt_dtal_source_t *source = &rt_dtal_sources[rt_dtal_parent_source[gi]];

		if (rt_dtal_group_proxy != NULL && rt_dtal_group_proxy[gi] >= 0 && rt_dtal_group_proxy[gi] < rt_wldlights_proxy_count)
			continue;

		if (RT_DtalLodGroupMerged (gi))
			continue;

		RT_DtalDebugAddArrow (group->center, source->normal, RT_DtalDebugArrowLen (group->area), RT_DTAL_DEBUG_KIND_INDIVIDUAL);
	}
}

static void RT_DtalGroupsDebugDraw (void)
{
	const float mode = CVAR_TO_FLOAT (rt_dtal_debug);
	int         drawn = 0;

	if (rt_dtal_build == NULL || mode <= 0.0f)
		return;

	if (mode == 3.0f)
	{
		RT_DtalLodDebugArrows ();
		return;
	}

	for (int gi = 0; gi < rt_dtal_build->groupCount; gi++)
	{
		const rt_dtal_group_t  *group = &rt_dtal_build->groups[gi];
		const rt_dtal_source_t *source = &rt_dtal_sources[rt_dtal_parent_source[gi]];

		if (rt_dtal_group_proxy != NULL && rt_dtal_group_proxy[gi] >= 0 &&
		    rt_dtal_group_proxy[gi] < rt_wldlights_proxy_count)
			continue;

		if (RT_DtalLodGroupMerged (gi))
			continue;

		if (mode == 2.0f)
		{
			RT_DtalDebugAdd (group->center, source->normal, group->area, source->params.projector);
			continue;
		}

		for (int mi = 0; mi < group->memberCount && drawn < RT_DTAL_DEBUG_MAX; mi++, drawn++)
		{
			const rt_dtal_member_t *member = &rt_dtal_build->members[group->firstMember + mi];
			QrTexturedAreaLightUploadInfo li = {0};

			for (int k = 0; k < 3; k++)
			{
				li.A.data[k] = member->A[k];
				li.B.data[k] = member->B[k];
				li.C.data[k] = member->C[k];
				li.normal.data[k] = member->normal[k];
				li.color.data[k] = source->params.color[k];
			}

			li.area = member->area;
			li.numVerts = member->numVerts;

			for (int k = 0; k < member->numVerts && k < MAX_TEXTURED_AREA_LIGHT_VERTS; k++)
			{
				li.uvVerts[k].data[0] = member->uv[k][0];
				li.uvVerts[k].data[1] = member->uv[k][1];
			}

			RT_EmitEmissiveWirePolygon (&li);
		}

		if (drawn >= RT_DTAL_DEBUG_MAX)
			break;
	}

	if ((mode == 1.0f || mode == 2.0f) && rt_dtal_lod_active && rt_dtal_lod_state != NULL)
	{
		const rt_dtal_lod_node_t *nodes = RT_Dtal_Lod_Nodes (rt_dtal_lod_state);
		const uint32_t            nodeCount = RT_Dtal_Lod_NodeCount (rt_dtal_lod_state);

		for (uint32_t n = 0; n < nodeCount; n++)
		{
			if (mode == 1.0f)
			{
				if (drawn >= RT_DTAL_DEBUG_MAX)
					break;

				if (rt_dtal_lod_node_states[n].effective)
					RT_DtalLodDebugWireNode (&nodes[n], &drawn);
			}
			else if (rt_dtal_lod_node_states[n].effective)
			{
				RT_DtalLodDebugArrowNode (&nodes[n]);
			}
		}
	}
}

static float RT_UvPolyArea (const QrFloat2D *p, int n)
{
	float a = 0.0f;

	for (int i = 0; i < n; i++)
	{
		const QrFloat2D p0 = p[i];
		const QrFloat2D p1 = p[(i + 1) % n];

		a += p0.data[0] * p1.data[1] - p1.data[0] * p0.data[1];
	}

	return 0.5f * a;
}

static int RT_ClipUvPolyEdge (const QrFloat2D *in, int n, int axis, float limit, qboolean keep_greater, QrFloat2D *out)
{
	int m = 0;

	for (int i = 0; i < n; i++)
	{
		const QrFloat2D a  = in[i];
		const QrFloat2D b  = in[(i + 1) % n];
		const float     da = a.data[axis] - limit;
		const float     db = b.data[axis] - limit;
		const qboolean  ia = keep_greater ? (da >= 0.0f) : (da <= 0.0f);
		const qboolean  ib = keep_greater ? (db >= 0.0f) : (db <= 0.0f);

		if (ia)
		{
			if (m >= MAX_TEXTURED_AREA_LIGHT_VERTS)
				return 0;
			out[m++] = a;
		}

		if (ia != ib)
		{
			const float t = da / (da - db);
			QrFloat2D   p;

			p.data[0] = a.data[0] + t * (b.data[0] - a.data[0]);
			p.data[1] = a.data[1] + t * (b.data[1] - a.data[1]);

			if (m >= MAX_TEXTURED_AREA_LIGHT_VERTS)
				return 0;
			out[m++] = p;
		}
	}

	return m;
}

/* Sutherland-Hodgman against one repetition of the glow extents. The result stays in the uv
   space of the surface fit, so A/B/C map it back to world without any world-space vertices. */
static int RT_ClipUvPolyToRect (const QrFloat2D *in, int n, const float *uvmin, const float *uvmax, QrFloat2D *out)
{
	QrFloat2D tmp[MAX_TEXTURED_AREA_LIGHT_VERTS];
	int       m;

	m = RT_ClipUvPolyEdge (in, n, 0, uvmin[0], true, tmp);
	if (m < 3)
		return 0;
	m = RT_ClipUvPolyEdge (tmp, m, 0, uvmax[0], false, out);
	if (m < 3)
		return 0;
	m = RT_ClipUvPolyEdge (out, m, 1, uvmin[1], true, tmp);
	if (m < 3)
		return 0;

	return RT_ClipUvPolyEdge (tmp, m, 1, uvmax[1], false, out);
}

typedef struct rt_uv_piece_s
{
	QrFloat2D verts[MAX_TEXTURED_AREA_LIGHT_VERTS];
	int       count;
} rt_uv_piece_t;

/*
=================
RT_SplitUvPolygon

Cuts a uv polygon into convex pieces of at most MAX_TEXTURED_AREA_LIGHT_VERTS corners, and returns
0 when there is no way to do it: a face whose uv collapses (no fit), or one with more corners than
pieces can be cut from. A piece is a run of consecutive corners of the input in winding order, so it
lies in the plane of the face and carries its uv: the pieces are the face, edges and all. That is
what a light reading the mask needs, since a square standing in for a face would read the mask over
a shape the surface does not have.
=================
*/
static int RT_SplitUvPolygon (const QrFloat2D *uv, int n, rt_uv_piece_t *out, int out_max)
{
	QrFloat2D rest[RT_MAX_UV_SPLIT_VERTS];
	int       num = 0;

	if (n < 3 || n > RT_MAX_UV_SPLIT_VERTS || out_max < 1)
		return 0;

	for (int i = 0; i < n; i++)
		rest[i] = uv[i];

	/* A run of consecutive corners of a convex polygon is convex, and so is what is left after the
	   chord from the first to the last of them is cut off; six at a time therefore cuts a face of
	   any size into a handful of pieces. */
	while (n > MAX_TEXTURED_AREA_LIGHT_VERTS)
	{
		if (num >= out_max || n < RT_UV_SPLIT_PIECE_VERTS + 2)
			return 0;

		rt_uv_piece_t *piece = &out[num++];

		piece->count = RT_UV_SPLIT_PIECE_VERTS;

		for (int i = 0; i < piece->count; i++)
			piece->verts[i] = rest[i];

		/* The remainder is the first corner, the last corner of the piece, and every corner after
		   it. It is read and written from the front, and the write never reaches the read. */
		int m = 1;

		for (int i = RT_UV_SPLIT_PIECE_VERTS - 1; i < n; i++)
			rest[m++] = rest[i];

		n = m;
	}

	if (num >= out_max)
		return 0;

	out[num].count = n;

	for (int i = 0; i < n; i++)
		out[num].verts[i] = rest[i];

	return num + 1;
}

static qboolean RT_EmissivePolyAdd (QrTexturedAreaLightUploadInfo *polys, int *count, int max,
                                    const QrTexturedAreaLightUploadInfo *poly)
{
	int at = *count;

	while (at > 0 && polys[at - 1].area < poly->area)
		at--;

	if (at >= max)
		return false;

	if (*count < max)
		(*count)++;

	for (int i = *count - 1; i > at; i--)
		polys[i] = polys[i - 1];

	polys[at] = *poly;

	return true;
}

static int RT_EmissiveGlowPolygons (const rt_uploadsurf_state_t *s, const QrFloat2D *surfuv, int vertcount,
                                    const vec3_t A, const vec3_t B, const rt_emissive_params_t *params,
                                    const QrTexturedAreaLightUploadInfo *base,
                                    QrTexturedAreaLightUploadInfo *out, int out_max, float min_area,
                                    qboolean *size_refused, qboolean *no_support)
{
	float uvmin[2] = {surfuv[0].data[0], surfuv[0].data[1]};
	float uvmax[2] = {surfuv[0].data[0], surfuv[0].data[1]};

	*size_refused = false;
	if (no_support)
		*no_support = true;

	for (int i = 1; i < vertcount; i++)
	{
		for (int k = 0; k < 2; k++)
		{
			if (surfuv[i].data[k] < uvmin[k])
				uvmin[k] = surfuv[i].data[k];
			if (surfuv[i].data[k] > uvmax[k])
				uvmax[k] = surfuv[i].data[k];
		}
	}

	/* One unit of uv is one repetition of the texture, so the glow extents have to be cut out of
	   every repetition the face covers. */
	const int tileminx = (int)floor (uvmin[0]);
	const int tilemaxx = (int)fmax ((double)ceil (uvmax[0]) - 1.0, (double)tileminx);
	const int tileminy = (int)floor (uvmin[1]);
	const int tilemaxy = (int)fmax ((double)ceil (uvmax[1]) - 1.0, (double)tileminy);

	const int tiles = (tilemaxx - tileminx + 1) * (tilemaxy - tileminy + 1);

	if (tiles <= 0 || tiles > RT_MAX_EMISSIVE_POLYS_PER_FACE)
	{
		if (no_support)
			*no_support = false;
		return 0;
	}

	vec3_t ab;
	CrossProduct (A, B, ab);
	const float jacobian = VectorLength (ab);

	int num = 0;

	for (int ty = tileminy; ty <= tilemaxy; ty++)
	{
		for (int tx = tileminx; tx <= tilemaxx; tx++)
		{
			const float uvmin_t[2] = {(float)tx + params->glow_uvmin[0], (float)ty + params->glow_uvmin[1]};
			const float uvmax_t[2] = {(float)tx + params->glow_uvmax[0], (float)ty + params->glow_uvmax[1]};
			QrFloat2D   clipped[MAX_TEXTURED_AREA_LIGHT_VERTS];
			const int   n = RT_ClipUvPolyToRect (surfuv, vertcount, uvmin_t, uvmax_t, clipped);

			if (n < 3)
				continue;

			const float uvare = fabs (RT_UvPolyArea (clipped, n));

			if (uvare <= 1e-9f)
				continue;

			if (no_support)
				*no_support = false;

			const float area = uvare * jacobian;

			if (area < min_area)
			{
				Atomic_AddUInt32 (&rt_emis_stats.too_small, 1);
				*size_refused = true;
				continue;
			}

			QrTexturedAreaLightUploadInfo li = *base;

			for (int i = 0; i < n; i++)
				li.uvVerts[i] = clipped[i];

			li.numVerts  = n;
			li.area      = area;
			li.meanEmiss = params->glow_mean;

			if (!RT_EmissivePolyAdd (out, &num, out_max, &li))
				Atomic_AddUInt32 (&rt_emis_stats.poly_capped, 1);
		}
	}

	for (int i = 0; i < num; i++)
		out[i].uniqueID = RT_GetBrushSurfUniqueId (s->entuniqueid, s->model, s->surf, (uint64_t)(i + 1));

	return num;
}

typedef struct rt_dtal_piece_s
{
	uint32_t  i0, i1, i2;
	QrFloat2D uv[MAX_TEXTURED_AREA_LIGHT_VERTS];
	int       numverts;
	/* The affine map of the texture onto the world of the triangle, kept as the uv of its
	   corners and the solved fit: the world points move with the pose, the fit does not. */
	float     inv_det;
	float     du1, dv1, du2, dv2;
	float     u0, v0;
	float     uvarea; // in texture space, the rank of the piece
} rt_dtal_piece_t;

typedef struct rt_dtal_entry_s
{
	gltexture_t    *frame;    // the skin frame the pieces were built for
	unsigned int    revision; // rt_material_revision the pieces were built from
	int             numpieces;
	rt_dtal_piece_t pieces[RT_DTAL_MAX_PIECES];
} rt_dtal_entry_t;

/* The DTAL pieces of one alias model. The uv of a model and the glow extents of its skin frame do
   not depend on the pose, so the collection -- the walk of every triangle, the glow cuts and the
   ranking -- is done once per (model, skin frame, material revision) instead of once per drawn
   instance and frame; the draw path then maps only the pieces it keeps through the pose and the
   entity transform. A handful of frames is kept because one model draws more than one (skins,
   animated skin groups). The entity passes run in parallel, so the cache is taken with a
   try-lock: a draw that cannot take it collects locally, which is what every draw did before the
   cache. */
struct rt_dtal_cache_s
{
	atomic_uint32_t lock;
	atomic_uint32_t next;
	rt_dtal_entry_t entries[RT_DTAL_CACHE_ENTRIES];
};

void RT_ModelLightsCacheAlloc (qmodel_t *model)
{
	if (model->rt_dtal != NULL)
		return;

	model->rt_dtal = (struct rt_dtal_cache_s *) Mem_Alloc (sizeof (struct rt_dtal_cache_s));
	memset (model->rt_dtal, 0, sizeof (struct rt_dtal_cache_s));
}

void RT_ModelLightsCacheFree (qmodel_t *model)
{
	if (model->rt_dtal != NULL)
	{
		Mem_Free (model->rt_dtal);
		model->rt_dtal = NULL;
	}
}

extern atomic_uint32_t rt_require_static_submit;

void RT_DtalRequestRebuild (void)
{
	rt_dtal_groups_rebuild_pending = true;
	Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);
}

void RT_DtalRebuild_f (void)
{
	extern qmodel_t mod_known[];
	extern int      mod_numknown;

	GL_SynchronizeEndRenderingTask ();
	RT_DtalRequestRebuild ();

	int models = 0;

	for (int i = 0; i < mod_numknown; i++)
	{
		qmodel_t *model = &mod_known[i];

		if (model->rt_dtal == NULL)
			continue;

		memset (model->rt_dtal->entries, 0, sizeof (model->rt_dtal->entries));
		Atomic_StoreUInt32 (&model->rt_dtal->next, 0);
		models++;
	}

	Con_Printf ("rt_dtal_rebuild: %i model DTAL caches dropped; the world list is rebuilt on the next frame\n", models);
}

/*
=================
RT_ModelLightPieceAdd

Keeps the best uv-area pieces of a model in descending order, so a piece's rank is its slot and a
slot names the same piece from frame to frame as long as the texture frame (and with it the glow
extents) does not change. Ranking by uv area rather than by the world area of the pose is what
makes the slots stable: the pose moves, the texture does not.
=================
*/
static void RT_ModelLightPieceAdd (rt_dtal_piece_t *pieces, int *count, int max,
                                   const rt_dtal_piece_t *piece)
{
	if (piece->uvarea <= 1e-9f || max <= 0)
		return;

	int at = *count;

	while (at > 0 && pieces[at - 1].uvarea < piece->uvarea)
		at--;

	if (at >= max)
		return;

	if (*count < max)
		(*count)++;

	for (int i = *count - 1; i > at; i--)
		pieces[i] = pieces[i - 1];

	pieces[at] = *piece;
}

static float RT_AliasPieceScale (const QrVertex *v0, const QrVertex *v1, const QrVertex *v2,
                                 const QrVertex *w0, const QrVertex *w1, const QrVertex *w2, float blend,
                                 const QrTransform *transform, float inv_det, float du1, float dv1, float du2, float dv2)
{
	vec3_t bp0, bp1, bp2, e1, e2, cross, A, B, ab;

	for (int k = 0; k < 3; k++)
	{
		bp0[k] = v0->position[k] + (w0->position[k] - v0->position[k]) * blend;
		bp1[k] = v1->position[k] + (w1->position[k] - v1->position[k]) * blend;
		bp2[k] = v2->position[k] + (w2->position[k] - v2->position[k]) * blend;
	}

	const QrFloat3D p0 = ApplyTransform (transform, bp0);
	const QrFloat3D p1 = ApplyTransform (transform, bp1);
	const QrFloat3D p2 = ApplyTransform (transform, bp2);

	VectorSubtract (p1.data, p0.data, e1);
	VectorSubtract (p2.data, p0.data, e2);
	CrossProduct (e1, e2, cross);

	if (VectorLength (cross) <= 1e-6f)
		return -1.0f;

	for (int k = 0; k < 3; k++)
	{
		A[k] = (e1[k] * dv2 - e2[k] * dv1) * inv_det;
		B[k] = (e2[k] * du1 - e1[k] * du2) * inv_det;
	}

	CrossProduct (A, B, ab);

	if (VectorLength (ab) <= 1e-9f)
		return -1.0f;

	return VectorLength (ab);
}

/*
=================
RT_CollectAliasEmissivePieces

The emissive pieces of a model's skin frame, in the uv space of its triangles: every triangle
whose texture map is not degenerate is cut down to the glow extents, once per repetition, when the
texture glows over part of itself (as a brush face is), and the best pieces are ranked and capped
at what one model may light with. The uv of a vertex is the same in every pose; min_area is a
world measure, so a caller that asks for it hands the pose and the transform in and keeps the
filtered result out of the cache, whose skin-frame and material-revision key cannot tell two
poses apart.
=================
*/
static void RT_CollectAliasEmissivePieces (rt_dtal_piece_t *pieces, int *out_count, const QrVertex *pose1,
                                           const QrVertex *pose2, float blend, const QrTransform *transform,
                                           float min_area, int numverts, const uint32_t *indices, int numindices,
                                           const rt_emissive_params_t *params)
{
	int numpieces = 0;

	for (int t = 0; t + 2 < numindices; t += 3)
	{
		const uint32_t i0 = indices[t];
		const uint32_t i1 = indices[t + 1];
		const uint32_t i2 = indices[t + 2];

		if (i0 >= (uint32_t) numverts || i1 >= (uint32_t) numverts || i2 >= (uint32_t) numverts)
			continue;

		const QrVertex *v0 = &pose1[i0];
		const QrVertex *v1 = &pose1[i1];
		const QrVertex *v2 = &pose1[i2];

		/* The map from the texture to the world of a triangle is affine, and three points fix
		   it exactly, so the light reads the mask where the triangle really is. */
		const float du1 = v1->texCoord[0] - v0->texCoord[0];
		const float dv1 = v1->texCoord[1] - v0->texCoord[1];
		const float du2 = v2->texCoord[0] - v0->texCoord[0];
		const float dv2 = v2->texCoord[1] - v0->texCoord[1];
		const float det = du1 * dv2 - du2 * dv1;

		if (fabs (det) <= 1e-9f)
			continue;

		rt_dtal_piece_t piece;
		piece.i0     = i0;
		piece.i1     = i1;
		piece.i2     = i2;
		piece.inv_det = 1.0f / det;
		piece.du1    = du1;
		piece.dv1    = dv1;
		piece.du2    = du2;
		piece.dv2    = dv2;
		piece.u0     = v0->texCoord[0];
		piece.v0     = v0->texCoord[1];
		piece.uvarea = 0.5f * fabs (det);

		QrFloat2D triuv[3];
		triuv[0].data[0] = v0->texCoord[0];
		triuv[0].data[1] = v0->texCoord[1];
		triuv[1].data[0] = v1->texCoord[0];
		triuv[1].data[1] = v1->texCoord[1];
		triuv[2].data[0] = v2->texCoord[0];
		triuv[2].data[1] = v2->texCoord[1];

		piece.numverts = 3;
		piece.uv[0]    = triuv[0];
		piece.uv[1]    = triuv[1];
		piece.uv[2]    = triuv[2];

		float scale = 0.0f;
		if (min_area > 0.0f)
		{
			scale = RT_AliasPieceScale (v0, v1, v2, &pose2[i0], &pose2[i1], &pose2[i2], blend, transform,
			                            piece.inv_det, du1, dv1, du2, dv2);

			if (scale < 0.0f)
				continue;
		}

		if (!params->glow)
		{
			/* The mask covers the whole triangle, so it is read over the whole triangle. The
			   thresholds are applied where the pieces are uploaded: a piece under one of them
			   lights as the synthesized dlight of its model instead of an area light. */
			RT_ModelLightPieceAdd (pieces, &numpieces, RT_DTAL_MAX_PIECES, &piece);
			continue;
		}

		/* The texture glows over part of itself: cut the triangle down to the glow extents, once
		   per repetition it covers, exactly as a brush face is cut (RT_EmissiveGlowPolygons). */
		float uvmin[2] = {triuv[0].data[0], triuv[0].data[1]};
		float uvmax[2] = {triuv[0].data[0], triuv[0].data[1]};

		for (int i = 1; i < 3; i++)
		{
			for (int k = 0; k < 2; k++)
			{
				if (triuv[i].data[k] < uvmin[k])
					uvmin[k] = triuv[i].data[k];
				if (triuv[i].data[k] > uvmax[k])
					uvmax[k] = triuv[i].data[k];
			}
		}

		const int tileminx = (int) floor (uvmin[0]);
		const int tilemaxx = (int) fmax ((double) ceil (uvmax[0]) - 1.0, (double) tileminx);
		const int tileminy = (int) floor (uvmin[1]);
		const int tilemaxy = (int) fmax ((double) ceil (uvmax[1]) - 1.0, (double) tileminy);
		const int tiles    = (tilemaxx - tileminx + 1) * (tilemaxy - tileminy + 1);

		if (tiles <= 0 || tiles > RT_MAX_EMISSIVE_POLYS_PER_FACE)
		{
			/* More repetitions than a face may be cut into is beyond what models use; the
			   triangle keeps its whole uv, and a black sample outside the glow stands for
			   itself. */
			RT_ModelLightPieceAdd (pieces, &numpieces, RT_DTAL_MAX_PIECES, &piece);
			continue;
		}

		for (int ty = tileminy; ty <= tilemaxy; ty++)
		{
			for (int tx = tileminx; tx <= tilemaxx; tx++)
			{
				const float uvmin_t[2] = {(float) tx + params->glow_uvmin[0], (float) ty + params->glow_uvmin[1]};
				const float uvmax_t[2] = {(float) tx + params->glow_uvmax[0], (float) ty + params->glow_uvmax[1]};
				QrFloat2D   clipped[MAX_TEXTURED_AREA_LIGHT_VERTS];
				const int   n = RT_ClipUvPolyToRect (triuv, 3, uvmin_t, uvmax_t, clipped);

				if (n < 3)
					continue;

				rt_dtal_piece_t cut = piece;

				for (int i = 0; i < n; i++)
					cut.uv[i] = clipped[i];

				cut.numverts = n;
				cut.uvarea   = (float) fabs (RT_UvPolyArea (clipped, n));

				RT_ModelLightPieceAdd (pieces, &numpieces, RT_DTAL_MAX_PIECES, &cut);
			}
		}
	}

	*out_count = numpieces;
}

/*
=================
RT_UploadAliasEmissivePieces

Maps the collected pieces through the pose and the entity transform and hands them to the dynamic
emissive path of the world lights: the colour comes from the material, the mask is read by the
shader at the sampled point, and the light is promised the reach of a light of a moving entity. A
piece the pose collapses is skipped and the next ranked piece is uploaded in its place; the cache
holds RT_DTAL_MAX_PIECES of them, more than a model may light with, so only a pose that collapses
more pieces than that can lower the count.
=================
*/
static int RT_UploadAliasEmissivePieces (const rt_dtal_piece_t *pieces, int numpieces, const rt_emissive_params_t *params,
                                         const vec3_t proxy_base_color, gltexture_t *tex, uint64_t base_uniqueid,
                                         const QrVertex *pose1, const QrVertex *pose2, float blend,
                                         const QrTransform *transform, const vec3_t offset, float min_area,
                                         int max_lights, int budget, float model_size, float proxy_floor)
{
	int    uploaded = 0;
	float  proxy_area = 0.0f;
	vec3_t proxy_center = { 0.0f, 0.0f, 0.0f };
	vec3_t proxy_normal = { 0.0f, 0.0f, 0.0f };

	for (int i = 0; i < numpieces; i++)
	{
		if (Atomic_LoadUInt32 (&rt_modellights_frame_count) >= (uint32_t) budget)
		{
			Atomic_AddUInt32 (&rt_emis_stats.model_capped, 1);
			break;
		}

		const rt_dtal_piece_t *piece = &pieces[i];

		const QrVertex *v0 = &pose1[piece->i0];
		const QrVertex *v1 = &pose1[piece->i1];
		const QrVertex *v2 = &pose1[piece->i2];
		const QrVertex *w0 = &pose2[piece->i0];
		const QrVertex *w1 = &pose2[piece->i1];
		const QrVertex *w2 = &pose2[piece->i2];

		/* The pose the draw shows: positions lerp between the two poses, while uv and normals
		   are the first pose's, exactly as GetPoseVertices builds them. */
		vec3_t bp0, bp1, bp2;

		for (int k = 0; k < 3; k++)
		{
			bp0[k] = v0->position[k] + (w0->position[k] - v0->position[k]) * blend;
			bp1[k] = v1->position[k] + (w1->position[k] - v1->position[k]) * blend;
			bp2[k] = v2->position[k] + (w2->position[k] - v2->position[k]) * blend;
		}

		const QrFloat3D p0 = ApplyTransform (transform, bp0);
		const QrFloat3D p1 = ApplyTransform (transform, bp1);
		const QrFloat3D p2 = ApplyTransform (transform, bp2);

		vec3_t e1, e2, cross;
		VectorSubtract (p1.data, p0.data, e1);
		VectorSubtract (p2.data, p0.data, e2);
		CrossProduct (e1, e2, cross);

		if (VectorLength (cross) <= 1e-6f)
			continue;

		const float inv_det = piece->inv_det;
		vec3_t      A, B, C;

		for (int k = 0; k < 3; k++)
		{
			A[k] = (e1[k] * piece->dv2 - e2[k] * piece->dv1) * inv_det;
			B[k] = (e2[k] * piece->du1 - e1[k] * piece->du2) * inv_det;
			C[k] = p0.data[k] - A[k] * piece->u0 - B[k] * piece->v0 + offset[k];
		}

		vec3_t ab;
		CrossProduct (A, B, ab);

		const float jacobian = VectorLength (ab);

		if (jacobian <= 1e-9f)
			continue;

		if (piece->uvarea * jacobian < min_area)
		{
			vec3_t piece_center, piece_normal;
			float  area = piece->uvarea * jacobian;
			float  side;

			Atomic_AddUInt32 (&rt_emis_stats.model_small, 1);

			piece_center[0] = (p0.data[0] + p1.data[0] + p2.data[0]) / 3.0f;
			piece_center[1] = (p0.data[1] + p1.data[1] + p2.data[1]) / 3.0f;
			piece_center[2] = (p0.data[2] + p1.data[2] + p2.data[2]) / 3.0f;

			VectorCopy (cross, piece_normal);
			VectorNormalize (piece_normal);

			side = piece_normal[0] * (v0->normal[0] + v1->normal[0] + v2->normal[0]) +
			       piece_normal[1] * (v0->normal[1] + v1->normal[1] + v2->normal[1]) +
			       piece_normal[2] * (v0->normal[2] + v1->normal[2] + v2->normal[2]);

			if (side < 0.0f)
				VectorScale (piece_normal, -1.0f, piece_normal);

			VectorMA (proxy_center, area, piece_center, proxy_center);
			VectorMA (proxy_normal, area, piece_normal, proxy_normal);
			proxy_area += area;
			continue;
		}

		if (uploaded >= max_lights)
			continue;

		/* The light leaves the triangle through its front, and the front of a model triangle is
		   the side its vertex normals face: the geometric normal only says where the plane is,
		   the normals of the pose say which side of it glows. */
		vec3_t normal;
		VectorCopy (cross, normal);
		VectorNormalize (normal);

		const float side = normal[0] * (v0->normal[0] + v1->normal[0] + v2->normal[0]) +
		                   normal[1] * (v0->normal[1] + v1->normal[1] + v2->normal[1]) +
		                   normal[2] * (v0->normal[2] + v1->normal[2] + v2->normal[2]);

		if (side < 0.0f)
			VectorScale (normal, -1.0f, normal);

		QrTexturedAreaLightUploadInfo li = {0};

		/* A slot of its own per piece: the base id names the geometry, the slot suffix names
		   the light of that piece, and both stay put while the model is drawn. */
		li.uniqueID = base_uniqueid | ((uint64_t) (i + 1) << 32);
		VectorCopy (params->color, li.color.data);
		VectorCopy (A, li.A.data);
		VectorCopy (B, li.B.data);
		VectorCopy (C, li.C.data);
		VectorCopy (normal, li.normal.data);
		li.area      = piece->uvarea * jacobian;
		li.numVerts  = piece->numverts;
		li.material  = params->material;
		li.meanEmiss = params->glow ? params->glow_mean : params->meanEmiss;
		li.angleInner = params->angleInner;
		li.angleOuter = params->angleOuter;
		li.projector = params->projector ? 1.0f : 0.0f;
		RT_FillAreaLightShafts (&li, params);
		li.fit       = 1;
		li.isStatic  = 0;

		for (int k = 0; k < piece->numverts; k++)
			li.uvVerts[k] = piece->uv[k];

		/* The dynamic path of the world lights: scales the colour by the emissive intensity,
		   keeps it above the drop threshold of the light manager and promises the reach of a
		   light of a moving entity. */
		RT_UploadEmissiveLight (&li, false, NULL, tex);

		Atomic_AddUInt32 (&rt_modellights_frame_count, 1);
		Atomic_AddUInt32 (&rt_emis_stats.model_lights, 1);
		uploaded++;
	}

	if (proxy_area > 0.0f && proxy_area >= proxy_floor)
	{
		VectorScale (proxy_center, 1.0f / proxy_area, proxy_center);

		if (RT_EmitEmissiveProxyLight (base_uniqueid, tex ? tex->name : NULL, proxy_center, proxy_normal,
		                              vec3_origin, proxy_area, proxy_base_color, params, model_size, false))
		{
			Atomic_AddUInt32 (&rt_emis_stats.proxy_model, 1);
		}
	}

	return uploaded;
}

static rt_dtal_entry_t *RT_ModelLightCacheFind (struct rt_dtal_cache_s *cache, gltexture_t *frame, uint32_t revision)
{
	for (int i = 0; i < RT_DTAL_CACHE_ENTRIES; i++)
	{
		if (cache->entries[i].frame == frame && cache->entries[i].revision == revision)
			return &cache->entries[i];
	}

	return NULL;
}

qboolean RT_IsLevelLightModel (const char *name)
{
	const char *base = name;
	char        model[MAX_QPATH];
	char       *model_colon;
	const char *list;
	const char *p;
	cvar_t     *var;

	if (!name || !name[0])
		return false;

	var = Cvar_FindVar ("rt_level_light_models");
	if (!var || !var->string || !var->string[0])
		return false;

	for (p = name; *p; p++)
	{
		if (*p == '/' || *p == '\\')
			base = p + 1;
	}

	/* A material is named after the texture frame ("progs/flame2.mdl:frame0");
	   the list names the model, so the frame suffix is not part of the match. */
	q_strlcpy (model, base, sizeof (model));
	model_colon = strchr (model, ':');
	if (model_colon)
		*model_colon = '\0';
	base = model;

	list = var->string;

	for (p = list; *p; )
	{
		char token[MAX_QPATH];
		int  length = 0;

		while (*p == ' ' || *p == '\t')
			p++;

		while (*p && *p != ' ' && *p != '\t' && length < (int)sizeof (token) - 1)
			token[length++] = *p++;

		token[length] = '\0';

		if (length > 0 && (!q_strcasecmp (token, name) || !q_strcasecmp (token, base)))
			return true;
	}

	return false;
}

/*
=================
RT_AddAliasEmissiveLights

The textured area lights of one drawn alias model: the triangles of the pose the visible pass
renders, each carrying the uv of its own corners, so the shader reads the emissive mask where the
model actually glows. A brush face is collected once per map and re-emitted every frame
(RT_UploadAllWorldModelLights); a model moves and animates, so its lights are built here, in the
draw path that knows the pose -- the same place the fake dlight of the model was uploaded before.

The caller keeps that fake dlight when the model cannot light from its geometry at all -- no light
material, no emissive mask, the feature off for its kind; a frame the budget turned down leaves the
model without pieces for that frame instead of switching its light to the dlight, so the kind of a
model's light cannot flicker with the frame.

Budget. Uploading every emissive triangle of every visible model would push the light array and
the cluster lists with hundreds of tiny sources, so a model is capped at rt_dtal_model_maxpolys
pieces and the frame at rt_dtal_model_budget lights in total. The pieces are ranked by their uv
area and each slot keeps its rank, so the identity the denoiser and the cluster lists follow stays
put while the pose moves; the ranking itself is part of what the model caches per skin frame. The
frame counter is atomic because the entity passes that call this run in parallel;
RT_UploadAllWorldModelLights resets it once per frame after every draw has uploaded.
=================
*/
int RT_AddAliasEmissiveLights (qmodel_t *model, gltexture_t *tex, uint64_t base_uniqueid, const QrVertex *pose1,
                               const QrVertex *pose2, float blend, int numverts, const uint32_t *indices,
                               int numindices, const QrTransform *transform, qboolean *out_qualifies)
{
	const qboolean level_light = RT_IsLevelLightModel (model ? model->name : NULL);

	if (out_qualifies)
		*out_qualifies = false;

	if (!model || !tex || !pose1 || !pose2 || !indices || !transform || numindices < 3)
		return 0;

	if (!RT_AllowTexturedAreaLights ())
		return 0;

	if (!CVAR_TO_BOOL (level_light ? rt_level_lights : rt_model_lights))
		return 0;

	/* The revision is taken before the material is read. A synthesis that lands while the pieces
	   are built (the editor reloads materials from a task of its own) would make them a mix of
	   two materials, and such a mix must not be published under the new revision: the entry
	   would match from then on and the model would light from the wrong mask until the next
	   edit. */
	const uint32_t revision = Atomic_LoadUInt32 (&rt_material_revision);

	rt_emissive_params_t params;

	if (!RT_EmissiveLightParamsForTex (tex, &params))
		return 0;

	/* An unmasked model keeps its fake dlight: the mask is what makes the light follow the shape
	   of the model, and without one a handful of triangles cannot stand for the whole mesh the
	   way one face of the world stands for a surface. */
	if (params.material == QR_NO_MATERIAL)
		return 0;

	rt_emitter_light_t    emitter;
	rt_emitter_resolved_t resolved;
	vec3_t                base_color;
	vec3_t                light_offset;

	VectorCopy (params.color, base_color);

	memset (&emitter, 0, sizeof (emitter));
	emitter.name = tex->name;
	emitter.uniqueID = base_uniqueid;
	emitter.kind = RT_LIGHT_KIND_MATERIAL;
	emitter.intensity = 1.0f;
	emitter.style = -1;
	VectorCopy (base_color, emitter.color);

	RT_LIGHT_ResolveEmitter (&emitter, &resolved);

	if (resolved.color[0] <= 0.0f && resolved.color[1] <= 0.0f && resolved.color[2] <= 0.0f)
		return 0;

	VectorCopy (resolved.color, params.color);
	VectorCopy (resolved.offset, light_offset);

	float       min_area        = 0.0f;
	float       proxy_floor     = 0.0f;
	const float minarea_percent = CVAR_TO_FLOAT (rt_dtal_model_minarea);
	const float size_x          = model->maxs[0] - model->mins[0];
	const float size_y          = model->maxs[1] - model->mins[1];
	const float size_z          = model->maxs[2] - model->mins[2];
	const float model_size      = QUAKEUNIT_TO_METRIC (0.5f * sqrtf (size_x * size_x + size_y * size_y + size_z * size_z));

	if (minarea_percent > 0.0f)
	{
		const float face          = q_max (size_x * size_y, q_max (size_x * size_z, size_y * size_z));
		const float floor_percent = q_min (minarea_percent, CVAR_TO_FLOAT (rt_dtal_proxy_model_minarea));

		min_area    = minarea_percent * 0.01f * face;
		proxy_floor = floor_percent * 0.01f * face;
	}

	int max_lights = (int) CVAR_TO_FLOAT (rt_dtal_model_maxpolys);
	if (max_lights > RT_DTAL_MAX_PIECES)
		max_lights = RT_DTAL_MAX_PIECES;

	if (level_light)
	{
		const int cap = (int) CVAR_TO_FLOAT (rt_level_light_maxpolys);

		if (cap < max_lights)
			max_lights = cap;
	}

	if (max_lights <= 0)
		return 0;

	if (out_qualifies)
		*out_qualifies = true;

	int budget = (int) CVAR_TO_FLOAT (rt_dtal_model_budget);
	if (budget < 0)
		budget = 0;

	if (Atomic_LoadUInt32 (&rt_modellights_frame_count) >= (uint32_t) budget)
	{
		Atomic_AddUInt32 (&rt_emis_stats.model_capped, 1);
		return 0;
	}

	rt_dtal_piece_t         local[RT_DTAL_MAX_PIECES];
	int                     numpieces = 0;
	struct rt_dtal_cache_s *cache = model->rt_dtal;

	/* A material that moved between the snapshot and the read has no trustworthy pieces: light
	   this frame, cache nothing. */
	if (min_area <= 0.0f && cache != NULL && Atomic_LoadUInt32 (&rt_material_revision) == revision)
	{
		uint32_t expected = 0;

		if (Atomic_CompareExchangeUInt32 (&cache->lock, &expected, 1))
		{
			rt_dtal_entry_t *entry = RT_ModelLightCacheFind (cache, tex, revision);

			if (entry != NULL)
			{
				numpieces = entry->numpieces;

				if (numpieces > 0)
					memcpy (local, entry->pieces, (size_t) numpieces * sizeof (local[0]));

				Atomic_ExchangeUInt32 (&cache->lock, 0);
			}
			else
			{
				Atomic_ExchangeUInt32 (&cache->lock, 0);

				/* The walk is the long part, so it runs outside the lock: a second draw of the
				   same model that misses meanwhile collects for itself instead of waiting. */
				RT_CollectAliasEmissivePieces (local, &numpieces, pose1, pose2, blend, transform, min_area, numverts, indices, numindices, &params);

				/* A collection the material moved under is not publishable: it may mix two
				   materials, and an entry is served until the next revision. */
				if (Atomic_LoadUInt32 (&rt_material_revision) == revision)
				{
					expected = 0;

					if (Atomic_CompareExchangeUInt32 (&cache->lock, &expected, 1))
					{
						/* Another draw may have published this very frame while the pieces
						   were collected; its entry is as good and is kept. */
						entry = RT_ModelLightCacheFind (cache, tex, revision);

						if (entry == NULL)
						{
							const uint32_t slot = Atomic_IncrementUInt32 (&cache->next) % RT_DTAL_CACHE_ENTRIES;
							entry = &cache->entries[slot];

							if (numpieces > 0)
								memcpy (entry->pieces, local, (size_t) numpieces * sizeof (local[0]));

							entry->numpieces = numpieces;

							/* Published after the pieces: a draw that finds this frame has
							   found them complete. */
							entry->revision = revision;
							entry->frame    = tex;
						}

						Atomic_ExchangeUInt32 (&cache->lock, 0);
					}
				}
			}
		}
		else
		{
			/* Another draw of the same model holds the cache; this one takes the long way
			   rather than wait, and the lights it gets are the same either way. */
			RT_CollectAliasEmissivePieces (local, &numpieces, pose1, pose2, blend, transform, min_area, numverts, indices, numindices, &params);
		}
	}
	else
	{
		RT_CollectAliasEmissivePieces (local, &numpieces, pose1, pose2, blend, transform, min_area, numverts, indices, numindices, &params);
	}

	return RT_UploadAliasEmissivePieces (local, numpieces, &params, base_color, tex, base_uniqueid, pose1, pose2, blend,
	                                     transform, light_offset, min_area, max_lights, budget, model_size, proxy_floor);
}

#define RT_BRUSH_EMISSIVE_FIT_CACHE_SIZE 512

typedef struct
{
	const qmodel_t                *model;
	const msurface_t              *surf;
	rt_brush_emissive_local_fit_t  fit;
} rt_brush_emissive_fit_entry_t;

typedef struct
{
	uint32_t                      generation;
	rt_brush_emissive_fit_entry_t entries[RT_BRUSH_EMISSIVE_FIT_CACHE_SIZE];
} rt_brush_emissive_fit_cache_t;

static atomic_uint32_t rt_brushcluster_cache_generation;
static THREAD_LOCAL rt_brush_emissive_fit_cache_t rt_brush_emissive_fit_cache;

static const rt_brush_emissive_local_fit_t *RT_LookupBrushEmissiveFit (
	const qmodel_t *model, const msurface_t *surf, const QrVertex *verts, int vertcount,
	rt_brush_emissive_local_fit_t *scratch_fit)
{
	const uint32_t brush_gen = RT_LoadNonZeroGeneration (&rt_brushcluster_cache_generation);
	if (RT_CacheGenerationStale (rt_brush_emissive_fit_cache.generation, brush_gen))
	{
		for (size_t i = 0; i < RT_BRUSH_EMISSIVE_FIT_CACHE_SIZE; i++)
			rt_brush_emissive_fit_cache.entries[i] = (rt_brush_emissive_fit_entry_t){0};
		rt_brush_emissive_fit_cache.generation = brush_gen;
	}

	const size_t idx = (((size_t)(uintptr_t)model / sizeof (void *)) * 1315423911u ^
	                    ((size_t)(uintptr_t)surf / sizeof (void *))) % RT_BRUSH_EMISSIVE_FIT_CACHE_SIZE;
	rt_brush_emissive_fit_entry_t *entry = &rt_brush_emissive_fit_cache.entries[idx];

	if (entry->model == model && entry->surf == surf && entry->fit.valid)
		return &entry->fit;

	RT_ComputeLocalBrushEmissiveFit (
		verts, vertcount,
		surf->plane ? surf->plane->normal : NULL,
		(surf->flags & SURF_PLANEBACK) != 0,
		scratch_fit);

	entry->model = model;
	entry->surf = surf;
	entry->fit = *scratch_fit;
	return &entry->fit;
}

static void RT_AddEmissiveLight (const rt_uploadsurf_state_t *s)
{
	/* A static world light is collected regardless of rt_truelight: the cvar gates only its
	   upload and registration (RT_UploadAllWorldModelLights), so a map loaded while the lights
	   are switched off still collects its face list and a later rt_truelight 1 has something to
	   upload without a level reload. Moving emitters follow the cvar immediately. */
	const qboolean is_static_geom = RT_IsStaticWorldSurface (s);
	if (!is_static_geom && !RT_AllowTexturedAreaLights ())
		return;

	gltexture_t *light_tex = s->light_tex ? s->light_tex : s->diffuse_tex;
	if (!is_static_geom && rt_light_report_filter.string[0] == '\0' &&
	    (!light_tex || !light_tex->rtislight || !(light_tex->rtlightgain > 0.0f)))
		return;

	rt_emis_watch_t *watch = RT_EmisWatch (light_tex ? light_tex->name : NULL);

	Atomic_AddUInt32 (&rt_emis_stats.surfaces, 1);
	if (watch)
		Atomic_AddUInt32 (&watch->surfaces, 1);

	rt_emissive_params_t params;

	if (!light_tex || !RT_EmissiveLightParamsForTex (light_tex, &params))
	{
		if (!light_tex || !light_tex->rtislight)
		{
			Atomic_AddUInt32 (&rt_emis_stats.no_material, 1);
			if (watch)
				Atomic_AddUInt32 (&watch->no_material, 1);
			RT_EmisNoteSkip (light_tex ? light_tex->name : "<no texture>", "no light material");
		}
		else
		{
			Atomic_AddUInt32 (&rt_emis_stats.no_color, 1);
			if (watch)
				Atomic_AddUInt32 (&watch->no_color, 1);
			RT_EmisNoteSkip (light_tex->name, "no light color");
		}
		return;
	}

	/* Whether the light reads a mask shapes it (cut into pieces of the face, or a square that
	   carries no mask), so it is asked of the canonical frame and not of the animation. */
	const qboolean light_masked = (params.material != QR_NO_MATERIAL);

	const float min_area = CVAR_TO_FLOAT (rt_dtal_minarea);
	const float proxy_floor = q_min (min_area, CVAR_TO_FLOAT (rt_dtal_proxy_minarea));
	int       max_polys  = (int) CVAR_TO_FLOAT (rt_dtal_maxpolys);

	if (max_polys < 0)
		max_polys = 0;
	if (max_polys > RT_MAX_EMISSIVE_POLYS_PER_FACE)
		max_polys = RT_MAX_EMISSIVE_POLYS_PER_FACE;

	/* Emission follows the animation, identity does not. s->diffuse_tex is the frame the
	   visible pass renders of this surface, so a surface that steps to another frame steps its
	   light with it. Deliberately no fallback to the base frame the light was picked from: the
	   base is the lit frame of a blink, and reading it back would leave the off frame glowing.
	   A frame that cannot light for itself only dims the light -- dropping it would take an id
	   out of every cluster list naming it. */
	gltexture_t *frame_tex = s->diffuse_tex;

	if (!is_static_geom && frame_tex && frame_tex != light_tex)
	{
		rt_emissive_params_t frame_params;

		if (RT_EmissiveLightParamsForTex (frame_tex, &frame_params))
		{
			params.material  = frame_params.material;
			params.meanEmiss = frame_params.meanEmiss;
			params.angleInner = frame_params.angleInner;
			params.angleOuter = frame_params.angleOuter;
			params.projector = frame_params.projector;
			VectorCopy (frame_params.color, params.color);
		}
		else
		{
			Atomic_AddUInt32 (&rt_emis_stats.frame_off, 1);
			if (watch)
				Atomic_AddUInt32 (&watch->frame_off, 1);
			RT_EmisNoteSkip (frame_tex->name, "dark animation frame");
			VectorCopy (vec3_origin, params.color);
		}
	}

	const QrTransform transf = s->has_transform ? s->transform : RT_GetBrushModelMatrix (s->ent);
	const int        vertcount = s->surf->numedges;
	const QrVertex  *verts = rtallbrushvertices + s->surf->vbo_firstvert;

	if (vertcount < 3)
	{
		Atomic_AddUInt32 (&rt_emis_stats.degenerate, 1);
		if (watch)
			Atomic_AddUInt32 (&watch->degenerate, 1);
		return;
	}

	rt_brush_emissive_local_fit_t       local_fit_buf;
	const rt_brush_emissive_local_fit_t *local_fit = NULL;

	if (!is_static_geom && s->model != NULL && s->ent != NULL)
	{
		local_fit = RT_LookupBrushEmissiveFit (s->model, s->surf, verts, vertcount, &local_fit_buf);
	}
	else
	{
		RT_ComputeLocalBrushEmissiveFit (
			verts, vertcount,
			s->surf->plane ? s->surf->plane->normal : NULL,
			(s->surf->flags & SURF_PLANEBACK) != 0,
			&local_fit_buf);
		local_fit = &local_fit_buf;
	}

	if (!local_fit->valid || local_fit->total_area <= 0.0f)
	{
		Atomic_AddUInt32 (&rt_emis_stats.degenerate, 1);
		if (watch)
			Atomic_AddUInt32 (&watch->degenerate, 1);
		return;
	}

	const float total_area = local_fit->total_area;
	const qboolean fit_ok = local_fit->fit_ok != 0;
	vec3_t A, B, C, world_center, normal;
	RT_TransformBrushEmissiveFit (local_fit, &transf, A, B, C, world_center, normal);

	rt_light_t *style_ov = RT_LIGHT_Find (light_tex->name);
	const qboolean style_override = (style_ov != NULL && style_ov->has_style);

	if ((style_override || light_tex->rtlightstyles) && CVAR_TO_BOOL (rt_light_styles))
	{
		const float style_scale =
		    style_override ? CLAMP (0.0f, (float)d_lightstylevalue[CLAMP (0, style_ov->style, 255)] * (1.0f / 256.0f), 1.0f)
		                   : RT_SurfaceLightStyleScale (s->surf, world_center);

		if (watch)
		{
			RT_EmisSkipLock ();
			if (style_scale < watch->min_style_scale)
				watch->min_style_scale = style_scale;
			if (watch->style_count == 0)
			{
				for (int i = 0; i < MAXLIGHTMAPS && s->surf->styles[i] != 255; i++)
					watch->styles[watch->style_count++] = s->surf->styles[i];
			}
			RT_EmisSkipUnlock ();
		}

		if (!is_static_geom)
		{
			VectorScale (params.color, style_scale, params.color);

			if (style_scale <= 0.0f)
			{
				Atomic_AddUInt32 (&rt_emis_stats.style_off, 1);
				if (watch)
					Atomic_AddUInt32 (&watch->style_off, 1);
				RT_EmisNoteSkip (light_tex->name, "lightstyle off");
				return;
			}
		}
	}

	QrTexturedAreaLightUploadInfo light_info = {0};
	light_info.uniqueID  = RT_GetBrushSurfUniqueId (s->entuniqueid, s->model, s->surf, 0);
	light_info.material  = params.material;
	light_info.meanEmiss = params.meanEmiss;
	light_info.angleInner = params.angleInner;
	light_info.angleOuter = params.angleOuter;
	light_info.projector = params.projector ? 1.0f : 0.0f;
	RT_FillAreaLightShafts (&light_info, &params);
	light_info.area      = total_area;
	light_info.fit       = 0;
	light_info.isStatic  = is_static_geom ? 1 : 0;
	VectorCopy (normal, light_info.normal.data);

	qboolean poly_ok = false;

	/* A light reading the mask has to keep the surface's own geometry, so the surface's uv is
	   kept aside whether or not a single polygon can hold the face. */
	const qboolean uv_ok = (vertcount <= RT_MAX_UV_SPLIT_VERTS);
	QrFloat2D      surfuv[RT_MAX_UV_SPLIT_VERTS];

	if (uv_ok)
	{
		for (int i = 0; i < vertcount; i++)
		{
			surfuv[i].data[0] = verts[i].texCoord[0];
			surfuv[i].data[1] = verts[i].texCoord[1];
		}
	}

	if (fit_ok && vertcount <= MAX_TEXTURED_AREA_LIGHT_VERTS)
	{
		for (int i = 0; i < vertcount; i++)
			light_info.uvVerts[i] = surfuv[i];

		light_info.numVerts = vertcount;
		VectorCopy (A, light_info.A.data);
		VectorCopy (B, light_info.B.data);
		VectorCopy (C, light_info.C.data);
		poly_ok = true;
	}

	/* A masked surface too complex for one light is cut into the convex pieces it is made of,
	   each with the uv of its own corners, and each becomes a light of its own. Cutting is
	   preferred over the square below because the square would read the mask over a shape the
	   surface does not have, and it is preferred over dropping the light because the surface
	   does glow, only not evenly. */
	if (!poly_ok && fit_ok && uv_ok && light_masked)
	{
		rt_uv_piece_t pieces[RT_MAX_UV_SPLIT_PIECES];
		const int     max_pieces = (max_polys < RT_MAX_UV_SPLIT_PIECES) ? max_polys : RT_MAX_UV_SPLIT_PIECES;
		const int     num = RT_SplitUvPolygon (surfuv, vertcount, pieces, max_pieces);

		if (num > 0)
		{
			vec3_t ab;
			CrossProduct (A, B, ab);
			const float jacobian = VectorLength (ab);
			int         uploaded = 0;
			int         refused  = 0;
			float       proxy_area = 0.0f;
			vec3_t      proxy_center = { 0.0f, 0.0f, 0.0f };
			vec3_t      proxy_normal = { 0.0f, 0.0f, 0.0f };

			for (int i = 0; i < num; i++)
			{
				const float area = (float) fabs (RT_UvPolyArea (pieces[i].verts, pieces[i].count)) * jacobian;

				if (area < min_area)
				{
					QrTexturedAreaLightUploadInfo piece = light_info;
					vec3_t                      piece_center;

					Atomic_AddUInt32 (&rt_emis_stats.too_small, 1);
					refused++;

					for (int k = 0; k < pieces[i].count; k++)
						piece.uvVerts[k] = pieces[i].verts[k];

					piece.numVerts = pieces[i].count;
					piece.area     = area;
					piece.fit      = 1;
					VectorCopy (A, piece.A.data);
					VectorCopy (B, piece.B.data);
					VectorCopy (C, piece.C.data);

					RT_TexturedAreaLightCenter (&piece, piece_center);
					VectorMA (proxy_center, area, piece_center, proxy_center);
					VectorMA (proxy_normal, area, light_info.normal.data, proxy_normal);
					proxy_area += area;
					continue;
				}

				QrTexturedAreaLightUploadInfo piece = light_info;

				for (int k = 0; k < pieces[i].count; k++)
					piece.uvVerts[k] = pieces[i].verts[k];

				piece.numVerts = pieces[i].count;
				piece.area     = area;
				piece.uniqueID = RT_GetBrushSurfUniqueId (s->entuniqueid, s->model, s->surf, (uint64_t) (i + 1));
				piece.fit      = 1;
				VectorCopy (A, piece.A.data);
				VectorCopy (B, piece.B.data);
				VectorCopy (C, piece.C.data);
				VectorCopy (params.color, piece.color.data);

				RT_UploadEmissiveLight (&piece, is_static_geom, s->surf, light_tex);
				uploaded++;
			}

			if (proxy_area > 0.0f && proxy_area >= proxy_floor)
			{
				int before = rt_wldlights_proxy_count;

				VectorScale (proxy_center, 1.0f / proxy_area, proxy_center);
				RT_EmitEmissiveProxyLight (light_info.uniqueID, light_tex ? light_tex->name : NULL,
				                           proxy_center, proxy_normal, vec3_origin, proxy_area, params.color,
				                           &params, 0.0f, is_static_geom);

				if (rt_wldlights_proxy_count > before)
				{
					rt_wldlights_proxy_surf[before] = s->surf;
					VectorCopy (params.color, rt_wldlights_proxy_color[before]);
				}
			}

			if (uploaded > 0)
			{
				if (watch)
					Atomic_AddUInt32 (&watch->lights, uploaded);

				return;
			}

			if (refused > 0)
				return;
		}
	}

	/* What is left is a face no single polygon holds: one with more corners than a light carries,
	   or one whose uv collapses (no fit), and a masked one with more corners than can be cut up.
	   A square over the surface's own area keeps the light's energy, which is all an unmasked
	   texture needs. */
	if (!poly_ok)
	{
		/* The square stands for the surface and carries a uv of its own, so the mask cannot be
		   read through it: a sample of it would land on a point of the texture the surface does
		   not cover, and a face whose uv the light cannot follow, or one larger than the cut
		   takes, would flicker with that sample instead of glowing evenly. It keeps the mean of
		   the mask instead, which is the emission an unmasked light carries as well. */
		light_info.material = QR_NO_MATERIAL;

		const float L = sqrt (total_area);

		vec3_t axis = {0, 0, 1};
		if (fabs (normal[2]) > 0.9f)
			RT_VEC3_SET (axis, 1, 0, 0);

		vec3_t u, v;
		CrossProduct (axis, normal, u);
		VectorNormalize (u);
		CrossProduct (normal, u, v);

		vec3_t corner;
		VectorMA (world_center, -0.5f * L, u, corner);
		VectorMA (corner, -0.5f * L, v, corner);

		light_info.numVerts = 4;
		light_info.uvVerts[0].data[0] = 0.0f; light_info.uvVerts[0].data[1] = 0.0f;
		light_info.uvVerts[1].data[0] = 1.0f; light_info.uvVerts[1].data[1] = 0.0f;
		light_info.uvVerts[2].data[0] = 1.0f; light_info.uvVerts[2].data[1] = 1.0f;
		light_info.uvVerts[3].data[0] = 0.0f; light_info.uvVerts[3].data[1] = 1.0f;

		VectorScale (u, L, light_info.A.data);
		VectorScale (v, L, light_info.B.data);
		VectorCopy (corner, light_info.C.data);
	}

	light_info.fit = fit_ok ? 1 : 0;

	VectorCopy (params.color, light_info.color.data);

	if (watch)
		Atomic_AddUInt32 (&watch->lights, 1);

	if (params.glow)
	{
		if (poly_ok)
		{
			QrTexturedAreaLightUploadInfo polys[RT_MAX_EMISSIVE_POLYS_PER_FACE];
			qboolean                  size_refused = false;
			qboolean                  no_support = false;
			const int num = RT_EmissiveGlowPolygons (s, light_info.uvVerts, light_info.numVerts, A, B, &params,
			                                        &light_info, polys, max_polys, min_area, &size_refused, &no_support);

			if (num > 0)
			{
				Atomic_AddUInt32 (&rt_emis_stats.glow_faces, 1);
				Atomic_AddUInt32 (&rt_emis_stats.glow_lights, num);

				for (int i = 0; i < num; i++)
					RT_UploadEmissiveLight (&polys[i], is_static_geom, s->surf, light_tex);

				return;
			}

			if (size_refused)
				return;

			if (no_support)
			{
				Atomic_AddUInt32 (&rt_emis_stats.glow_no_support, 1);
				return;
			}
		}

		/* No glow polygon survived (too many repetitions, or a surface that has no uv fit):
		   the whole surface keeps the light instead. */
		Atomic_AddUInt32 (&rt_emis_stats.glow_fallback, 1);
	}

	if (light_info.area < min_area)
	{
		vec3_t center;

		Atomic_AddUInt32 (&rt_emis_stats.too_small, 1);

		if (light_info.area >= proxy_floor)
		{
			int before = rt_wldlights_proxy_count;

			RT_TexturedAreaLightCenter (&light_info, center);
			RT_EmitEmissiveProxyLight (light_info.uniqueID, light_tex ? light_tex->name : NULL, center,
			                           light_info.normal.data, vec3_origin, light_info.area, params.color,
			                           &params, 0.0f, is_static_geom);

			if (rt_wldlights_proxy_count > before)
			{
				rt_wldlights_proxy_surf[before] = s->surf;
				VectorCopy (params.color, rt_wldlights_proxy_color[before]);
			}
		}

		return;
	}

	RT_UploadEmissiveLight (&light_info, is_static_geom, s->surf, light_tex);
}

/*
================
RT_OwnedFacesReset / RT_FaceOwnedBySubmodel

Whether a face of the world belongs to an inline submodel (a door, a platform) is a property
of the BSP, so it is answered once per map instead of walking the submodel table once per
face: the collector asks it for every face, and the world of ad_mountain has 393 submodels
over 25k faces. Like the surface packs, this table is sized off the render tasks by
RT_BrushClusterCacheReset; the fallback keeps the answer when it was not built.
================
*/
static uint8_t        *rt_ownedfaces;
static const qmodel_t *rt_ownedfaces_model;
static int             rt_ownedfaces_count;

static void RT_OwnedFacesReset (void)
{
	Mem_Free (rt_ownedfaces);
	rt_ownedfaces = NULL;
	rt_ownedfaces_model = NULL;
	rt_ownedfaces_count = 0;

	const qmodel_t *model = cl.worldmodel;

	if (!model || !model->surfaces || !model->submodels || model->numsubmodels <= 0 || model->numsurfaces <= 0)
		return;

	rt_ownedfaces = Mem_Alloc ((size_t) model->numsurfaces);

	for (int j = 1; j < model->numsubmodels; j++)
	{
		const dmodel_t *sm    = &model->submodels[j];
		int             first = sm->firstface;
		int             last  = sm->firstface + sm->numfaces;

		if (first < 0)
			first = 0;
		if (last > model->numsurfaces)
			last = model->numsurfaces;
		if (last > first)
			memset (rt_ownedfaces + first, 1, (size_t) (last - first));
	}

	rt_ownedfaces_model = model;
	rt_ownedfaces_count = model->numsurfaces;
}

static qboolean RT_FaceOwnedBySubmodel (const qmodel_t *model, int surfindex)
{
	if (!model)
		return false;

	if (rt_ownedfaces && model == rt_ownedfaces_model && surfindex >= 0 && surfindex < rt_ownedfaces_count)
		return rt_ownedfaces[surfindex] != 0;

	for (int j = 1; j < model->numsubmodels; j++)
	{
		const dmodel_t *sm = &model->submodels[j];

		if (surfindex >= sm->firstface && surfindex < sm->firstface + sm->numfaces)
			return true;
	}

	return false;
}

static void RT_CollectWorldEmissiveLights (void)
{
	qmodel_t *model = cl.worldmodel;

	for (int i = 0; i < model->numsurfaces; i++)
	{
		if (RT_FaceOwnedBySubmodel (model, i))
			continue;

		msurface_t *surf = &model->surfaces[i];
		texture_t  *t    = surf->texinfo->texture;

		if (!t || !t->gltexture)
			continue;

		if (surf->flags & (SURF_DRAWSKY | SURF_NOTEXTURE))
			continue;

		gltexture_t *light_tex = RT_CanonicalLightTex (t, 0);

		if (!light_tex)
			continue;

		rt_uploadsurf_state_t state = {
			.entuniqueid = ENT_UNIQUEID_WORLD,
			.ent = NULL,
			.model = model,
			.surf = surf,
			.diffuse_tex = light_tex,
			.light_tex = light_tex,
			.lightmap_tex = (surf->lightmaptexturenum >= 0) ? lightmaps[surf->lightmaptexturenum].texture : greytexture,
			.alpha = 1.0f,
		};

		RT_AddEmissiveLight (&state);
	}
}

static void RT_CollectWorldEmissiveLightsAndBuild (void)
{
	rt_wldlights_emissive_count = 0;
	rt_wldlights_proxy_count = 0;
	rt_wldlights_dynamic_count = 0;
	rt_wldlights_upload_baked = false;
	rt_wldlights_style_accepted_dirty = true;

	memset (&rt_emis_stats, 0, sizeof (rt_emis_stats));

	RT_EmisSkipLock ();
	rt_emis_skip_num = 0;
	RT_EmisSkipUnlock ();

	RT_EmisWatchFrameEnd ();

	RT_DtalGroups_BeginCollect ();
	RT_CollectWorldEmissiveLights ();
	rt_wldlights_proxy_world_count = rt_wldlights_proxy_count;
	RT_DtalGroups_Rebuild ();
	RT_DtalGroups_EmitProxies ();
}

void RT_RecollectWorldEmissiveLights (void)
{
	RT_CollectWorldEmissiveLightsAndBuild ();
}

qboolean RT_AliasTextureCanEmitLight (gltexture_t *tex)
{
	rt_emissive_params_t params;
	return tex != NULL && RT_EmissiveLightParamsForTex (tex, &params) && params.material != QR_NO_MATERIAL;
}

#define RT_BRUSHCLUSTER_CACHE_SIZE 2048

typedef struct
{
	const entity_t *ent;
	int             vbo_firstvert;
	vec3_t          origin;
	int             cluster;
} rt_brushcluster_cacheentry_t;

typedef struct
{
	uint32_t                     generation;
	rt_brushcluster_cacheentry_t entries[RT_BRUSHCLUSTER_CACHE_SIZE];
} rt_brushcluster_cache_t;

static THREAD_LOCAL rt_brushcluster_cache_t rt_brushcluster_cache;

static rt_brushcluster_cacheentry_t *RT_BrushClusterCacheEntry (size_t index)
{
	const uint32_t brush_gen = RT_LoadNonZeroGeneration (&rt_brushcluster_cache_generation);
	if (RT_CacheGenerationStale (rt_brushcluster_cache.generation, brush_gen))
	{
		memset (rt_brushcluster_cache.entries, 0, sizeof (rt_brushcluster_cache.entries));
		rt_brushcluster_cache.generation = brush_gen;
	}

	return &rt_brushcluster_cache.entries[index];
}

void RT_BrushClusterCacheReset (void)
{
	RT_BumpNonZeroGeneration (&rt_brushcluster_cache_generation);

	RT_BuriedCacheReset ();

	/* New faces and a new light set: the per surface answers of the old map are void. Both
	   tables are sized here, where no render task runs, and never during a frame. */
	RT_SurfacePacksReset ();
	RT_OwnedFacesReset ();
}

static int RT_ResolveBrushSurfCluster (const rt_uploadsurf_state_t *s, const QrVertex *verts, int numverts)
{
	const size_t idx = ((size_t) s->ent / sizeof (void *) + (size_t) s->surf->vbo_firstvert) % RT_BRUSHCLUSTER_CACHE_SIZE;
	rt_brushcluster_cacheentry_t *ce = RT_BrushClusterCacheEntry (idx);

	if (ce->ent == s->ent && ce->vbo_firstvert == s->surf->vbo_firstvert &&
		VectorCompare (ce->origin, s->ent->origin))
	{
		return ce->cluster;
	}

	vec3_t centroid = {0, 0, 0};

	for (int i = 0; i < numverts; i++)
	{
		centroid[0] += verts[i].position[0];
		centroid[1] += verts[i].position[1];
		centroid[2] += verts[i].position[2];
	}

	if (numverts > 0)
		VectorScale (centroid, 1.0f / (float) numverts, centroid);
	VectorAdd (centroid, s->ent->origin, centroid);

	ce->ent = s->ent;
	ce->vbo_firstvert = s->surf->vbo_firstvert;
	VectorCopy (s->ent->origin, ce->origin);
	ce->cluster = RT_ResolvePointCluster (centroid);

	return ce->cluster;
}

static qboolean RT_BatchSurfaceNeedsEmissive (const rt_uploadsurf_state_t *s)
{
	if (s->model == cl.worldmodel || rt_movable_upload_entry != NULL || rt_static_brush_upload_active)
		return false;
	return !s->has_precomputed_flags || s->may_emit_light || rt_light_report_filter.string[0] != '\0';
}

static void RT_BatchSurfaceAttributes (const rt_uploadsurf_state_t *s, QrVertex *batch_verts, int num_surf_verts)
{
	if (s->ent && s->model != cl.worldmodel)
	{
		const double   prof_cluster = RT_Prof_Begin ();
		const uint32_t cluster = (uint32_t)RT_ResolveBrushSurfCluster (s, batch_verts, num_surf_verts);
		RT_Prof_End (RT_PROF_BRUSH_CLUSTER, prof_cluster);

		for (int i = 0; i < num_surf_verts; i++)
			batch_verts[i].cluster = cluster;
	}

	if (CVAR_TO_BOOL (rt_light_styles) && (!s->has_precomputed_flags || s->has_light_styles))
	{
		const double      prof_matrix = RT_Prof_Begin ();
		const QrTransform transform = s->has_transform ? s->transform : RT_GetBrushModelMatrix (s->ent);
		RT_Prof_End (RT_PROF_BRUSH_MATRIX, prof_matrix);
		const double   prof_styles = RT_Prof_Begin ();
		const uint32_t packed_styles = RT_PackSurfaceLightStyles (s, batch_verts, num_surf_verts, &transform);
		RT_Prof_End (RT_PROF_BRUSH_STYLES, prof_styles);

		if (packed_styles != 0)
		{
			for (int i = 0; i < num_surf_verts; i++)
				batch_verts[i].lightStyles = packed_styles;
		}
	}
}

static qboolean RT_BatchSurfaceIsEmissionRayOnly (const rt_uploadsurf_state_t *s)
{
	if (s->has_precomputed_flags)
		return s->emission_ray_only;

	rt_emissive_params_t emissive_params;
	return !RT_EmissiveLightParamsForTex (s->light_tex ? s->light_tex : s->diffuse_tex, &emissive_params);
}

static void RT_BatchSurface (cb_context_t *cbx, const rt_uploadsurf_state_t *s, uint32_t *brushpasses)
{
	int num_surf_verts = s->surf->numedges;
	int num_surf_indices = RT_GetFanIndexCount (num_surf_verts);

	if (RT_BatchSurfaceNeedsEmissive (s))
	{
		const double prof_lights = RT_Prof_Begin ();
		RT_AddEmissiveLight (s);
		RT_Prof_End (RT_PROF_BRUSH_LIGHTS, prof_lights);
	}

	if (cbx->batch_indices_count + num_surf_indices > MAX_BATCH_INDICES ||
	    cbx->batch_verts_count + num_surf_verts > MAX_BATCH_VERTS)
	{
		RT_FlushBatch (cbx, s, brushpasses);
	}

	const double prof_pack = RT_Prof_Begin ();
	RT_WriteFanIndices (cbx->batch_verts_count, num_surf_verts, &cbx->batch_indices[cbx->batch_indices_count]);
	QrVertex       *batch_verts = &cbx->batch_verts[cbx->batch_verts_count];
	const QrVertex *src_verts = rtallbrushvertices + s->surf->vbo_firstvert;
	for (int i = 0; i < num_surf_verts; i++)
		batch_verts[i] = src_verts[i];

	RT_BatchSurfaceAttributes (s, batch_verts, num_surf_verts);
	if (RT_BatchSurfaceIsEmissionRayOnly (s))
		cbx->batch_emission_ray_only = true;

	cbx->batch_indices_count += num_surf_indices;
	cbx->batch_verts_count += num_surf_verts;
	RT_Prof_End (RT_PROF_BRUSH_PACK, prof_pack);
}

/*
================
GL_WaterAlphaForEntitySurface -- ericw

Returns the water alpha to use for the entity and surface combination.
================
*/
float GL_WaterAlphaForEntitySurface (entity_t *ent, msurface_t *s)
{
	float entalpha;
	if (r_lightmap_cheatsafe)
		entalpha = 1;
	else if (ent == NULL || ent->alpha == ENTALPHA_DEFAULT)
		entalpha = GL_WaterAlphaForSurface (s);
	else
		entalpha = ENTALPHA_DECODE (ent->alpha);
	return entalpha;
}

/*
================
R_DrawTextureChains_ShowTris -- johnfitz
================
*/
void R_DrawTextureChains_ShowTris (cb_context_t *cbx, qmodel_t *model, texchain_t chain)
{
	int         i;
	msurface_t *s;
	texture_t  *t;
	float       color[] = {1.0f, 1.0f, 1.0f};
	const float alpha = 1.0f;

    const static QrTransform tr = RT_TRANSFORM_IDENTITY;

	for (i = 0; i < model->numtextures; i++)
	{
		t = model->textures[i];
		if (!t)
			continue;

		for (s = t->texturechains[chain]; s; s = s->texturechains[chain])
			DrawGLPoly (
				cbx, RT_UNIQUEID_DONTCARE,
				s->polys, color, alpha, 
				&tr, NULL, 
				CVAR_TO_BOOL (r_showtris) ? DRAW_GL_POLY_TYPE_SHOWTRI : DRAW_GL_POLY_TYPE_SHOWTRI_NODEPTH);
	}
}

/*
================
RT_UploadStatesMatch

True when two consecutive surfaces of a world texture chain produce the same upload, so
that the second one continues the batch of the first.

Everything the upload of the batch reads is compared. Left out are the surface, whose
vertex range, unique id and packed light styles travel per surface inside the batch, and
the lightmap page, which the upload does not read: it names a texture of the rasterizer's
lightmap pass, and no per surface state is taken from it.
================
*/
static qboolean RT_UploadStatesMatch (const rt_uploadsurf_state_t *cur, const rt_uploadsurf_state_t *last)
{
	if (cur->is_teleport || last->is_teleport)
	{
		// the portal of a teleport surface is resolved into the uploaded geometry
		return false;
	}

	return cur->entuniqueid == last->entuniqueid &&
	       cur->ent == last->ent &&
	       cur->model == last->model &&
	       cur->diffuse_tex == last->diffuse_tex &&
	       cur->light_tex == last->light_tex &&
	       cur->alpha_test == last->alpha_test &&
	       cur->alpha_transmission == last->alpha_transmission &&
	       cur->alpha == last->alpha &&
	       cur->use_zbias == last->use_zbias &&
	       cur->is_warp == last->is_warp &&
	       cur->is_water == last->is_water &&
	       cur->is_acid == last->is_acid &&
	       cur->is_animated == last->is_animated;
}

/*
================
RT_ShouldSplitBatch

Decides whether the surface being batched opens a new upload.

rt_world_batch_merge 0 keeps the split that history left in these two chains: a new
lightmap page, and -- a comparison whose sign was never fixed -- an unchanged alpha, which
cuts a separate upload for nearly every water and animated surface of a map although their
vertex data, material and flags are the same. With it 1 the batch is split only when
something the upload carries really differs, so the surfaces of one texture share one
upload.
================
*/
static qboolean RT_ShouldSplitBatch (const rt_uploadsurf_state_t *cur, const rt_uploadsurf_state_t *last, qboolean legacy_split)
{
	if (CVAR_TO_BOOL (rt_world_batch_merge))
		return !RT_UploadStatesMatch (cur, last);

	return legacy_split;
}

typedef struct rt_water_chain_opts_s
{
	qmodel_t  *model;
	entity_t  *ent;
	texchain_t chain;
	int        entuniqueid;
	qboolean   filter_world;
	qboolean   upload_static;
	qboolean   upload_dynamic;
} rt_water_chain_opts_t;

static qboolean RT_ShouldEmitWaterSurface (const msurface_t *s, const texture_t *fallback_t, const rt_water_chain_opts_t *opts)
{
	if (!opts->filter_world)
		return true;
	const texture_t *surf_t = (s->texinfo && s->texinfo->texture) ? s->texinfo->texture : fallback_t;
	const qboolean   is_static = RT_IsStaticWorldWarpSurface (s, surf_t);
	return is_static ? opts->upload_static : opts->upload_dynamic;
}

static gltexture_t *RT_ResolveWaterLightmapTex (const msurface_t *s)
{
	return (s->lightmaptexturenum >= 0) ? lightmaps[s->lightmaptexturenum].texture : greytexture;
}

typedef struct rt_chain_tex_flags_s
{
	qboolean has_light_styles;
	qboolean emission_ray_only;
	qboolean may_emit_light;
} rt_chain_tex_flags_t;

static rt_chain_tex_flags_t RT_ComputeChainTexFlags (
	texture_t *t, gltexture_t *diffuse_tex, gltexture_t *light_tex, qboolean allow_tal, qboolean use_light_styles)
{
	rt_chain_tex_flags_t flags;
	gltexture_t *const   emis_tex = light_tex ? light_tex : diffuse_tex;
	gltexture_t *const   canon_light0 = RT_CanonicalLightTex (t, 0);
	rt_emissive_params_t emissive_params;

	flags.emission_ray_only = !RT_EmissiveLightParamsForTex (emis_tex, &emissive_params);
	flags.may_emit_light = allow_tal && emis_tex != NULL && emis_tex->rtislight && emis_tex->rtlightgain > 0.0f;
	flags.has_light_styles = use_light_styles && canon_light0 != NULL && canon_light0->rtlightstyles;
	return flags;
}

static void RT_DrawWaterTextureChain (cb_context_t *cbx, texture_t *t, const rt_water_chain_opts_t *opts, uint32_t *brushpasses)
{
	msurface_t           *head = t ? t->texturechains[opts->chain] : NULL;
	rt_uploadsurf_state_t last_state = {0};

	if (!head || !(head->flags & SURF_DRAWTURB))
		return;
	if (!RT_ShouldEmitWaterSurface (head, t, opts))
		return;

	RT_ClearBatch (cbx);

	/* All three name a property of the texture: R_TextureAnimation is read at frame 0 of
	   the cycle and cl.time is fixed for the frame, so they do not vary between the
	   surfaces of this chain. */
	gltexture_t *anim_tex = R_TextureAnimation (t, 0)->gltexture;
	gltexture_t *surf_tex = (anim_tex && anim_tex->rthasmaterial) ? anim_tex : t->gltexture;
	gltexture_t *light_tex = RT_CanonicalLightTex (t, 0);
	gltexture_t *resolved_light = light_tex ? light_tex : surf_tex;
	const QrTransform model_transform = RT_GetBrushModelMatrix (opts->ent);
	const rt_chain_tex_flags_t tex_flags = RT_ComputeChainTexFlags (
		t, surf_tex, resolved_light, RT_AllowTexturedAreaLights (), CVAR_TO_BOOL (rt_light_styles));

	for (msurface_t *s = head; s; s = s->texturechains[opts->chain])
	{
		if (!RT_ShouldEmitWaterSurface (s, t, opts))
			continue;

		rt_uploadsurf_state_t cur_state = {
			.entuniqueid = opts->entuniqueid,
			.ent = opts->ent,
			.model = opts->model,
			.surf = s,
			.diffuse_tex = surf_tex,
			.light_tex = resolved_light,
			.lightmap_tex = RT_ResolveWaterLightmapTex (s),
			.transform = model_transform,
			.has_transform = true,
			.alpha_test = false,
			.alpha = GL_WaterAlphaForEntitySurface (opts->ent, s),
			.use_zbias = false,
			.is_warp = true,
			.is_water = s->flags & SURF_DRAWWATER,
			.is_acid = s->flags & SURF_DRAWSLIME,
			.is_teleport = (s->flags & SURF_DRAWTELE),
			.has_light_styles = tex_flags.has_light_styles && (s->styles[0] != 255),
			.emission_ray_only = tex_flags.emission_ray_only,
			.may_emit_light = tex_flags.may_emit_light,
			.has_precomputed_flags = true,
		};

		const qboolean legacy_split = cur_state.lightmap_tex != last_state.lightmap_tex ||
		                              fabsf (cur_state.alpha - last_state.alpha) < 0.001f;
		if (RT_ShouldSplitBatch (&cur_state, &last_state, legacy_split))
			RT_FlushBatch (cbx, &last_state, brushpasses);

		RT_BatchSurface (cbx, &cur_state, brushpasses);
		last_state = cur_state;
	}

	RT_FlushBatch (cbx, &last_state, brushpasses);
}

static void RT_DrawTextureChains_WaterFiltered (
	cb_context_t *cbx, qmodel_t *model, entity_t *ent, texchain_t chain, int entuniqueid,
	qboolean upload_static_world, qboolean upload_dynamic_world)
{
	const rt_water_chain_opts_t opts = {
		.model = model,
		.ent = ent,
		.chain = chain,
		.entuniqueid = entuniqueid,
		.filter_world = (model == cl.worldmodel && ent == NULL),
		.upload_static = upload_static_world,
		.upload_dynamic = upload_dynamic_world,
	};

	uint32_t brushpasses = 0;
	for (int i = 0; i < model->numtextures; ++i)
		RT_DrawWaterTextureChain (cbx, model->textures[i], &opts, &brushpasses);

	Atomic_AddUInt32 (&rs_brushpasses, brushpasses);
}

/*
================
R_DrawTextureChains_Water -- johnfitz
================
*/
void R_DrawTextureChains_Water (cb_context_t *cbx, qmodel_t *model, entity_t *ent, texchain_t chain, int entuniqueid)
{
	RT_DrawTextureChains_WaterFiltered (cbx, model, ent, chain, entuniqueid, false, true);
}

void R_DrawTextureChains_Animated (cb_context_t *cbx, qmodel_t *model)
{
	int                   i;
	msurface_t           *s;
	texture_t            *t;
	rt_uploadsurf_state_t last_state = {0};
	const QrTransform     world_transform = RT_GetBrushModelMatrix (NULL);
	const qboolean        allow_tal = RT_AllowTexturedAreaLights ();
	const qboolean        use_light_styles = CVAR_TO_BOOL (rt_light_styles);

	uint32_t brushpasses = 0;
	for (i = 0; i < model->numtextures; ++i)
	{
		t = model->textures[i];

		if (!t || !t->texturechains[chain_world] || !t->anim_total)
			continue;
		if (t->texturechains[chain_world]->flags & (SURF_DRAWTURB | SURF_DRAWTILED | SURF_NOTEXTURE))
			continue;

		RT_ClearBatch (cbx);

		gltexture_t *diffuse_tex = R_TextureAnimation (t, 0)->gltexture;
		if (!diffuse_tex)
			diffuse_tex = t->gltexture;

		gltexture_t *light_tex = t->gltexture;
		if (diffuse_tex->rthasmaterial)
			light_tex = diffuse_tex;

		const qboolean alpha_test = (t->texturechains[chain_world]->flags & SURF_DRAWFENCE) != 0 ||
		                            (diffuse_tex && diffuse_tex->rtalphatest);
		const rt_chain_tex_flags_t tex_flags = RT_ComputeChainTexFlags (t, diffuse_tex, light_tex, allow_tal, use_light_styles);

		for (s = t->texturechains[chain_world]; s; s = s->texturechains[chain_world])
		{
			if (s->flags & SURF_DRAWSKY)
				continue;

			rt_uploadsurf_state_t cur_state = {
				.entuniqueid = ENT_UNIQUEID_WORLD,
				.ent = NULL,
				.model = model,
				.surf = s,
				.diffuse_tex = diffuse_tex,
				.light_tex = light_tex,
				.lightmap_tex = (s->lightmaptexturenum >= 0) ? lightmaps[s->lightmaptexturenum].texture : greytexture,
				.transform = world_transform,
				.has_transform = true,
				.alpha_test = alpha_test,
				.alpha_transmission = diffuse_tex && diffuse_tex->rtalphatest,
				.alpha = 1.0f,
				.use_zbias = false,
				.is_warp = false,
				.is_water = false,
				.is_acid = false,
				.is_teleport = false,
				.is_animated = true,
				.has_light_styles = tex_flags.has_light_styles && (s->styles[0] != 255),
				.emission_ray_only = tex_flags.emission_ray_only,
				.may_emit_light = tex_flags.may_emit_light,
				.has_precomputed_flags = true,
			};

			if (RT_ShouldSplitBatch (&cur_state, &last_state, cur_state.lightmap_tex != last_state.lightmap_tex))
			{
				RT_FlushBatch (cbx, &last_state, &brushpasses);
			}

			RT_BatchSurface (cbx, &cur_state, &brushpasses);
			last_state = cur_state;
		}

		RT_FlushBatch (cbx, &last_state, &brushpasses);
	}

	Atomic_AddUInt32 (&rs_brushpasses, brushpasses);
}

static qboolean RT_TryCoverBrushSurface (
	const rt_uploadsurf_state_t *cur_state, qboolean emit_if_covered,
	uint32_t *covered_surfs, uint32_t *covered_emis_us)
{
	if (!RT_StaticMovableCovers (cur_state))
		return false;

	(*covered_surfs)++;

	if (cur_state->model != cl.worldmodel && emit_if_covered)
	{
		const double prof_lights = RT_Prof_Begin ();
		RT_AddEmissiveLight (cur_state);

		if (prof_lights != 0.0)
			(*covered_emis_us) += (uint32_t)((Sys_DoubleTime () - prof_lights) * 1e6);

		RT_Prof_End (RT_PROF_BRUSH_LIGHTS, prof_lights);
	}
	return true;
}

static void RT_CommitBrushPassCounters (
	entity_t *ent, uint32_t brushpasses, uint32_t visitedSurfaces,
	uint32_t coveredSurfaces, uint32_t coveredEmissiveUs)
{
	if (brushpasses != 0)
		Atomic_AddUInt32 (&rs_brushpasses, brushpasses);
	if (coveredSurfaces != 0)
		Atomic_AddUInt32 (&rs_covered_surfaces, coveredSurfaces);
	if (coveredEmissiveUs != 0)
		Atomic_AddUInt32 (&rs_covered_emissive_us, coveredEmissiveUs);
	if (ent != NULL && visitedSurfaces != 0 && coveredSurfaces == visitedSurfaces)
		Atomic_AddUInt32 (&rs_covered_models, 1u);
}

/*
================
R_DrawTextureChains_Multitexture
================
*/
void R_DrawTextureChains_Multitexture (
	cb_context_t *cbx, qmodel_t *model, entity_t *ent, texchain_t chain, const float alpha, int texstart, int texend, int entuniqueid)
{
	int                   i;
	msurface_t           *s;
	texture_t            *t;
	qboolean              use_zbias = (gl_zfix.value && model != cl.worldmodel);
	int                   ent_frame = ent != NULL ? ent->frame : 0;
	rt_uploadsurf_state_t last_state = {0};
	const QrTransform     model_transform = RT_GetBrushModelMatrix (ent);
	const qboolean        allow_tal = RT_AllowTexturedAreaLights ();
	const qboolean        use_light_styles = CVAR_TO_BOOL (rt_light_styles);
	const qboolean        filter_active = rt_light_report_filter.string[0] != '\0';

	uint32_t brushpasses = 0;
	uint32_t coveredSurfaces = 0;
	uint32_t visitedSurfaces = 0;
	uint32_t coveredEmissiveUs = 0;
	for (i = texstart; i < texend; ++i)
	{
		t = model->textures[i];

		if (!t || !t->texturechains[chain] || t->texturechains[chain]->flags & (SURF_DRAWTURB | SURF_DRAWTILED | SURF_NOTEXTURE))
			continue;

		if (ent == NULL && t->anim_total != 0)
			continue;

		RT_ClearBatch (cbx);

		gltexture_t *diffuse_tex = R_TextureAnimation (t, ent_frame)->gltexture;
		const qboolean alpha_test = (t->texturechains[chain]->flags & SURF_DRAWFENCE) != 0 ||
		                            (diffuse_tex && diffuse_tex->rtalphatest);

		gltexture_t *light_tex = RT_CanonicalLightTex (t, ent_frame);
		const rt_chain_tex_flags_t tex_flags = RT_ComputeChainTexFlags (t, diffuse_tex, light_tex, allow_tal, use_light_styles);

		for (s = t->texturechains[chain]; s; s = s->texturechains[chain])
		{
			if (s->flags & SURF_DRAWSKY)
				continue;

			visitedSurfaces++;

			rt_uploadsurf_state_t cur_state = {
				.entuniqueid = entuniqueid,
				.ent = ent,
				.model = model,
				.surf = s,
				.diffuse_tex = diffuse_tex,
				.light_tex = light_tex,
				.lightmap_tex = (s->lightmaptexturenum >= 0) ? lightmaps[s->lightmaptexturenum].texture : greytexture,
				.transform = model_transform,
				.has_transform = true,
				.alpha_test = alpha_test,
				.alpha_transmission = diffuse_tex && diffuse_tex->rtalphatest,
				.alpha = alpha,
				.use_zbias = use_zbias,
				.is_warp = false,
				.is_water = false,
				.is_acid = false,
				.is_teleport = false,
				.has_light_styles = tex_flags.has_light_styles && (s->styles[0] != 255),
				.emission_ray_only = tex_flags.emission_ray_only,
				.may_emit_light = tex_flags.may_emit_light,
				.has_precomputed_flags = true,
			};

			if (RT_TryCoverBrushSurface (&cur_state, tex_flags.may_emit_light || filter_active,
			                             &coveredSurfaces, &coveredEmissiveUs))
				continue;

			if (cur_state.lightmap_tex != last_state.lightmap_tex)
			{
				RT_FlushBatch (cbx, &last_state, &brushpasses);
			}

			RT_BatchSurface (cbx, &cur_state, &brushpasses);
			last_state = cur_state;
		}

		RT_FlushBatch (cbx, &last_state, &brushpasses);
	}

	RT_CommitBrushPassCounters (ent, brushpasses, visitedSurfaces, coveredSurfaces, coveredEmissiveUs);
}

#define RT_LOCAL_BRUSH_MAX_SURFS   2048
#define RT_LOCAL_BRUSH_MAX_BUCKETS 256
#define RT_LOCAL_BRUSH_HASH_SIZE   512
#define RT_LOCAL_BRUSH_HASH_MASK   (RT_LOCAL_BRUSH_HASH_SIZE - 1)

typedef struct rt_local_brush_bucket_s
{
	texture_t *tex;
	int        head;
	qboolean   is_warp;
} rt_local_brush_bucket_t;

typedef struct rt_local_brush_tls_s
{
	msurface_t             *surfs[RT_LOCAL_BRUSH_MAX_SURFS];
	int                     next[RT_LOCAL_BRUSH_MAX_SURFS];
	rt_local_brush_bucket_t buckets[RT_LOCAL_BRUSH_MAX_BUCKETS];
	uint32_t                slot_gen[RT_LOCAL_BRUSH_HASH_SIZE];
	int                     slot_bucket[RT_LOCAL_BRUSH_HASH_SIZE];
	uint32_t                gen;
	int                     surf_count;
	int                     bucket_count;
} rt_local_brush_tls_t;

typedef struct rt_local_brush_ctx_s
{
	cb_context_t         *cbx;
	rt_local_brush_tls_t *tls;
	qmodel_t             *model;
	entity_t             *e;
	int                   entuniqueid;
	QrTransform           model_transform;
	float                 entalpha;
	int                   ent_frame;
	qboolean              use_zbias;
	qboolean              allow_tal;
	qboolean              use_light_styles;
	qboolean              filter_active;
	uint32_t              brushpasses;
	uint32_t              visitedSurfaces;
	uint32_t              coveredSurfaces;
	uint32_t              coveredEmissiveUs;
} rt_local_brush_ctx_t;

static THREAD_LOCAL rt_local_brush_tls_t rt_local_brush_tls;

static void RT_FlushLocalNormalBucket (rt_local_brush_ctx_t *ctx, const rt_local_brush_bucket_t *b)
{
	rt_local_brush_tls_t *const tls = ctx->tls;
	gltexture_t *const          diffuse_tex = R_TextureAnimation (b->tex, ctx->ent_frame)->gltexture;
	gltexture_t *const          light_tex = RT_CanonicalLightTex (b->tex, ctx->ent_frame);
	const rt_chain_tex_flags_t  tex_flags =
		RT_ComputeChainTexFlags (b->tex, diffuse_tex, light_tex, ctx->allow_tal, ctx->use_light_styles);
	const qboolean alpha_test = ((tls->surfs[b->head]->flags & SURF_DRAWFENCE) != 0) ||
	                            (diffuse_tex && diffuse_tex->rtalphatest);
	const qboolean alpha_transmission = diffuse_tex && diffuse_tex->rtalphatest;

	RT_ClearBatch (ctx->cbx);
	rt_uploadsurf_state_t last_state = {0};

	for (int sidx = b->head; sidx >= 0; sidx = tls->next[sidx])
	{
		msurface_t *const s = tls->surfs[sidx];
		ctx->visitedSurfaces++;

		rt_uploadsurf_state_t cur_state = {
			.entuniqueid = ctx->entuniqueid,
			.ent = ctx->e,
			.model = ctx->model,
			.surf = s,
			.diffuse_tex = diffuse_tex,
			.light_tex = light_tex,
			.lightmap_tex = (s->lightmaptexturenum >= 0) ? lightmaps[s->lightmaptexturenum].texture : greytexture,
			.transform = ctx->model_transform,
			.has_transform = true,
			.alpha_test = alpha_test,
			.alpha_transmission = alpha_transmission,
			.alpha = ctx->entalpha,
			.use_zbias = ctx->use_zbias,
			.is_warp = false,
			.is_water = false,
			.is_acid = false,
			.is_teleport = false,
			.has_light_styles = tex_flags.has_light_styles && (s->styles[0] != 255),
			.emission_ray_only = tex_flags.emission_ray_only,
			.may_emit_light = tex_flags.may_emit_light,
			.has_precomputed_flags = true,
		};

		if (RT_TryCoverBrushSurface (&cur_state, tex_flags.may_emit_light || ctx->filter_active,
		                             &ctx->coveredSurfaces, &ctx->coveredEmissiveUs))
			continue;

		if (cur_state.lightmap_tex != last_state.lightmap_tex)
			RT_FlushBatch (ctx->cbx, &last_state, &ctx->brushpasses);

		RT_BatchSurface (ctx->cbx, &cur_state, &ctx->brushpasses);
		last_state = cur_state;
	}

	RT_FlushBatch (ctx->cbx, &last_state, &ctx->brushpasses);
}

static void RT_FlushLocalWarpBucket (rt_local_brush_ctx_t *ctx, const rt_local_brush_bucket_t *b)
{
	rt_local_brush_tls_t *const tls = ctx->tls;
	gltexture_t *const          anim_tex = R_TextureAnimation (b->tex, 0)->gltexture;
	gltexture_t *const          surf_tex = (anim_tex && anim_tex->rthasmaterial) ? anim_tex : b->tex->gltexture;
	gltexture_t *const          light_tex = RT_CanonicalLightTex (b->tex, 0);
	gltexture_t *const          resolved_light = light_tex ? light_tex : surf_tex;
	const rt_chain_tex_flags_t  tex_flags =
		RT_ComputeChainTexFlags (b->tex, surf_tex, resolved_light, ctx->allow_tal, ctx->use_light_styles);

	RT_ClearBatch (ctx->cbx);
	rt_uploadsurf_state_t last_state = {0};

	for (int sidx = b->head; sidx >= 0; sidx = tls->next[sidx])
	{
		msurface_t *const s = tls->surfs[sidx];

		rt_uploadsurf_state_t cur_state = {
			.entuniqueid = ctx->entuniqueid,
			.ent = ctx->e,
			.model = ctx->model,
			.surf = s,
			.diffuse_tex = surf_tex,
			.light_tex = resolved_light,
			.lightmap_tex = RT_ResolveWaterLightmapTex (s),
			.transform = ctx->model_transform,
			.has_transform = true,
			.alpha_test = false,
			.alpha = GL_WaterAlphaForEntitySurface (ctx->e, s),
			.use_zbias = false,
			.is_warp = true,
			.is_water = s->flags & SURF_DRAWWATER,
			.is_acid = s->flags & SURF_DRAWSLIME,
			.is_teleport = (s->flags & SURF_DRAWTELE),
			.has_light_styles = tex_flags.has_light_styles && (s->styles[0] != 255),
			.emission_ray_only = tex_flags.emission_ray_only,
			.may_emit_light = tex_flags.may_emit_light,
			.has_precomputed_flags = true,
		};

		const qboolean legacy_split = cur_state.lightmap_tex != last_state.lightmap_tex ||
		                              fabsf (cur_state.alpha - last_state.alpha) < 0.001f;
		if (RT_ShouldSplitBatch (&cur_state, &last_state, legacy_split))
			RT_FlushBatch (ctx->cbx, &last_state, &ctx->brushpasses);

		RT_BatchSurface (ctx->cbx, &cur_state, &ctx->brushpasses);
		last_state = cur_state;
	}

	RT_FlushBatch (ctx->cbx, &last_state, &ctx->brushpasses);
}

static void RT_FlushLocalBrushBuckets (rt_local_brush_ctx_t *ctx)
{
	rt_local_brush_tls_t *const tls = ctx->tls;

	for (int pass = 0; pass < 2; pass++)
	{
		const qboolean want_warp = (pass != 0);

		for (int bidx = 0; bidx < tls->bucket_count; bidx++)
		{
			const rt_local_brush_bucket_t *b = &tls->buckets[bidx];
			if (b->is_warp != want_warp || b->head < 0)
				continue;

			if (want_warp)
				RT_FlushLocalWarpBucket (ctx, b);
			else
				RT_FlushLocalNormalBucket (ctx, b);
		}
	}

	tls->surf_count = 0;
	tls->bucket_count = 0;
	tls->gen++;
	if (tls->gen == 0u)
	{
		for (int i = 0; i < RT_LOCAL_BRUSH_HASH_SIZE; i++)
			tls->slot_gen[i] = 0u;
		tls->gen = 1u;
	}
}

static qboolean RT_LocalBrushIsSurfaceBackfaceCulled (
	const msurface_t *psurf, qboolean use_pvs, const vec3_t modelorg)
{
	if (!use_pvs)
		return false;

	const mplane_t *const pplane = psurf->plane;
	const float           dot = DotProduct (modelorg, pplane->normal) - pplane->dist;
	const qboolean        back = (psurf->flags & SURF_PLANEBACK) != 0;
	return (back && dot >= -BACKFACE_EPSILON) || (!back && dot <= BACKFACE_EPSILON);
}

static int RT_LocalBrushFindBucketSlot (
	const rt_local_brush_tls_t *tls, texture_t *t, qboolean is_warp, uint32_t *out_slot)
{
	uint32_t slot = (((uint32_t)((uintptr_t)t >> 5) * 2654435761u) ^ (uint32_t)is_warp) & RT_LOCAL_BRUSH_HASH_MASK;
	for (;;)
	{
		if (tls->slot_gen[slot] != tls->gen)
		{
			*out_slot = slot;
			return -1;
		}
		const int cand = tls->slot_bucket[slot];
		if (tls->buckets[cand].tex == t && tls->buckets[cand].is_warp == is_warp)
		{
			*out_slot = slot;
			return cand;
		}
		slot = (slot + 1u) & RT_LOCAL_BRUSH_HASH_MASK;
	}
}

static void RT_LocalBrushInsertSurface (
	rt_local_brush_ctx_t *ctx, msurface_t *psurf, texture_t *t, qboolean is_warp, double *prof_chain)
{
	rt_local_brush_tls_t *const tls = ctx->tls;
	uint32_t                    slot = 0u;
	int                         bidx = RT_LocalBrushFindBucketSlot (tls, t, is_warp, &slot);

	if (tls->surf_count >= RT_LOCAL_BRUSH_MAX_SURFS ||
	    (bidx < 0 && tls->bucket_count >= RT_LOCAL_BRUSH_MAX_BUCKETS))
	{
		RT_Prof_End (RT_PROF_BRUSH_CHAIN, *prof_chain);
		RT_FlushLocalBrushBuckets (ctx);
		*prof_chain = RT_Prof_Begin ();
		bidx = RT_LocalBrushFindBucketSlot (tls, t, is_warp, &slot);
	}

	if (bidx < 0)
	{
		bidx = tls->bucket_count++;
		tls->buckets[bidx].tex = t;
		tls->buckets[bidx].head = -1;
		tls->buckets[bidx].is_warp = is_warp;
		tls->slot_gen[slot] = tls->gen;
		tls->slot_bucket[slot] = bidx;
	}

	const int sidx = tls->surf_count++;
	tls->surfs[sidx] = psurf;
	tls->next[sidx] = tls->buckets[bidx].head;
	tls->buckets[bidx].head = sidx;
}

static qboolean RT_LocalBrushShouldSkipSurface (const msurface_t *psurf, qboolean is_warp)
{
	if (psurf->flags & SURF_DRAWSKY)
		return true;
	return !is_warp && (psurf->flags & (SURF_DRAWTILED | SURF_NOTEXTURE)) != 0;
}

static void RT_InitLocalBrushCtx (
	rt_local_brush_ctx_t *ctx, cb_context_t *cbx, rt_local_brush_tls_t *tls,
	qmodel_t *model, entity_t *e, int entuniqueid)
{
	*ctx = (rt_local_brush_ctx_t){
		.cbx = cbx,
		.tls = tls,
		.model = model,
		.e = e,
		.entuniqueid = entuniqueid,
		.model_transform = RT_GetBrushModelMatrix (e),
		.entalpha = (e != NULL) ? ENTALPHA_DECODE (e->alpha) : 1.0f,
		.ent_frame = (e != NULL) ? e->frame : 0,
		.use_zbias = (gl_zfix.value && model != cl.worldmodel),
		.allow_tal = RT_AllowTexturedAreaLights (),
		.use_light_styles = CVAR_TO_BOOL (rt_light_styles),
		.filter_active = rt_light_report_filter.string[0] != '\0',
	};
}

void RT_DrawBrushModelLocal (
	cb_context_t *cbx, qmodel_t *model, entity_t *e, int entuniqueid, qboolean use_pvs, const vec3_t modelorg)
{
	if (model == NULL || model->nummodelsurfaces <= 0)
		return;

	rt_local_brush_tls_t *const tls = &rt_local_brush_tls;
	if (tls->gen == 0u)
		tls->gen = 1u;
	tls->surf_count = 0;
	tls->bucket_count = 0;

	rt_local_brush_ctx_t ctx;
	RT_InitLocalBrushCtx (&ctx, cbx, tls, model, e, entuniqueid);

	uint32_t    brushpolys = 0;
	double      prof_chain = RT_Prof_Begin ();
	msurface_t *psurf = &model->surfaces[model->firstmodelsurface];

	for (int i = 0; i < model->nummodelsurfaces; i++, psurf++)
	{
		if (RT_LocalBrushIsSurfaceBackfaceCulled (psurf, use_pvs, modelorg))
			continue;

		brushpolys++;
		const qboolean is_warp = (psurf->flags & SURF_DRAWTURB) != 0;
		if (RT_LocalBrushShouldSkipSurface (psurf, is_warp))
			continue;

		texture_t *const t = (psurf->texinfo != NULL) ? psurf->texinfo->texture : NULL;
		if (t != NULL)
			RT_LocalBrushInsertSurface (&ctx, psurf, t, is_warp, &prof_chain);
	}

	RT_Prof_End (RT_PROF_BRUSH_CHAIN, prof_chain);

	if (tls->bucket_count > 0)
		RT_FlushLocalBrushBuckets (&ctx);

	if (brushpolys != 0)
		Atomic_AddUInt32 (&rs_brushpolys, brushpolys);

	RT_CommitBrushPassCounters (
		e, ctx.brushpasses, ctx.visitedSurfaces, ctx.coveredSurfaces, ctx.coveredEmissiveUs);
}

/*
=============
R_DrawWorld -- johnfitz -- rewritten
=============
*/
void R_DrawTextureChains (cb_context_t *cbx, qmodel_t *model, entity_t *ent, texchain_t chain, int entuniqueid)
{
	float entalpha;

	if (ent != NULL)
		entalpha = ENTALPHA_DECODE (ent->alpha);
	else
		entalpha = 1;

	R_DrawTextureChains_Multitexture (cbx, model, ent, chain, entalpha, 0, model->numtextures, entuniqueid);
}

/*
=============
R_DrawWorld -- ericw -- moved from R_DrawTextureChains, which is no longer specific to the world.
=============
*/
void R_DrawWorld (cb_context_t *cbx)
{
	RT_CollectWorldEmissiveLightsAndBuild ();

	if (!r_drawworld_cheatsafe)
		return;

	R_BeginDebugUtilsLabel (cbx, "World");
	R_DrawTextureChains_Multitexture (cbx, cl.worldmodel, NULL, chain_world, 1, 0, cl.worldmodel->numtextures, ENT_UNIQUEID_WORLD);
	RT_DrawTextureChains_WaterFiltered (cbx, cl.worldmodel, NULL, chain_world, ENT_UNIQUEID_WORLD, true, false);

	R_EndDebugUtilsLabel (cbx);
}

/*
=============
R_DrawWorld_Water -- ericw -- moved from R_DrawTextureChains_Water, which is no longer specific to the world.
=============
*/
void R_DrawWorld_Water (cb_context_t *cbx)
{
	if (!r_drawworld_cheatsafe)
		return;

	R_BeginDebugUtilsLabel (cbx, "Water");
	RT_DrawTextureChains_WaterFiltered (cbx, cl.worldmodel, NULL, chain_world, ENT_UNIQUEID_WORLD, false, true);
	R_EndDebugUtilsLabel (cbx);
}

void R_DrawWorld_Animated (cb_context_t *cbx)
{
	if (!r_drawworld_cheatsafe)
		return;

	R_BeginDebugUtilsLabel (cbx, "Animated");
	R_DrawTextureChains_Animated (cbx, cl.worldmodel);
	R_EndDebugUtilsLabel (cbx);
}

/*
=============
R_DrawWorld_ShowTris -- ericw -- moved from R_DrawTextureChains_ShowTris, which is no longer specific to the world.
=============
*/
void R_DrawWorld_ShowTris (cb_context_t *cbx)
{
	if (!r_drawworld_cheatsafe)
		return;

	R_DrawTextureChains_ShowTris (cbx, cl.worldmodel, chain_world);
}



/*
=============
RT_RegisterWorldModelLight

A light of the map itself: it stands where it stands every frame, so it is held to the reach of
rt_light_reach_static rather than to the cap the moving lights are registered with. The leaf it resolved
into is where its list starts, not how far the light is heard: the PVS of that leaf is as wide as
the doorways of the map make it, and a light given the whole of it fills the lists of areas it
only sees into, where the lights standing there are then the ones the pass has to drop.
=============
*/
static void RT_RegisterWorldModelLight (const QrTexturedAreaLightUploadInfo *lt, vec3_t center)
{
	RT_LightGridReachAdd (lt->uniqueID, RT_LightReachStatic ());

	if (CVAR_TO_FLOAT (rt_dtal_debug) == 1.0f)
	{
		RT_EmitEmissiveWirePolygon (lt);
	}
	else if (CVAR_TO_FLOAT (rt_dtal_debug) == 2.0f)
	{
		RT_DtalDebugAdd (center, lt->normal.data, lt->area, lt->projector > 0.5f);
	}
}

static void RT_RefreshStoredWorldProxyLights (void)
{
	for (int i = 0; i < rt_wldlights_proxy_world_count; i++)
	{
		const msurface_t *surf = rt_wldlights_proxy_surf[i];

		if (surf == NULL)
			continue;

		VectorCopy (rt_wldlights_proxy_color[i], rt_wldlights_proxy[i].color);

		if (CVAR_TO_BOOL (rt_light_styles))
		{
			const float style_scale = RT_WorldLightStyleScale (surf, rt_wldlights_proxy_style_accepted[i]);

			VectorScale (rt_wldlights_proxy[i].color, style_scale, rt_wldlights_proxy[i].color);
		}

		RT_KeepEmissiveLightColor (rt_wldlights_proxy[i].color);
	}
}

static int RT_CountNonProxyDtalGroups (void)
{
	int count = 0;
	for (int gi = 0; gi < rt_dtal_build->groupCount; gi++)
	{
		if (rt_dtal_group_proxy == NULL || rt_dtal_group_proxy[gi] < 0 ||
		    rt_dtal_group_proxy[gi] >= rt_wldlights_proxy_count)
			count++;
	}
	return count;
}

static void RT_UploadActiveDtalGroupBatch (void)
{
	const qboolean lodUploaded = (rt_dtal_lod_active && rt_dtal_lod_state != NULL) &&
	                             RT_DtalLod_BuildUpload () != 0;

	if (rt_dtal_groups_rebuild_pending)
		Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);

	const int active_groups = lodUploaded ? rt_dtal_lod_upload_parent_count : RT_CountNonProxyDtalGroups ();
	if (active_groups > 0 && RT_LightBudgetTake (active_groups))
	{
		const QrDtalGroupUploadBatch batch = {
			.groupCount = (uint32_t) (lodUploaded ? rt_dtal_lod_upload_parent_count : rt_dtal_build->groupCount),
			.pGroups = lodUploaded ? rt_dtal_lod_upload_parents : rt_dtal_parents,
			.memberCount = (uint32_t) (lodUploaded ? rt_dtal_lod_upload_member_count : rt_dtal_build->memberCount),
			.pMembers = lodUploaded ? rt_dtal_lod_upload_members : rt_dtal_members,
		};

		qboolean uploaded_ok = true;
		if (batch.groupCount > 0 && batch.memberCount > 0)
		{
			QrResult r = qrUploadDtalGroups (vulkan_globals.instance, &batch);
			QR_CHECK (r);
			uploaded_ok = (r == QR_SUCCESS);
		}

		if (uploaded_ok)
			RT_DtalGroups_Register (lodUploaded);
		else
			RT_LightBudgetRelease (active_groups);
	}

	RT_DtalGroupsDebugDraw ();
}

static qboolean RT_PrepareWorldEmissiveUploadEntry (
	int i, qboolean use_light_styles, uint32_t *anim_light_cnt, uint32_t *styled_light_cnt)
{
	QrTexturedAreaLightUploadInfo *li = &rt_wldlights_emissive_upload[i];
	const msurface_t              *surf = rt_wldlights_emissive_surf[i];
	gltexture_t                   *light_tex = rt_wldlights_emissive_tex[i];

	*li = rt_wldlights_emissive[i];

	/* Animated world textures (teleporters and the like) light the level from the frame
	   they currently show. Re-derive the emission from that frame every frame. The light's
	   identity and geometry come from the surface and stay fixed, so this never moves the
	   light in the array or in the cluster lists; only its colour and mean emission change.
	   A frame that cannot host a light dims the light instead of dropping it. */
	gltexture_t *cur_tex = RT_AnimatedLightTex (surf->texinfo->texture);
	if (cur_tex && cur_tex != light_tex)
	{
		(*anim_light_cnt)++;
		rt_emissive_params_t params;
		if (RT_EmissiveLightParamsForTex (cur_tex, &params))
		{
			/* The mask the shader samples belongs to the frame the surface shows, so the
			   material moves with it; the geometry stays where the surface is. */
			li->material = params.material;
			li->meanEmiss = params.meanEmiss;
			li->angleInner = params.angleInner;
			li->angleOuter = params.angleOuter;
			li->projector = params.projector ? 1.0f : 0.0f;
			RT_FillAreaLightShafts (li, &params);
			VectorCopy (params.color, li->color.data);
		}
		else
		{
			VectorCopy (vec3_origin, li->color.data);
		}
	}

	const qboolean has_style = light_tex && light_tex->rtlightstyles;
	if (has_style && use_light_styles)
	{
		(*styled_light_cnt)++;
		const float style_scale = RT_WorldLightStyleScale (surf, rt_wldlights_style_accepted[i]);

		/* A switched-off style dims the light's emission to zero instead of dropping it
		   from the light array: a missing id leaves a hole in every cluster list naming it.
		   The scale goes on the color, which is the radiance the shader reads of a light
		   with a mask and without one alike. meanEmiss is not it: for a masked light the
		   shader never reads meanEmiss, so a style written there would not dim the light. */
		VectorScale (li->color.data, style_scale, li->color.data);
	}

	RT_ScaleEmissiveLightColor (li->color.data);

	/* The light manager drops a light whose colour channels sum to less than its keep
	   threshold, so a light switched off by its style or by a dark animation frame is
	   clamped to a barely-there emission instead of being dropped. */
	RT_KeepEmissiveLightColor (li->color.data);

	return (surf->texinfo->texture->anim_total != 0) || (cur_tex && cur_tex != light_tex) || has_style;
}

static void RT_BakeOrUpdateWorldEmissiveLights (void)
{
	extern cvar_t  rt_globallight_mult;
	extern cvar_t  rt_brightness;
	const float    cur_emis_intensity = CVAR_TO_FLOAT (rt_emis_light_intensity);
	const float    cur_global_mult = CVAR_TO_FLOAT (rt_globallight_mult);
	const float    cur_brightness = CVAR_TO_FLOAT (rt_brightness);
	const qboolean use_light_styles = CVAR_TO_BOOL (rt_light_styles);
	vec3_t         cur_light_color;
	RT_GetLightColor (cur_light_color);

	const qboolean need_bake =
		!rt_wldlights_upload_baked ||
		rt_wldlights_baked_emis_intensity != cur_emis_intensity ||
		rt_wldlights_baked_global_mult != cur_global_mult ||
		rt_wldlights_baked_brightness != cur_brightness ||
		rt_wldlights_baked_light_styles != use_light_styles ||
		!VectorCompare (rt_wldlights_baked_light_color, cur_light_color);

	uint32_t anim_light_cnt = 0;
	uint32_t styled_light_cnt = 0;

	if (need_bake)
	{
		rt_wldlights_dynamic_count = 0;
		for (int i = 0; i < rt_wldlights_emissive_count; i++)
		{
			if (RT_PrepareWorldEmissiveUploadEntry (i, use_light_styles, &anim_light_cnt, &styled_light_cnt))
				rt_wldlights_dynamic_idx[rt_wldlights_dynamic_count++] = i;
		}
		rt_wldlights_baked_emis_intensity = cur_emis_intensity;
		rt_wldlights_baked_global_mult = cur_global_mult;
		rt_wldlights_baked_brightness = cur_brightness;
		rt_wldlights_baked_light_styles = use_light_styles;
		VectorCopy (cur_light_color, rt_wldlights_baked_light_color);
		rt_wldlights_upload_baked = true;
	}
	else
	{
		for (int k = 0; k < rt_wldlights_dynamic_count; k++)
			RT_PrepareWorldEmissiveUploadEntry (
				rt_wldlights_dynamic_idx[k], use_light_styles, &anim_light_cnt, &styled_light_cnt);
	}

	if (RT_Bench_Active () && rt_wldlights_emissive_count > 0)
	{
		RT_Bench_AddChurn (RT_CHURN_WLIGHTS_TOTAL, (uint32_t)rt_wldlights_emissive_count);
		if (anim_light_cnt)
			RT_Bench_AddChurn (RT_CHURN_WLIGHTS_ANIM, anim_light_cnt);
		if (styled_light_cnt)
			RT_Bench_AddChurn (RT_CHURN_WLIGHTS_STYLED, styled_light_cnt);
	}
}

void RT_UploadAllWorldModelLights (void)
{
	/* Alias-model lights are counted while the parallel entity draws run; this runs after them
	   in the view-model task, so the count of the frame just drawn is retired here and the next
	   frame starts from zero. */
	Atomic_StoreUInt32 (&rt_modellights_frame_count, 0);

	if (!RT_AllowTexturedAreaLights ())
		return;

	if (rt_wldlights_style_accepted_dirty ||
	    rt_wldlights_style_accepted_reach != CVAR_TO_FLOAT (rt_light_styles_reach))
	{
		RT_BuildWorldLightStyleAcceptance ();
		rt_wldlights_upload_baked = false;
	}

	if (rt_dtal_groups_active && rt_dtal_build != NULL)
	{
		RT_DtalGroups_UpdateFrame ();
		RT_DtalLod_Tick ();
	}

	RT_RefreshStoredWorldProxyLights ();

	/* The map's small emitters light as one synthesized dlight each; like the per-piece world
	   lights they are re-emitted every frame, so their identity stays put. */
	for (int i = 0; i < rt_wldlights_proxy_count; i++)
		RT_LIGHT_Emit (&rt_wldlights_proxy[i]);

	if (rt_dtal_groups_active && rt_dtal_build != NULL)
	{
		RT_UploadActiveDtalGroupBatch ();
		return;
	}

	RT_BakeOrUpdateWorldEmissiveLights ();

	if (CVAR_TO_BOOL (rt_wmodel_lights_batch))
	{
		int       emissiveCount = rt_wldlights_emissive_count;
		const int emissiveBudget = RT_LightBudgetAvailable ();

		if (emissiveCount > emissiveBudget)
		{
			emissiveCount = emissiveBudget;
		}

		if (emissiveCount > 0 && !RT_LightBudgetTake (emissiveCount))
		{
			emissiveCount = 0;
		}

		/* The per-light cost is the call, not the light: hand the whole map over in one. */
		if (emissiveCount > 0)
		{
			QrResult r = qrUploadTexturedAreaLights (vulkan_globals.instance, rt_wldlights_emissive_upload,
			                                         (uint32_t) emissiveCount);
			QR_CHECK (r);
		}

		for (int i = 0; i < emissiveCount; i++)
		{
			RT_RegisterWorldModelLight (&rt_wldlights_emissive_upload[i], rt_wldlights_emissive_center[i]);
		}
	}
	else
	{
		for (int i = 0; i < rt_wldlights_emissive_count; i++)
		{
			const QrTexturedAreaLightUploadInfo *lt = &rt_wldlights_emissive_upload[i];

			if (!RT_LightBudgetTake (1))
			{
				break;
			}

			QrResult r = qrUploadTexturedAreaLight (vulkan_globals.instance, lt);
			QR_CHECK (r);

			RT_RegisterWorldModelLight (lt, rt_wldlights_emissive_center[i]);
		}
	}
}



typedef struct rt_teleport_s
{
	vec3_t   a;
	vec3_t   b;
	float    b_angle;
	qboolean potentially_mirror;
} rt_teleport_t;

rt_teleport_t *rt_teleports = NULL;
int            rt_teleports_count = 0;


struct rt_triggerteleport_t
{
	char target[128];
	char model[128];
};
struct rt_infoteleportdestination_t
{
	char   targetname[128];
	float  angle;
	vec3_t origin;
};
struct rt_parsetriggers_result_t
{
	struct rt_triggerteleport_t         *trigs;
	int                                  trigs_count;
	struct rt_infoteleportdestination_t *dsts;
	int                                  dsts_count;
};

static struct rt_parsetriggers_result_t ParseTeleportTriggers (void)
{
	struct rt_parsetriggers_result_t result = {0};

	if (!cl.worldmodel)
	{
		return result;
	}

	const char *data = cl.worldmodel->entities;
	if (!data)
	{
		return result;
	}


	char key[128], value[4096];


    #define STRUCT_STATE_STRUCT_STARTED			1
    #define STRUCT_STATE_CLASSNAME_TRIGGER		2
    #define STRUCT_STATE_CLASSNAME_DESTINATION	4
    #define STRUCT_STATE_TARGET					8
    #define STRUCT_STATE_TARGETNAME				16
    #define STRUCT_STATE_MODEL					32
    #define STRUCT_STATE_ANGLE					64
    #define STRUCT_STATE_ORIGIN					128
	int structstate = 0;

	struct
	{
		struct rt_triggerteleport_t tr;
		struct rt_infoteleportdestination_t dst;
	} structvalues = {0};
	

	while (1)
	{
		data = COM_Parse (data);
		if (!data)
			return result; // error

	    if (com_token[0] == '{')
	    {
			memset (&structvalues, 0, sizeof (structvalues));
			structstate = STRUCT_STATE_STRUCT_STARTED;
            continue;
	    }
	    else if (com_token[0] == '}')
		{
			if (structstate & STRUCT_STATE_STRUCT_STARTED)
			{
				if (structstate & STRUCT_STATE_CLASSNAME_TRIGGER)
				{
					result.trigs = Mem_Realloc (result.trigs, sizeof (*result.trigs) * (result.trigs_count + 1));
					result.trigs[result.trigs_count] = structvalues.tr;
					result.trigs_count++;
				}
				else if (structstate & STRUCT_STATE_CLASSNAME_DESTINATION)
				{
					result.dsts = Mem_Realloc (result.dsts, sizeof (*result.dsts) * (result.dsts_count + 1));
					result.dsts[result.dsts_count] = structvalues.dst;
					result.dsts_count++;
				}
			}

			structstate = 0; // end of struct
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
			return result; // error
		q_strlcpy (value, com_token, sizeof (value));

		
		if (strcmp (key, "classname") == 0)
		{
			if (strcmp (value, "trigger_teleport") == 0)
			{
				structstate |= STRUCT_STATE_CLASSNAME_TRIGGER;
			}
			else if (strcmp (value, "info_teleport_destination") == 0)
			{
				structstate |= STRUCT_STATE_CLASSNAME_DESTINATION;
			}
		}
		else if (strcmp (key, "origin") == 0)
		{
			vec3_t tmpvec;
			int    components = sscanf (value, "%f %f %f", &tmpvec[0], &tmpvec[1], &tmpvec[2]);

			if (components == 3)
			{
				structvalues.dst.origin[0] = tmpvec[0];
				structvalues.dst.origin[1] = tmpvec[1];
				structvalues.dst.origin[2] = tmpvec[2];
				structstate |= STRUCT_STATE_ORIGIN;
			}
		}
		else if (strcmp (key, "angle") == 0)
		{
			float tmp;
			int   components = sscanf (value, "%f", &tmp);

			if (components ==1)
			{
				structvalues.dst.angle = tmp;
				structstate |= STRUCT_STATE_ANGLE;
			}
		}
		else if (strcmp (key, "model") == 0)
		{
			q_strlcpy (structvalues.tr.model, value, sizeof (structvalues.tr.model));
			structstate |= STRUCT_STATE_MODEL;
		}
		else if (strcmp (key, "target") == 0)
		{
			q_strlcpy (structvalues.tr.target, value, sizeof (structvalues.tr.target));
			structstate |= STRUCT_STATE_TARGET;
		}
		else if (strcmp (key, "targetname") == 0)
		{
			q_strlcpy (structvalues.dst.targetname, value, sizeof (structvalues.dst.targetname));
			structstate |= STRUCT_STATE_TARGETNAME;
		}
	}
}

#define QR_MAX_PORTALS 62

void RT_ParseTeleports (void)
{
	rt_teleports_count = 0;
	
	struct rt_parsetriggers_result_t r = ParseTeleportTriggers ();
	if (r.trigs_count == 0 || r.dsts_count == 0)
	{
		return;
	}

	for (int i = 0; i < r.trigs_count; i++)
	{
		for (int o = 0; o < r.dsts_count; o++)
		{
			const struct rt_triggerteleport_t         *in = &r.trigs[i];
			const struct rt_infoteleportdestination_t *out = &r.dsts[o];

			// if found a match between trigger and destination
			if (strncmp (in->target, out->targetname, sizeof (in->target)) == 0)
			{
				qmodel_t *mod = Mod_ForName (in->model, false);

				if (mod)
				{
					rt_teleport_t *entry;
					{
						rt_teleports = Mem_Realloc (rt_teleports, sizeof (*rt_teleports) * (rt_teleports_count + 1));
						entry = &rt_teleports[rt_teleports_count];
						memset (entry, 0, sizeof (*entry));
						rt_teleports_count++;
					}


					// trigger position
					VectorAdd (mod->mins, mod->maxs, entry->a);
					VectorScale (entry->a, 0.5f, entry->a);


					// destination position
					VectorCopy (out->origin, entry->b);
					entry->b_angle = out->angle;


					entry->potentially_mirror = false;
				}

				break;
			}
		}
	}

	if (rt_teleports_count > QR_MAX_PORTALS)
	{
		rt_teleports_count = QR_MAX_PORTALS;
		Con_Warning ("Too many teleports to render, limit is 62");
	}

	Mem_Free (r.trigs);
	Mem_Free (r.dsts);
}


static QrFloat3D ApplyTransform (const QrTransform *transform, const vec3_t v)
{
	QrFloat3D r = {0};
	for (int i = 0; i < 3; i++)
	{
		r.data[i] = 
			transform->matrix[i][0] * v[0] + 
			transform->matrix[i][1] * v[1] + 
			transform->matrix[i][2] * v[2] + 
			transform->matrix[i][3];
	}
	return r;
}


static float DistanceSqr (const vec3_t a, const vec3_t b)
{
	vec3_t delta;
	VectorSubtract (a, b, delta);

	return DotProduct (delta, delta);
}


static qboolean RT_FindNearestTeleport (const QrGeometryUploadInfo *info, uint8_t *result, qboolean *potentially_mirror)
{
	vec3_t emin = {FLT_MAX, FLT_MAX, FLT_MAX};
	vec3_t emax = {-FLT_MAX, -FLT_MAX, -FLT_MAX};

	for (uint32_t i = 0; i < info->vertexCount; i++)
	{
		QrFloat3D v = ApplyTransform (&info->transform, info->pVertices[i].position);

		for (int k = 0; k < 3; k++)
		{
			emin[k] = q_min (v.data[k], emin[k]);
			emax[k] = q_max (v.data[k], emax[k]);
		}
	}

	vec3_t center;
	VectorAdd (emin, emax, center);
	VectorScale (center, 0.5f, center);

	int nearest = -1;
	float nearest_dist = FLT_MAX;

	for (int i = 0; i < rt_teleports_count; i++)
	{
		float d = DistanceSqr (rt_teleports[i].a, center);

		if (d < nearest_dist)
		{
			nearest = i;
			nearest_dist = d;
		}
	}

	if (nearest < 0)
	{
		return false;
	}

	assert (nearest <= QR_MAX_PORTALS);

	*result = (uint8_t)nearest;
	*potentially_mirror = rt_teleports[nearest].potentially_mirror;
	return true;
}


void RT_UploadAllTeleports ()
{
	assert (rt_teleports_count >= 0 && rt_teleports_count <= QR_MAX_PORTALS);

	if (!CVAR_TO_BOOL (rt_teleport_portals))
	{
		return;
	}

	const vec3_t outoffset = {0, 0, 64};

	for (int i = 0; i < rt_teleports_count; i++)
	{
		const rt_teleport_t *tele = &rt_teleports[i];

		vec3_t forward, right, up;
		{
			vec3_t out_angles = {0, tele->b_angle, 0};
			AngleVectors (out_angles, forward, right, up);
		}

		QrPortalUploadInfo info = 
		{
			.portalIndex = (uint8_t)i,
			.inPosition = RT_VEC3 (tele->a),
			.outPosition = RT_VEC3 (tele->b),
			.outDirection = RT_VEC3 (forward),
			.outUp = RT_VEC3 (up),
		};

		VectorAdd (info.outPosition.data, outoffset, info.outPosition.data);

		QrResult r = qrUploadPortal (vulkan_globals.instance, &info);
		QR_CHECK (r);
	}
}


/*
=================
RT_EmissiveLightTex

The texture that makes a surface emissive, or NULL. Mirrors the gate inside
RT_CollectWorldEmissiveLights. The out parameters are optional.
=================
*/
static gltexture_t *RT_EmissiveLightTex (msurface_t *surf, QrMaterial *material, float *meanEmiss, vec3_t color)
{
	if (!surf || !surf->texinfo || (surf->flags & (SURF_DRAWSKY | SURF_NOTEXTURE)))
		return NULL;

	texture_t *t = surf->texinfo->texture;

	if (!t || !t->gltexture)
		return NULL;

	gltexture_t *light_tex = RT_CanonicalLightTex (t, 0);

	rt_emissive_params_t p;

	if (!light_tex || !RT_EmissiveLightParamsForTex (light_tex, &p))
		return NULL;

	if (material)
		*material = p.material;
	if (meanEmiss)
		*meanEmiss = p.meanEmiss;
	if (color)
		VectorCopy (p.color, color);

	return light_tex;
}

static qboolean RT_SurfaceOwnedBySubmodel (const qmodel_t *model, int surfindex)
{
	return RT_FaceOwnedBySubmodel (model, surfindex);
}

/*
=================
RT_WorldCensus

Reports the BSP tables the renderer has to own once the light polygons (and later the
cluster light lists) move into it, so the payload of qrUploadWorldLights can be sized
before any of it is written. Read only: nothing is uploaded and nothing is built.
Enable with rt_worldcensus 1 and reload the map.
=================
*/
void RT_WorldCensus (void)
{
	qmodel_t *model = cl.worldmodel;

	if (!CVAR_TO_BOOL (rt_worldcensus) || !model)
		return;

	// Mod_DecompressVis uses the same row size, so this is the number S4 has to match.
	const int pvs_rowbytes = (model->numleafs + 31) / 8;

	int leaves_pvs = 0, leaves_no_pvs = 0, pvs_last_byte = 0;

	for (int i = 0; i < model->numleafs; i++)
	{
		const byte *row = model->leafs[i].compressed_vis;
		if (!row)
		{
			leaves_no_pvs++;
			continue;
		}

		leaves_pvs++;

		const int end = (int)(row - model->visdata) + pvs_rowbytes;

		if (end > pvs_last_byte)
			pvs_last_byte = end;
	}

	int all_verts = 0, all_light_faces = 0, masked_light_faces = 0;
	int inline_models = 0, inline_faces = 0, inline_verts = 0, inline_light_faces = 0;
	int world_only_faces = 0, world_only_light_faces = 0;

	for (int i = 0; i < model->numsurfaces; i++)
	{
		msurface_t  *surf      = &model->surfaces[i];
		gltexture_t *light_tex = RT_EmissiveLightTex (surf, NULL, NULL, NULL);

		all_verts += surf->numedges;

		if (light_tex)
		{
			all_light_faces++;

			// has_mask of RT_EmissiveLightParamsForTex: the texture carries a mask, bright or not.
			if (light_tex->rtemissivetex)
				masked_light_faces++;
		}

		const qboolean owned_by_submodel = RT_SurfaceOwnedBySubmodel (model, i);

		if (owned_by_submodel)
		{
			inline_faces++;
			inline_verts += surf->numedges;

			if (light_tex)
				inline_light_faces++;
		}
		else
		{
			world_only_faces++;

			if (light_tex)
				world_only_light_faces++;
		}
	}

	for (int i = 1; i < MAX_MODELS; i++)
	{
		const qmodel_t *m = cl.model_precache[i];

		if (m && m->name[0] == '*' && m->type == mod_brush)
			inline_models++;
	}

	Con_Printf ("world census: %s\n", model->name);
	Con_Printf ("  bsp: %i leafs (clusters), %i submodels, %i surfaces, %i edges, %i vertexes\n",
		model->numleafs, model->numsubmodels, model->numsurfaces, model->numedges, model->numvertexes);
	Con_Printf ("  faces: %i stand in the world, %i belong to %i inline models; %i QrVertex for all of them\n",
		world_only_faces, inline_faces, inline_models, all_verts);
	Con_Printf ("  emissive faces: %i world + %i inline = %i total, %i of them carry a mask (%i inline vertexes)\n",
		world_only_light_faces, inline_light_faces, all_light_faces, masked_light_faces, inline_verts);
	Con_Printf ("  pvs: %i bytes per row (%i leafs), %i leafs have a row, %i have none; visdata spans %i bytes (%.1f MB)\n",
		pvs_rowbytes, model->numleafs, leaves_pvs, leaves_no_pvs, pvs_last_byte, (float)pvs_last_byte / 1048576.0f);
	Con_Printf ("  light budget: %i static polygons against a cap of %i in the engine, %i free\n",
		all_light_faces, MAX_WORLDLIGHTS_COUNT, MAX_WORLDLIGHTS_COUNT - all_light_faces);
}

/*
=================
World clusters

The renderer builds its cluster light lists, and the statistics of those lists, on tables of a
fixed size: a cluster index past that size lands outside the offsets, outside the lists and
outside the statistics buffer, and the atomic write of the statistics is what turns a light of a
moving entity into a shifting picture all over the map. BSP leaf indices do reach that size - the
AD maps ship up to 134394 leafs against a table of 8192 - so the leaf indices are folded into a
cluster space that fits here, once per map load, and every surface, brush model and light is
translated into it.

Two tables can be built, and the leaf count alone decides which one:

  identity  every leaf is a cluster. The surface, brush model and light indices are the leaf
            indices they always were, the map's own visdata is the PVS the renderer reads, and
            nothing about the picture changes.
  grid      the leafs are folded into uniform cells of the map box, at most 8191 of them. A cell
            carries the union of the PVS rows of the leafs inside it, so a light in a cell reaches
            everything any of those leafs reached. The union is wider than the row of a single
            leaf, which is why the grid only takes over when the identity table cannot be built.

A PVS row names its cluster with bit + 1, and the renderer's own walk reads it that way; so a
row stands for the clusters 1..n and not for 0..n-1. The cell index is the bit
index, which keeps the projection a copy of the bits when the clusters happen to be leafs.
=================
*/
#define RT_WORLD_CLUSTER_MAX 8192
// A row names its cluster with bit + 1, so the last index of the table stays unused.
#define RT_WORLD_CLUSTER_CELLS (RT_WORLD_CLUSTER_MAX - 1)

typedef struct
{
	int      num_leafs;
	int32_t *leaf_cluster; // leaf index -> cluster index
	// The map the tables were built from: a new map needs new tables, and the callers of the
	// mapping run before the upload that would otherwise build them.
	qmodel_t *model;

	uint32_t generation;

	int        num_clusters;
	QrFloat3D *cluster_mins;
	QrFloat3D *cluster_maxs;
	uint8_t   *cluster_flags;

	// Bit c of byte c/8 is 1 when a sun ray from cluster c can still reach the sky.
	uint8_t *sky_vis;
	int      sky_tracing;
	int      sky_holding;

	float grid_mins[3];
	float grid_cell_size[3];
	float grid_inv_cell[3];
	int   grid_dims[3];
} rt_worldclusters_t;

static rt_worldclusters_t rt_worldclusters;
static uint32_t           rt_worldclusters_generation;

typedef struct
{
	uint16_t *cells;
	float     mins[3];
	float     cell;
	int       dims[3];
	int       texels;
	int       empty;
	uint32_t  generation;
} rt_cluster_volume_t;

static rt_cluster_volume_t rt_cluster_volume;

atomic_uint32_t rt_volume_verify_samples;
atomic_uint32_t rt_volume_verify_mismatch;
atomic_uint32_t rt_volume_verify_lost;
atomic_uint32_t rt_volume_verify_extra;

static void RT_AllocClusterTables (int num_clusters)
{
	rt_worldclusters.num_clusters  = num_clusters;
	rt_worldclusters.cluster_mins  = (QrFloat3D *)Mem_Alloc (sizeof (QrFloat3D) * num_clusters);
	rt_worldclusters.cluster_maxs  = (QrFloat3D *)Mem_Alloc (sizeof (QrFloat3D) * num_clusters);
	rt_worldclusters.cluster_flags = (uint8_t *)Mem_Alloc (sizeof (uint8_t) * num_clusters);
}

void RT_FreeWorldClusters (void)
{
	Mem_Free (rt_worldclusters.leaf_cluster);
	Mem_Free (rt_worldclusters.cluster_mins);
	Mem_Free (rt_worldclusters.cluster_maxs);
	Mem_Free (rt_worldclusters.cluster_flags);
	Mem_Free (rt_worldclusters.sky_vis);

	memset (&rt_worldclusters, 0, sizeof (rt_worldclusters));
}

/*
=================
RT_MapWorldCluster

The one place a leaf index becomes a cluster index, for surfaces, brush models and particles alike.
Both tables are built from the same leaf table, and a request that arrives before one exists
builds it, so no caller has to care about the map load order.
=================
*/
int RT_MapWorldCluster (int leaf_index)
{
	if (rt_worldclusters.model != cl.worldmodel || !rt_worldclusters.leaf_cluster)
		RT_BuildWorldClusters ();

	if (leaf_index <= 0 || leaf_index > rt_worldclusters.num_leafs)
		return 0;

	return rt_worldclusters.leaf_cluster[leaf_index];
}

static int RT_GridCellOfPoint (const float *p)
{
	int cell = 0;

	for (int a = 0; a < 3; a++)
	{
		float f = (p[a] - rt_worldclusters.grid_mins[a]) * rt_worldclusters.grid_inv_cell[a];

		if (!(f > 0.0f))
			f = 0.0f;
		else if (f >= (float)rt_worldclusters.grid_dims[a])
			f = (float)rt_worldclusters.grid_dims[a] - 1.0f;

		cell = cell * rt_worldclusters.grid_dims[a] + (int)f;
	}

	return cell;
}

static void RT_GridCellBounds (int cell, float *mins, float *maxs)
{
	const int dim_y = rt_worldclusters.grid_dims[1];
	const int dim_z = rt_worldclusters.grid_dims[2];
	const int idx[3] = { cell / (dim_y * dim_z), (cell / dim_z) % dim_y, cell % dim_z };

	for (int a = 0; a < 3; a++)
	{
		mins[a] = rt_worldclusters.grid_mins[a] + (float)idx[a] * rt_worldclusters.grid_cell_size[a];
		maxs[a] = mins[a] + rt_worldclusters.grid_cell_size[a];
	}
}

static qboolean RT_IsLiquidContents (int contents)
{
	return contents == CONTENTS_WATER || contents == CONTENTS_SLIME || contents == CONTENTS_LAVA;
}

static void RT_BuildWorldClustersIdentity (qmodel_t *model)
{
	const int num_leafs = model->numleafs;
	// Cluster i is leaf i, and cluster 0 is reserved for the solid leaf and geometry that has no
	// leaf of its own, so the table holds one cluster per leaf.
	const int num_clusters = num_leafs + 1;
	const qboolean have_edge_leaf = (model->numleafs_lump > num_leafs);

	rt_worldclusters.num_leafs = num_leafs;
	rt_worldclusters.leaf_cluster = (int32_t *)Mem_Alloc (sizeof (int32_t) * num_clusters);
	rt_worldclusters.model = model;

	RT_AllocClusterTables (num_clusters);

	/* Cluster 0 is reserved for the solid leaf and geometry with no leaf. */
	rt_worldclusters.leaf_cluster[0] = 0;
	VectorCopy (model->mins, rt_worldclusters.cluster_mins[0].data);
	VectorCopy (model->maxs, rt_worldclusters.cluster_maxs[0].data);
	rt_worldclusters.cluster_flags[0] = QR_WORLD_CLUSTER_SOLID_BIT;

	if (!have_edge_leaf)
	{
		rt_worldclusters.leaf_cluster[num_leafs] = 0;
		VectorCopy (model->mins, rt_worldclusters.cluster_mins[num_leafs].data);
		VectorCopy (model->maxs, rt_worldclusters.cluster_maxs[num_leafs].data);
		rt_worldclusters.cluster_flags[num_leafs] = QR_WORLD_CLUSTER_SOLID_BIT;
	}

	for (int i = 1; i <= num_leafs; i++)
	{
		if (i == num_leafs && !have_edge_leaf)
			continue;

		const mleaf_t *leaf = &model->leafs[i];

		rt_worldclusters.leaf_cluster[i] = i;
		VectorCopy (leaf->minmaxs, rt_worldclusters.cluster_mins[i].data);
		VectorCopy (leaf->minmaxs + 3, rt_worldclusters.cluster_maxs[i].data);
		rt_worldclusters.cluster_flags[i] =
			((leaf->contents == CONTENTS_SOLID) ? QR_WORLD_CLUSTER_SOLID_BIT : 0) |
			(RT_IsLiquidContents (leaf->contents) ? QR_WORLD_CLUSTER_LIQUID_BIT : 0);
	}
}

// The number of cells an axis would be cut into at this scale, the product of the three being
// the cell count of the whole grid.
static int RT_GridCellsAt (const float *ext, float scale, int *dims)
{
	int cells = 1;

	for (int a = 0; a < 3; a++)
	{
		int n = (int)floor (ext[a] * scale);

		if (n < 1)
			n = 1;
		else if (n > RT_WORLD_CLUSTER_CELLS)
			n = RT_WORLD_CLUSTER_CELLS;

		dims[a] = n;
		cells *= n;
	}

	return cells;
}

static void RT_BuildWorldClustersGrid (qmodel_t *model, const float *map_mins, const float *map_maxs, const int *dims)
{
	const int num_leafs = model->numleafs;
	const int num_cells = dims[0] * dims[1] * dims[2];
	// Cluster 0 stays reserved for solid/outside and the grid cells start at 1.
	const int num_clusters = num_cells + 1;
	const int last_leaf = (model->numleafs_lump > num_leafs) ? num_leafs : (num_leafs - 1);

	int *cell_counts = (int *)Mem_Alloc (sizeof (int) * num_cells);

	rt_worldclusters.num_leafs = num_leafs;
	rt_worldclusters.leaf_cluster = (int32_t *)Mem_Alloc (sizeof (int32_t) * (num_leafs + 1));
	rt_worldclusters.leaf_cluster[0] = 0;
	rt_worldclusters.model = model;

	for (int a = 0; a < 3; a++)
	{
		const float ext = map_maxs[a] - map_mins[a];

		rt_worldclusters.grid_mins[a] = map_mins[a];
		rt_worldclusters.grid_dims[a] = dims[a];
		rt_worldclusters.grid_cell_size[a] = ext / (float)dims[a];
		rt_worldclusters.grid_inv_cell[a] = (ext > 0.0f) ? (float)dims[a] / ext : 0.0f;
	}

	RT_AllocClusterTables (num_clusters);

	/* An empty cell keeps solid flag so volume generation skips it. */
	for (int c = 0; c < num_clusters; c++)
	{
		for (int a = 0; a < 3; a++)
		{
			rt_worldclusters.cluster_mins[c].data[a] = map_maxs[a];
			rt_worldclusters.cluster_maxs[c].data[a] = map_mins[a];
		}

		rt_worldclusters.cluster_flags[c] = QR_WORLD_CLUSTER_SOLID_BIT;
	}

	for (int i = 1; i <= last_leaf; i++)
	{
		const mleaf_t *leaf = &model->leafs[i];
		float          center[3];
		int            cell;

		// A leaf sits in the cell its centre falls into, so the members of a cell are neighbours.
		for (int a = 0; a < 3; a++)
			center[a] = 0.5f * (leaf->minmaxs[a] + leaf->minmaxs[a + 3]);

		cell = RT_GridCellOfPoint (center);
		rt_worldclusters.leaf_cluster[i] = cell + 1;

		if (leaf->contents == CONTENTS_SOLID)
			continue;

		if (RT_IsLiquidContents (leaf->contents))
			rt_worldclusters.cluster_flags[cell + 1] |= QR_WORLD_CLUSTER_LIQUID_BIT;

		cell_counts[cell]++;

		for (int a = 0; a < 3; a++)
		{
			if (leaf->minmaxs[a] < rt_worldclusters.cluster_mins[cell + 1].data[a])
				rt_worldclusters.cluster_mins[cell + 1].data[a] = leaf->minmaxs[a];

			if (leaf->minmaxs[a + 3] > rt_worldclusters.cluster_maxs[cell + 1].data[a])
				rt_worldclusters.cluster_maxs[cell + 1].data[a] = leaf->minmaxs[a + 3];
		}
	}

	// A cell no leaf lives in is solid and keeps its grid box for local light volume generation.
	for (int cell = 0; cell < num_cells; cell++)
	{
		if (cell_counts[cell] > 0)
		{
			rt_worldclusters.cluster_flags[cell + 1] = 0;
			continue;
		}

		RT_GridCellBounds (cell, rt_worldclusters.cluster_mins[cell + 1].data,
			rt_worldclusters.cluster_maxs[cell + 1].data);
	}

	// Cluster 0 bounds cover the whole map, marked solid.
	for (int a = 0; a < 3; a++)
	{
		rt_worldclusters.cluster_mins[0].data[a] = map_mins[a];
		rt_worldclusters.cluster_maxs[0].data[a] = map_maxs[a];
	}

	Mem_Free (cell_counts);
}

void RT_BuildWorldClusters (void)
{
	qmodel_t *model = cl.worldmodel;
	vec3_t    map_mins, map_maxs, ext;
	qboolean  have_bounds = false;
	float     scale = 1.0f;
	int       num_cells, dims[3];

	RT_FreeWorldClusters ();

	rt_worldclusters.generation = ++rt_worldclusters_generation;

	if (!model || !model->leafs || model->numleafs < 2)
		return;

	/* The identity table needs one cluster per leaf plus the reserved cluster 0, so it fits the
	   renderer's table when the leaves do. */
	if (model->numleafs < RT_WORLD_CLUSTER_MAX || !CVAR_TO_BOOL (rt_worldclusters_grid))
	{
		if (model->numleafs >= RT_WORLD_CLUSTER_MAX)
		{
			/* Leaf indices go to the renderer as they are, and the renderer's tables hold
			   RT_WORLD_CLUSTER_MAX of them, so what lies past that is not addressed at all. */
			Con_DWarning ("RT: %i leafs over the renderer's %i clusters, rt_worldclusters_grid is off\n",
				model->numleafs, RT_WORLD_CLUSTER_MAX);
		}

		RT_BuildWorldClustersIdentity (model);
		return;
	}

	/* The grid has to hold the leafs a light or a view can stand in, and the solid leafs reach
	   all around the map, so the open ones are what its box is measured from. Leaf 0 is the solid
	   leaf and is skipped. */
	const int last_leaf = (model->numleafs_lump > model->numleafs) ? model->numleafs : (model->numleafs - 1);

	for (int i = 1; i <= last_leaf; i++)
	{
		const mleaf_t *leaf = &model->leafs[i];

		if (leaf->contents == CONTENTS_SOLID)
			continue;

		for (int a = 0; a < 3; a++)
		{
			if (!have_bounds || leaf->minmaxs[a] < map_mins[a])
				map_mins[a] = leaf->minmaxs[a];
			if (!have_bounds || leaf->minmaxs[a + 3] > map_maxs[a])
				map_maxs[a] = leaf->minmaxs[a + 3];
		}

		have_bounds = true;
	}

	if (!have_bounds)
	{
		for (int a = 0; a < 3; a++)
		{
			map_mins[a] = model->mins[a];
			map_maxs[a] = model->maxs[a];
		}
	}

	for (int a = 0; a < 3; a++)
		ext[a] = map_maxs[a] - map_mins[a];

	/* The finest grid whose cells fit the table, the same count per axis: cells the same size in
	   every direction is what the reach test of the top-up pass assumes. */
	const double volume = (double)ext[0] * (double)ext[1] * (double)ext[2];

	if (volume > 1.0)
		scale = (float)pow ((double)RT_WORLD_CLUSTER_CELLS / volume, 1.0 / 3.0);

	if (!(scale > 0.0f) || scale > 1.0e4f)
		scale = 1.0f;

	num_cells = RT_GridCellsAt (ext, scale, dims);

	while (num_cells > RT_WORLD_CLUSTER_CELLS)
	{
		scale *= 0.9f;
		num_cells = RT_GridCellsAt (ext, scale, dims);
	}

	RT_BuildWorldClustersGrid (model, map_mins, map_maxs, dims);

	Con_Printf ("RT: %i leafs folded into %i clusters over a %ix%ix%i grid\n",
		model->numleafs, num_cells + 1, dims[0], dims[1], dims[2]);
}

#define RT_CLUSTER_VOLUME_CELL 64.0f
#define RT_CLUSTER_VOLUME_MAX_TEXELS (4 * 1024 * 1024)

static void RT_BuildClusterVolume (void)
{
	qmodel_t *model = cl.worldmodel;
	vec3_t    mins, maxs, ext;
	qboolean  have_bounds = false;
	double    start_time;
	int       dims[3], texels, painted = 0, painted_zero = 0;

	Mem_Free (rt_cluster_volume.cells);
	memset (&rt_cluster_volume, 0, sizeof (rt_cluster_volume));

	if (!CVAR_TO_BOOL (rt_particle_volume) || !model || !model->leafs || model->numleafs < 2 ||
	    !rt_worldclusters.leaf_cluster)
		return;

	const int last_leaf = (model->numleafs_lump > model->numleafs) ? model->numleafs : (model->numleafs - 1);

	for (int i = 1; i <= last_leaf; i++)
	{
		const mleaf_t *leaf = &model->leafs[i];

		if (leaf->contents == CONTENTS_SOLID)
			continue;

		for (int a = 0; a < 3; a++)
		{
			if (!have_bounds || leaf->minmaxs[a] < mins[a])
				mins[a] = leaf->minmaxs[a];
			if (!have_bounds || leaf->minmaxs[a + 3] > maxs[a])
				maxs[a] = leaf->minmaxs[a + 3];
		}

		have_bounds = true;
	}

	if (!have_bounds)
	{
		for (int a = 0; a < 3; a++)
		{
			mins[a] = model->mins[a];
			maxs[a] = model->maxs[a];
		}
	}

	texels = 1;
	for (int a = 0; a < 3; a++)
	{
		ext[a] = maxs[a] - mins[a];
		dims[a] = (int)ceil (ext[a] / RT_CLUSTER_VOLUME_CELL);
		if (dims[a] < 1)
			dims[a] = 1;
		texels *= dims[a];
	}

	if (texels > RT_CLUSTER_VOLUME_MAX_TEXELS)
	{
		Con_DWarning ("RT: cluster volume needs %i texels, over the %i cap; the CPU resolve stays\n",
			texels, RT_CLUSTER_VOLUME_MAX_TEXELS);
		return;
	}

	rt_cluster_volume.cells = (uint16_t *)Mem_Alloc (sizeof (uint16_t) * texels);
	rt_cluster_volume.cell = RT_CLUSTER_VOLUME_CELL;
	rt_cluster_volume.generation = rt_worldclusters.generation;
	for (int a = 0; a < 3; a++)
	{
		rt_cluster_volume.mins[a] = mins[a];
		rt_cluster_volume.dims[a] = dims[a];
	}

	start_time = Sys_DoubleTime ();

	for (int z = 0; z < dims[2]; z++)
	{
		for (int y = 0; y < dims[1]; y++)
		{
			for (int x = 0; x < dims[0]; x++)
			{
				vec3_t center;
				int    cluster;

				center[0] = mins[0] + ((float)x + 0.5f) * RT_CLUSTER_VOLUME_CELL;
				center[1] = mins[1] + ((float)y + 0.5f) * RT_CLUSTER_VOLUME_CELL;
				center[2] = mins[2] + ((float)z + 0.5f) * RT_CLUSTER_VOLUME_CELL;

				cluster = RT_ResolvePointClusterUncached (center);
				rt_cluster_volume.cells[(z * dims[1] + y) * dims[0] + x] = (uint16_t)cluster;
				painted++;
				if (!cluster)
					painted_zero++;
			}
		}
	}

	rt_cluster_volume.texels = painted;
	rt_cluster_volume.empty = painted_zero;

	Con_Printf ("RT: cluster volume %ix%ix%i, %i texels, %i zero, %.1f ms, generation %u\n",
		dims[0], dims[1], dims[2], painted, painted_zero,
		(Sys_DoubleTime () - start_time) * 1000.0, rt_worldclusters.generation);
}

static int RT_SampleClusterVolume (const float *p)
{
	int idx[3];

	for (int a = 0; a < 3; a++)
	{
		float f = (p[a] - rt_cluster_volume.mins[a]) / rt_cluster_volume.cell;

		if (!(f > 0.0f))
			f = 0.0f;
		else if (f >= (float)rt_cluster_volume.dims[a])
			f = (float)rt_cluster_volume.dims[a] - 1.0f;

		idx[a] = (int)f;
	}

	return rt_cluster_volume.cells[(idx[2] * rt_cluster_volume.dims[1] + idx[1]) * rt_cluster_volume.dims[0] + idx[0]];
}

int RT_ParticleClusterAt (const vec3_t p)
{
	if (CVAR_TO_BOOL (rt_particle_volume) && rt_cluster_volume.cells &&
	    rt_worldclusters.model == cl.worldmodel &&
	    rt_cluster_volume.generation == rt_worldclusters.generation)
	{
		const int check = (int)rt_particle_volume_check.value;

		if (check > 0)
		{
			static atomic_uint32_t verify_counter;
			const uint32_t         n = Atomic_IncrementUInt32 (&verify_counter);

			if (n % (uint32_t)check == 0)
			{
				const int volume = RT_SampleClusterVolume (p);
				const int cpu = RT_ResolvePointClusterUncached (p);

				Atomic_AddUInt32 (&rt_volume_verify_samples, 1);

				if (volume != cpu)
				{
					Atomic_AddUInt32 (&rt_volume_verify_mismatch, 1);

					if (!volume && cpu)
						Atomic_AddUInt32 (&rt_volume_verify_lost, 1);
					else if (volume && !cpu)
						Atomic_AddUInt32 (&rt_volume_verify_extra, 1);
				}
			}
		}

		return RT_SampleClusterVolume (p);
	}

	return RT_ResolvePointCluster (p);
}

void RT_ClusterVolumeVerifyStats (uint64_t *samples, uint64_t *mismatch, uint64_t *lost, uint64_t *extra)
{
	if (samples)
		*samples = Atomic_LoadUInt32 (&rt_volume_verify_samples);
	if (mismatch)
		*mismatch = Atomic_LoadUInt32 (&rt_volume_verify_mismatch);
	if (lost)
		*lost = Atomic_LoadUInt32 (&rt_volume_verify_lost);
	if (extra)
		*extra = Atomic_LoadUInt32 (&rt_volume_verify_extra);
}

void RT_ClusterVolumeResetVerify (void)
{
	Atomic_StoreUInt32 (&rt_volume_verify_samples, 0);
	Atomic_StoreUInt32 (&rt_volume_verify_mismatch, 0);
	Atomic_StoreUInt32 (&rt_volume_verify_lost, 0);
	Atomic_StoreUInt32 (&rt_volume_verify_extra, 0);
}

/*
=================
RT_BuildClusterSkyVisibility

The per-cluster sky visibility of Q2RTX's compute_sky_visibility: a cluster keeps tracing its
sun ray only when the sky can be seen from it at all. The sun direction is a runtime cvar here,
so no direction is tested; instead the map's own PVS row of every leaf whose cluster holds a sky
surface is unioned, which marks exactly the clusters the sky is visible from - PVS is symmetric,
so "C sees K" is the same bit as "K sees C", and a sun ray from C that leaves through the sky of
K needs exactly that. A row of the map names a leaf by its index, as Mod_DecompressVis expands
it, and the cluster table names that leaf, so the union lands in the cluster the renderer asks
about (surf.cluster) in both tables. The rows of the grid table are projected instead and carry
the renderer's own +1 offset, so they are deliberately not read here. Every doubt (sky that
resolved into no cluster, a leaf with no row of its own, no row data at all, a row that decodes
short) marks everything, so a cluster only stops tracing when the sky is provably out of its
reach.
=================
*/
static void RT_BuildClusterSkyVisibility (void)
{
	qmodel_t *model = rt_worldclusters.model;
	const int num_clusters = rt_worldclusters.num_clusters;
	const int num_leafs = rt_worldclusters.num_leafs;
	// The rows the map carries: Mod_DecompressVis gives a row this many bytes in every table.
	const int leaf_row_bytes = (num_leafs + 31) / 8;
	const int num_bytes = (num_clusters + 7) / 8;
	uint8_t *has_sky;
	qboolean any_sky = false, any_cluster = false, everything = false;

	if (!model || num_clusters <= 0 || num_leafs <= 0 || !rt_worldclusters.leaf_cluster)
		return;

	const int last_leaf = (model->numleafs_lump > num_leafs) ? num_leafs : (num_leafs - 1);

	rt_worldclusters.sky_vis = (uint8_t *)Mem_Alloc (num_bytes);
	memset (rt_worldclusters.sky_vis, 0, num_bytes);
	// Cluster 0 is where geometry with no leaf of its own lands; it keeps tracing, as Q2RTX
	// keeps tracing for an invalid cluster.
	rt_worldclusters.sky_vis[0] |= 1;

	has_sky = (uint8_t *)Mem_Alloc (num_bytes);
	memset (has_sky, 0, num_bytes);

	for (int i = 0; i < model->numsurfaces; i++)
	{
		msurface_t *surf = &model->surfaces[i];
		int         c;

		if (!(surf->flags & SURF_DRAWSKY))
			continue;

		any_sky = true;
		c = RT_MapWorldCluster (RT_GetSurfaceCluster (model, surf));

		if (c <= 0 || c >= num_clusters)
			continue;

		has_sky[c >> 3] |= (uint8_t)(1u << (c & 7));
		any_cluster = true;
	}

	// A map with no sky surface at all, or sky that resolved into no cluster, says nothing
	// about where the sky is seen from: every cluster keeps tracing.
	if (!any_sky || !any_cluster)
		everything = true;

	if (any_cluster && !everything)
	{
		uint8_t *row = (uint8_t *)Mem_Alloc (leaf_row_bytes);

		if (!model->visdata || model->visdatasize <= 0)
		{
			// Without rows of its own the map is one the tables say sees everything.
			everything = true;
		}

		for (int leaf = 1; !everything && leaf <= last_leaf; leaf++)
		{
			const int      c = rt_worldclusters.leaf_cluster[leaf];
			const uint8_t *prow;
			int            offset, in, in_limit, b;

			// Only the leaves of a cluster that holds sky hand out the sky.
			if (c <= 0 || c >= num_clusters || !(has_sky[c >> 3] & (1u << (c & 7))))
				continue;

			prow = model->leafs[leaf].compressed_vis;

			if (prow == NULL)
			{
				everything = true;
				break;
			}

			/* The RLE of Mod_DecompressVis, followed the way Mod_DecompressVis follows it: a
			   nonzero byte is eight bits, a zero byte a run count that covers the byte it
			   starts at, and a byte of the row never costs more than two of the data. */
			offset = (int)(prow - model->visdata);
			in_limit = leaf_row_bytes * 2;

			if (offset < 0 || offset >= model->visdatasize)
			{
				everything = true;
				break;
			}

			if (in_limit > model->visdatasize - offset)
				in_limit = model->visdatasize - offset;

			memset (row, 0, leaf_row_bytes);

			for (in = 0, b = 0; b < leaf_row_bytes && in < in_limit; )
			{
				const uint8_t bits = prow[in++];

				if (bits != 0)
				{
					row[b++] = bits;
					continue;
				}

				if (in >= in_limit)
					break;

				{
					int run = prow[in++];

					if (run > leaf_row_bytes - b)
						run = leaf_row_bytes - b;

					b += run;
				}
			}

			// A row that decodes short of its length is corrupt; trust nothing.
			if (b < leaf_row_bytes)
			{
				everything = true;
				break;
			}

			// Bit b of the row names leaf b + 1, and the cluster table names that leaf.
			for (b = 0; b < leaf_row_bytes * 8 && b < num_leafs; b++)
			{
				int target;

				if (!(row[b >> 3] & (1u << (b & 7))))
					continue;

				target = rt_worldclusters.leaf_cluster[b + 1];

				if (target > 0 && target < num_clusters)
					rt_worldclusters.sky_vis[target >> 3] |= (uint8_t)(1u << (target & 7));
			}
		}

		Mem_Free (row);
	}

	if (everything)
		memset (rt_worldclusters.sky_vis, 0xFF, num_bytes);

	rt_worldclusters.sky_tracing = 0;
	rt_worldclusters.sky_holding = 0;

	for (int i = 0; i < num_clusters; i++)
	{
		if (rt_worldclusters.sky_vis[i >> 3] & (1u << (i & 7)))
			rt_worldclusters.sky_tracing++;

		if (has_sky[i >> 3] & (1u << (i & 7)))
			rt_worldclusters.sky_holding++;
	}

	Mem_Free (has_sky);
}

void RT_WorldMapStats (rt_world_report_t *out)
{
	memset (out, 0, sizeof (*out));

	if (!rt_worldclusters.num_clusters)
		return;

	out->clusters = rt_worldclusters.num_clusters;
	out->skyTracing = rt_worldclusters.sky_tracing;
	out->skyHolding = rt_worldclusters.sky_holding;

	out->volumeDims[0] = rt_cluster_volume.dims[0];
	out->volumeDims[1] = rt_cluster_volume.dims[1];
	out->volumeDims[2] = rt_cluster_volume.dims[2];
	out->volumeTexels = rt_cluster_volume.texels;
	out->volumeEmpty = rt_cluster_volume.empty;
}

static void RT_AutoGenerateMapLocalLightVolumes (const qmodel_t *model)
{
	if (RT_LightVolumeLocalHasSavedBlock () || RT_LightVolumeLocalCount () > 0)
		return;

	QrLocalLightVolumeGenInfo gen_info = { 0 };
	gen_info.numClusters = (uint32_t)rt_worldclusters.num_clusters;
	gen_info.pClusterMins = rt_worldclusters.cluster_mins;
	gen_info.pClusterMaxs = rt_worldclusters.cluster_maxs;
	gen_info.pClusterFlags = rt_worldclusters.cluster_flags;
	gen_info.pClusterSkyVisibility = rt_worldclusters.sky_vis;
	if (model != NULL)
	{
		gen_info.hasSceneBounds = QR_TRUE;
		VectorCopy (model->mins, gen_info.sceneBoundsMin.data);
		VectorCopy (model->maxs, gen_info.sceneBoundsMax.data);
	}
	gen_info.unitsPerMeter = 40.0f;
	gen_info.maxVolumes = QR_LIGHT_VOLUME_MAX_LOCAL;
	(void)RT_LightVolumeLocalAutoGenerate (&gen_info);
}

void RT_UploadSkyVisibility (void)
{
	qmodel_t *model = cl.worldmodel;

	if (!model || !model->leafs || !model->surfaces || model->numleafs < 2 || !vulkan_globals.instance)
		return;

	RT_BuildWorldClusters ();
	RT_BuildClusterVolume ();
	RT_BuildClusterSkyVisibility ();

	QrClusterSkyVisibilityUploadInfo info =
	{
		.numClusters           = (uint32_t)rt_worldclusters.num_clusters,
		.pClusterSkyVisibility = rt_worldclusters.sky_vis,
	};

	QrResult r = qrUploadClusterSkyVisibility (vulkan_globals.instance, &info);
	QR_CHECK (r);
	RT_AutoGenerateMapLocalLightVolumes (model);
}

void RT_PrintEmissiveStats (void)
{
	RT_LightReportPrint ("emissive pass: %i surfaces considered -> %i static world lights baked (whole map, %i projectors), %i entity lights uploaded (all passes)\n",
		(int) Atomic_LoadUInt32 (&rt_emis_stats.surfaces), (int) Atomic_LoadUInt32 (&rt_emis_stats.static_queued),
		(int) Atomic_LoadUInt32 (&rt_emis_stats.projector), (int) Atomic_LoadUInt32 (&rt_emis_stats.dynamic));
	RT_LightReportPrint ("rejected: %i no light material, %i no light color, %i lightstyle off, %i degenerate, %i of a dark animation frame\n",
		(int) Atomic_LoadUInt32 (&rt_emis_stats.no_material), (int) Atomic_LoadUInt32 (&rt_emis_stats.no_color),
		(int) Atomic_LoadUInt32 (&rt_emis_stats.style_off), (int) Atomic_LoadUInt32 (&rt_emis_stats.degenerate),
		(int) Atomic_LoadUInt32 (&rt_emis_stats.frame_off));

	if (Atomic_LoadUInt32 (&rt_emis_stats.glow_lights) || Atomic_LoadUInt32 (&rt_emis_stats.glow_no_support) ||
	    Atomic_LoadUInt32 (&rt_emis_stats.glow_fallback))
		RT_LightReportPrint ("partial-glow textures: %i faces built %i polygon lights, %i faces had no glow support, %i faces fell back to the whole surface\n",
			(int) Atomic_LoadUInt32 (&rt_emis_stats.glow_faces), (int) Atomic_LoadUInt32 (&rt_emis_stats.glow_lights),
			(int) Atomic_LoadUInt32 (&rt_emis_stats.glow_no_support),
			(int) Atomic_LoadUInt32 (&rt_emis_stats.glow_fallback));

	if (Atomic_LoadUInt32 (&rt_emis_stats.too_small) || Atomic_LoadUInt32 (&rt_emis_stats.poly_capped) || Atomic_LoadUInt32 (&rt_emis_stats.buried) || Atomic_LoadUInt32 (&rt_emis_stats.model_small))
		RT_LightReportPrint ("dtal limits: %i surface polygons under rt_dtal_minarea, %i glow polygons cut by rt_dtal_maxpolys, %i model pieces under rt_dtal_model_minarea, %i polygons buried under rt_dtal_clearance\n",
			(int) Atomic_LoadUInt32 (&rt_emis_stats.too_small), (int) Atomic_LoadUInt32 (&rt_emis_stats.poly_capped),
			(int) Atomic_LoadUInt32 (&rt_emis_stats.model_small), (int) Atomic_LoadUInt32 (&rt_emis_stats.buried));

	if (Atomic_LoadUInt32 (&rt_buried_traces) || Atomic_LoadUInt32 (&rt_buried_hits) ||
	    Atomic_LoadUInt32 (&rt_buried_model_traces) || Atomic_LoadUInt32 (&rt_buried_model_hits))
		RT_LightReportPrint ("rt_dtal_clearance: %i polygons traced, %i served from the cache; alias models: %i traced, %i served from the cache\n",
			(int) Atomic_LoadUInt32 (&rt_buried_traces), (int) Atomic_LoadUInt32 (&rt_buried_hits),
			(int) Atomic_LoadUInt32 (&rt_buried_model_traces), (int) Atomic_LoadUInt32 (&rt_buried_model_hits));

	if (Atomic_LoadUInt32 (&rt_emis_stats.model_lights) || Atomic_LoadUInt32 (&rt_emis_stats.model_capped))
		RT_LightReportPrint ("alias models: %i textured-area lights built from model geometry, %i models turned down by the frame budget\n",
			(int) Atomic_LoadUInt32 (&rt_emis_stats.model_lights), (int) Atomic_LoadUInt32 (&rt_emis_stats.model_capped));

	if (Atomic_LoadUInt32 (&rt_emis_stats.proxy))
		RT_LightReportPrint ("dtal proxies: %i small emitters light as one synthesized dlight each (%i of them models, %i stored for the next frames)\n",
			(int) Atomic_LoadUInt32 (&rt_emis_stats.proxy), (int) Atomic_LoadUInt32 (&rt_emis_stats.proxy_model),
			rt_wldlights_proxy_count);

	if (Atomic_LoadUInt32 (&rt_emis_stats.proxy_dropped))
		RT_LightReportPrint ("WARNING: the stored dtal proxy list is full (%i/%i), %i dropped - "
			"raise RT_WLDPROXY_MAX or reduce the small emitters\n",
			rt_wldlights_proxy_count, RT_WLDPROXY_MAX, (int) Atomic_LoadUInt32 (&rt_emis_stats.proxy_dropped));

	if (CVAR_TO_FLOAT (rt_dtal_groups) > 0.0f)
	{
		const int groups = rt_dtal_groups_active ? rt_dtal_build->groupCount : 0;
		const int members = rt_dtal_groups_active ? rt_dtal_build->memberCount : 0;

		RT_LightReportPrint ("dtal groups (rt_dtal_groups %g, spacing %g): %i admitted pieces -> %i parents, %i member patches, %i oversized pieces, %i refused, %i builds, %i reused collections; %s\n",
			CVAR_TO_FLOAT (rt_dtal_groups), CVAR_TO_FLOAT (rt_dtal_spacing), rt_dtal_group_inputs, groups, members,
			rt_dtal_group_oversized, rt_dtal_group_budget_refused, rt_dtal_group_builds,
			rt_dtal_group_reuses,
			rt_dtal_groups_active ? "active" : (rt_dtal_groups_failed ? "failed, per-piece lights stay" : "inactive"));
	}

	if (CVAR_TO_FLOAT (rt_dtal_lod) > 0.0f)
	{
		const rt_dtal_lod_stats_t *lod_stats = &rt_dtal_lod_last_stats;

		RT_LightReportPrint ("dtal lod (rt_dtal_lod %g, start %g, screen %g, bands %g): %i groups -> %llu merged in %llu nodes, %llu individual, %llu transitions, %llu degenerate refusals; %i node records + %i group records, %i buried refusals; %s\n",
			CVAR_TO_FLOAT (rt_dtal_lod), CVAR_TO_FLOAT (rt_dtal_lod_start), CVAR_TO_FLOAT (rt_dtal_lod_screen),
			CVAR_TO_FLOAT (rt_dtal_lod_maxbands),
			(rt_dtal_lod_active && rt_dtal_lod_state != NULL) ? RT_Dtal_Lod_GroupCount (rt_dtal_lod_state) : 0,
			(unsigned long long) lod_stats->mergedGroups, (unsigned long long) lod_stats->publishedNodes,
			(unsigned long long) lod_stats->individualGroups, (unsigned long long) lod_stats->transitions,
			(unsigned long long) lod_stats->degenerateRefused,
			rt_dtal_lod_node_records, rt_dtal_lod_group_records,
			rt_dtal_lod_buried_refused,
			rt_dtal_lod_active ? "active (precomputed hierarchy)" : "inactive");
	}

	if (Atomic_LoadUInt32 (&rt_emis_stats.static_dropped) || rt_wldlights_emissive_count >= MAX_WORLDLIGHTS_COUNT)
		RT_LightReportPrint ("WARNING: the static world-light list is full (%i/%i), %i dropped - "
			"raise MAX_WORLDLIGHTS_COUNT or reduce emissive surfaces\n",
			rt_wldlights_emissive_count, MAX_WORLDLIGHTS_COUNT, (int) Atomic_LoadUInt32 (&rt_emis_stats.static_dropped));

	char skipTexture[RT_EMIS_SKIP_NAMES][32];
	char skipReason[RT_EMIS_SKIP_NAMES][24];
	int  skipCount[RT_EMIS_SKIP_NAMES];
	int  skipNum;

	RT_EmisSkipLock ();
	skipNum = rt_emis_skip_num;
	memcpy (skipTexture, rt_emis_skip_texture, sizeof (skipTexture));
	memcpy (skipReason, rt_emis_skip_reason, sizeof (skipReason));
	memcpy (skipCount, rt_emis_skip_count, sizeof (skipCount));
	RT_EmisSkipUnlock ();

	for (int i = 0; i < skipNum; i++)
		RT_LightReportPrint ("  skipped %-16s x%-5i (%s)\n", skipTexture[i], skipCount[i], skipReason[i]);

	if (skipNum >= RT_EMIS_SKIP_NAMES)
		RT_LightReportPrint ("  ... more rejected textures not listed\n");

	for (int i = 0; i < rt_emis_watch_num; i++)
	{
		rt_emis_watch_t *w = &rt_emis_watch[i];
		RT_LightReportPrint ("  <%s> visible %i -> lights %i (rejected %i no material, %i no color, %i style off, %i degenerate, %i dark frame)\n",
			w->name, (int)Atomic_LoadUInt32 (&w->surfaces), (int)Atomic_LoadUInt32 (&w->lights),
			(int)Atomic_LoadUInt32 (&w->no_material), (int)Atomic_LoadUInt32 (&w->no_color),
			(int)Atomic_LoadUInt32 (&w->style_off), (int)Atomic_LoadUInt32 (&w->degenerate),
			(int)Atomic_LoadUInt32 (&w->frame_off));

		if (w->hist_frames > 0)
			RT_LightReportPrint ("       since the filter was set: %i frames visible, lit %i, dark %i, %i with a lightstyle reject, %i on a dark animation frame, lights %i..%i%s\n",
				w->hist_frames, w->hist_lit, w->hist_dark, w->hist_style_off, w->hist_frame_off,
				(w->hist_min_lights > w->hist_max_lights) ? 0 : w->hist_min_lights, w->hist_max_lights,
				(w->hist_lit > 0 && w->hist_dark > 0) ? "   <-- INTERMITTENT" : "");

		if (w->style_count > 0 || w->min_style_scale < 1.0f)
		{
			RT_LightReportPrint ("       lightstyle: scale %.2f on styles", w->min_style_scale);
			for (int j = 0; j < w->style_count; j++)
				RT_LightReportPrint (" %i(value %i)", w->styles[j], d_lightstylevalue[w->styles[j]]);
			if (w->style_count == 0)
				RT_LightReportPrint (" (none: surface is unlit by style)");
			RT_LightReportPrint ("%s\n", (w->min_style_scale <= 0.0f) ? "  <-- LIGHT DROPPED WHILE THE STYLE IS DARK" : "");
		}
	}

	if (rt_light_report_filter.string[0] && rt_emis_watch_num == 0)
		RT_LightReportPrint ("  (no visible surface matched \"%s\" this frame)\n", rt_light_report_filter.string);
}

void RT_LightReport_f (void)
{
	char filter[64] = "";

	if (Cmd_Argc () > 1)
	{
		const char *a1 = Cmd_Argv (1);
		if (a1[0] >= '0' && a1[0] <= '9')
		{
			if (Cmd_Argc () > 2)
				q_snprintf (filter, sizeof (filter), "%s", Cmd_Argv (2));
		}
		else
		{
			q_snprintf (filter, sizeof (filter), "%s", a1);
		}
	}

	Cvar_Set ("rt_light_report_filter", filter);

	RT_PrintEmissiveStats ();
	RT_LightReportPrint ("\n");
	RT_LightGridReport_f ();
}
