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
// r_sprite.c -- sprite model rendering

#include "quakedef.h"
#include "gl_heap.h"
#include "rt_lights.h"
#include "rt_phase12_helpers.h"
#include "rt_effects.h"

extern cvar_t rt_model_metal, rt_model_rough;
extern cvar_t rt_dlight_intensity, rt_dlight_radius;

/*
================
R_GetSpriteFrame
================
*/
static mspriteframe_t *R_GetSpriteFrame (entity_t *currentent)
{
	msprite_t      *psprite;
	mspritegroup_t *pspritegroup;
	mspriteframe_t *pspriteframe;
	int             i, numframes, frame;
	float		  *pintervals, fullinterval, targettime, time;

	psprite = (msprite_t *)currentent->model->extradata;
	frame = currentent->frame;

	if ((frame >= psprite->numframes) || (frame < 0))
	{
		Con_DPrintf ("R_DrawSprite: no such frame %d for '%s'\n", frame, currentent->model->name);
		frame = 0;
	}

	if (psprite->frames[frame].type == SPR_SINGLE)
	{
		pspriteframe = psprite->frames[frame].frameptr;
	}
	else
	{
		pspritegroup = (mspritegroup_t *)psprite->frames[frame].frameptr;
		pintervals = pspritegroup->intervals;
		numframes = pspritegroup->numframes;
		fullinterval = pintervals[numframes - 1];

		time = cl.time + currentent->syncbase;

		// when loading in Mod_LoadSpriteGroup, we guaranteed all interval values
		// are positive, so we don't have to worry about division by 0
		targettime = time - ((int)(time / fullinterval)) * fullinterval;

		for (i = 0; i < (numframes - 1); i++)
		{
			if (pintervals[i] > targettime)
				break;
		}

		pspriteframe = pspritegroup->frames[i];
	}

	return pspriteframe;
}

/*
================
R_CreateSpriteVertices
================
*/
// The axes a sprite's quad is built on, by sprite type.
static qboolean R_SpriteQuadAxes (entity_t *e, vec3_t out_up, vec3_t out_right)
{
	msprite_t *psprite = (msprite_t *)e->model->extradata;
	vec3_t     v_forward;
	float      angle, sr, cr;

	switch (psprite->type)
	{
	case SPR_VP_PARALLEL_UPRIGHT: // faces view plane, up is towards the heavens
		out_up[0] = 0; out_up[1] = 0; out_up[2] = 1;
		VectorCopy (vright, out_right);
		break;
	case SPR_FACING_UPRIGHT: // faces camera origin, up is towards the heavens
		VectorSubtract (e->origin, r_origin, v_forward);
		v_forward[2] = 0;
		VectorNormalizeFast (v_forward);
		out_right[0] = v_forward[1];
		out_right[1] = -v_forward[0];
		out_right[2] = 0;
		out_up[0] = 0; out_up[1] = 0; out_up[2] = 1;
		break;
	case SPR_VP_PARALLEL: // faces view plane, up is towards the top of the screen
		VectorCopy (vup, out_up);
		VectorCopy (vright, out_right);
		break;
	case SPR_ORIENTED: // pitch yaw roll are independent of camera
		AngleVectors (e->angles, v_forward, out_right, out_up);
		break;
	case SPR_VP_PARALLEL_ORIENTED: // faces view plane, but obeys roll value
		angle = e->angles[ROLL] * M_PI_DIV_180;
		sr = sin (angle);
		cr = cos (angle);
		out_right[0] = vright[0] * cr + vup[0] * sr;
		out_right[1] = vright[1] * cr + vup[1] * sr;
		out_right[2] = vright[2] * cr + vup[2] * sr;
		out_up[0] = vright[0] * -sr + vup[0] * cr;
		out_up[1] = vright[1] * -sr + vup[1] * cr;
		out_up[2] = vright[2] * -sr + vup[2] * cr;
		break;
	default:
		return false;
	}
	return true;
}

static void R_CreateSpriteVertices (entity_t *e, mspriteframe_t *frame, QrVertex vertices[4])
{
	vec3_t     point, v_up, v_right;
	float     *s_up, *s_right;

	if (!R_SpriteQuadAxes (e, v_up, v_right))
		return;
	s_up = v_up;
	s_right = v_right;

	VectorMA (e->origin, frame->down, s_up, point);
	VectorMA (point, frame->left, s_right, point);
	vertices[0].position[0] = point[0];
	vertices[0].position[1] = point[1];
	vertices[0].position[2] = point[2];
	vertices[0].texCoord[0] = 0.0f;
	vertices[0].texCoord[1] = frame->tmax;
	vertices[0].packedColor = RT_PACKED_COLOR_WHITE;

	VectorMA (e->origin, frame->up, s_up, point);
	VectorMA (point, frame->left, s_right, point);
	vertices[1].position[0] = point[0];
	vertices[1].position[1] = point[1];
	vertices[1].position[2] = point[2];
	vertices[1].texCoord[0] = 0.0f;
	vertices[1].texCoord[1] = 0.0f;
	vertices[1].packedColor = RT_PACKED_COLOR_WHITE;

	VectorMA (e->origin, frame->up, s_up, point);
	VectorMA (point, frame->right, s_right, point);
	vertices[2].position[0] = point[0];
	vertices[2].position[1] = point[1];
	vertices[2].position[2] = point[2];
	vertices[2].texCoord[0] = frame->smax;
	vertices[2].texCoord[1] = 0.0f;
	vertices[2].packedColor = RT_PACKED_COLOR_WHITE;

	VectorMA (e->origin, frame->down, s_up, point);
	VectorMA (point, frame->right, s_right, point);
	vertices[3].position[0] = point[0];
	vertices[3].position[1] = point[1];
	vertices[3].position[2] = point[2];
	vertices[3].texCoord[0] = frame->smax;
	vertices[3].texCoord[1] = frame->tmax;
	vertices[3].packedColor = RT_PACKED_COLOR_WHITE;
}

/*
=================
R_DrawSpriteModel -- johnfitz -- rewritten: now supports all orientations
=================
*/
static qboolean R_SpriteNeedsAlphaTest (const gltexture_t *tx)
{
	return tx && !tx->rtopaquealpha && tx->source_format == SRC_INDEXED && (tx->flags & TEXPREF_ALPHA);
}

static void R_FillSpriteRasterInfo (QrRasterizedGeometryUploadInfo *info, const gltexture_t *tx, qboolean is_decal)
{
	const uint32_t uv_flag = RT_UV_TRANSFORM_ACTIVE (tx) ? QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM : 0;

	if (is_decal && !(tx && tx->rtopaquealpha))
	{
		info->pipelineState =
			QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
			QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE |
			QR_RASTERIZED_GEOMETRY_STATE_ALPHA_TEST |
			uv_flag;
		info->blendFuncSrc = 0;
		info->blendFuncDst = 0;
		return;
	}

	const uint32_t proxy_flag = is_decal ? 0 : QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE;
	const uint32_t alpha_flag = R_SpriteNeedsAlphaTest (tx) ? QR_RASTERIZED_GEOMETRY_STATE_ALPHA_TEST : 0;
	info->pipelineState =
		QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
		QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
		proxy_flag |
		alpha_flag |
		uv_flag;

	if (tx && tx->rtopaquealpha)
	{
		info->blendFuncSrc = QR_BLEND_FACTOR_ONE;
		info->blendFuncDst = QR_BLEND_FACTOR_ONE;
		return;
	}

	info->blendFuncSrc = (tx && (tx->flags & TEXPREF_PREMULTIPLY))
		? QR_BLEND_FACTOR_ONE
		: QR_BLEND_FACTOR_SRC_ALPHA;
	info->blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
}

#define RT_SPRITE_BATCH_MAX_QUADS   512
#define RT_SPRITE_BATCH_MAX_BUCKETS 32

typedef struct rt_sprite_bucket_s
{
	rt_sprite_batch_key_t key;
	int                   head;
	int                   tail;
	int                   count;
} rt_sprite_bucket_t;

typedef struct rt_sprite_batch_s
{
	QrVertex           quad_verts[RT_SPRITE_BATCH_MAX_QUADS * 4];
	int                quad_next[RT_SPRITE_BATCH_MAX_QUADS];
	QrVertex           flush_verts[RT_SPRITE_BATCH_MAX_QUADS * 4];
	uint32_t           indices[RT_SPRITE_BATCH_MAX_QUADS * 6];
	rt_sprite_bucket_t buckets[RT_SPRITE_BATCH_MAX_BUCKETS];
	int                quad_count;
	int                bucket_count;
	qboolean           active;
	qboolean           indices_ready;
} rt_sprite_batch_t;

static THREAD_LOCAL rt_sprite_batch_t rt_sprite_batch;

static void R_SpriteBatchFlushInternal (rt_sprite_batch_t *batch)
{
	if (batch->quad_count <= 0)
	{
		batch->bucket_count = 0;
		return;
	}

	for (int b = 0; b < batch->bucket_count; b++)
	{
		const rt_sprite_bucket_t *const bucket = &batch->buckets[b];
		if (bucket->count <= 0)
			continue;

		int out_q = 0;
		for (int q = bucket->head; q >= 0; q = batch->quad_next[q], out_q++)
		{
			for (int k = 0; k < 4; k++)
				batch->flush_verts[out_q * 4 + k] = batch->quad_verts[q * 4 + k];
		}

		QrRasterizedGeometryUploadInfo info = {
			.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT,
			.vertexCount = (uint32_t)(out_q * 4),
			.pVertices = batch->flush_verts,
			.indexCount = (uint32_t)(out_q * 6),
			.pIndices = batch->indices,
			.transform = RT_TRANSFORM_IDENTITY,
			.color = RT_COLOR_WHITE,
			.texCoordScale = {bucket->key.texCoordScale[0], bucket->key.texCoordScale[1]},
			.texCoordOffset = {bucket->key.texCoordOffset[0], bucket->key.texCoordOffset[1]},
			.material = bucket->key.material,
			.pipelineState = bucket->key.pipelineState,
			.blendFuncSrc = bucket->key.blendFuncSrc,
			.blendFuncDst = bucket->key.blendFuncDst,
		};

		QrResult r = qrUploadRasterizedGeometry (vulkan_globals.instance, &info, NULL, NULL);
		QR_CHECK (r);
	}

	batch->quad_count = 0;
	batch->bucket_count = 0;
}

void R_SpriteBatchBegin (void)
{
	rt_sprite_batch_t *const batch = &rt_sprite_batch;
	if (!batch->indices_ready)
	{
		RT_SpriteBuildQuadIndices (RT_SPRITE_BATCH_MAX_QUADS, batch->indices);
		batch->indices_ready = true;
	}
	batch->quad_count = 0;
	batch->bucket_count = 0;
	batch->active = true;
}

void R_SpriteBatchFlush (void)
{
	rt_sprite_batch_t *const batch = &rt_sprite_batch;
	R_SpriteBatchFlushInternal (batch);
	batch->active = false;
}

static qboolean R_SpriteBatchTryAdd (const QrRasterizedGeometryUploadInfo *info)
{
	rt_sprite_batch_t *const batch = &rt_sprite_batch;
	if (!batch->active || info->vertexCount != 4u || info->indexCount != 6u)
		return false;

	const rt_sprite_batch_key_t key = {
		.material = info->material,
		.pipelineState = info->pipelineState,
		.blendFuncSrc = info->blendFuncSrc,
		.blendFuncDst = info->blendFuncDst,
		.texCoordScale = {info->texCoordScale[0], info->texCoordScale[1]},
		.texCoordOffset = {info->texCoordOffset[0], info->texCoordOffset[1]},
	};

	int bidx = -1;
	for (int b = 0; b < batch->bucket_count; b++)
	{
		if (RT_SpriteBatchKeyMatch (&batch->buckets[b].key, &key))
		{
			bidx = b;
			break;
		}
	}

	if (batch->quad_count >= RT_SPRITE_BATCH_MAX_QUADS ||
	    (bidx < 0 && batch->bucket_count >= RT_SPRITE_BATCH_MAX_BUCKETS))
	{
		R_SpriteBatchFlushInternal (batch);
		bidx = -1;
	}

	if (bidx < 0)
	{
		bidx = batch->bucket_count++;
		batch->buckets[bidx].key = key;
		batch->buckets[bidx].head = -1;
		batch->buckets[bidx].tail = -1;
		batch->buckets[bidx].count = 0;
	}

	const int                 q = batch->quad_count++;
	rt_sprite_bucket_t *const bucket = &batch->buckets[bidx];
	for (int k = 0; k < 4; k++)
		batch->quad_verts[q * 4 + k] = info->pVertices[k];
	batch->quad_next[q] = -1;
	if (bucket->tail >= 0)
		batch->quad_next[bucket->tail] = q;
	else
		bucket->head = q;
	bucket->tail = q;
	bucket->count++;
	return true;
}

static void R_UploadSpriteRasterized (const gltexture_t *tx, qboolean is_decal, const QrVertex vertices[4])
{
	QrRasterizedGeometryUploadInfo info = {
		.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT,
		.vertexCount = 4u,
		.pVertices = vertices,
		.indexCount = RT_GetFanIndexCount (4u),
		.pIndices = RT_GetFanIndices (4u),
		.transform = RT_TRANSFORM_IDENTITY,
		.color = RT_COLOR_WHITE,
		.texCoordScale = {tx ? tx->rtuvscale[0] : 1.0f, tx ? tx->rtuvscale[1] : 1.0f},
		.texCoordOffset = {tx ? tx->rtuvoffset[0] : 0.0f, tx ? tx->rtuvoffset[1] : 0.0f},
		.material = tx ? RT_RASTER_MATERIAL (tx) : QR_NO_MATERIAL,
	};
	R_FillSpriteRasterInfo (&info, tx, is_decal);

	if (R_SpriteBatchTryAdd (&info))
		return;

	QrResult r = qrUploadRasterizedGeometry (vulkan_globals.instance, &info, NULL, NULL);
	QR_CHECK (r);
}

static qboolean R_HandleSpriteEffectsAndLight (const entity_t *e, int entuniqueid, const gltexture_t *tx, const QrVertex vertices[4])
{
	qboolean keep_light = false;
	const qboolean replaced = RT_Effects_ShouldHideSprite (e, entuniqueid, &keep_light);
	if (replaced && !keep_light)
		return true;

	if (tx && tx->rthaslightcolor && tx->rtislight && RT_AllowFakeLights ())
	{
		rt_emitter_light_t light = {0};

		light.name = tx->name;
		light.uniqueID = RT_GetSpriteModelUniqueId (entuniqueid);
		light.kind = RT_LIGHT_KIND_MATERIAL;
		VectorCopy (e->origin, light.position);
		VectorCopy (tx->rtlightcolor, light.color);
		light.intensity = CVAR_TO_FLOAT (rt_dlight_intensity);
		light.radius = CVAR_TO_FLOAT (rt_dlight_radius);
		/* the light of a sprite is as big as the quad it draws */
		{
			const float dx = vertices[0].position[0] - vertices[2].position[0];
			const float dy = vertices[0].position[1] - vertices[2].position[1];
			const float dz = vertices[0].position[2] - vertices[2].position[2];

			light.modelSize = QUAKEUNIT_TO_METRIC (0.5f * sqrtf (dx * dx + dy * dy + dz * dz));
		}
		light.style = -1;

		RT_LIGHT_Emit (&light);
	}

	return replaced;
}

void R_DrawSpriteModel (cb_context_t *cbx, entity_t *e, int entuniqueid)
{
	msprite_t      *psprite = (msprite_t *)e->model->extradata;
	mspriteframe_t *frame = R_GetSpriteFrame (e);
	gltexture_t    *tx = frame->gltexture;

    QrVertex vertices[4] = {0};
	R_CreateSpriteVertices (e, frame, vertices);

	const qboolean is_decal = psprite->type == SPR_ORIENTED;
	const qboolean is_rasterized = !(tx && (tx->rtglass || tx->rtwater));

	// Level effects (`<level>: effects:` in qray.lights.yaml) can replace this sprite by
	// volumetric smoke and GPU particles (rt_effects.c): the quad is skipped, and its
	// material light stays unless `keep_sprite_light: false`.
	if (R_HandleSpriteEffectsAndLight (e, entuniqueid, tx, vertices))
		return;

	if (is_rasterized)
	{
		R_UploadSpriteRasterized (tx, is_decal, vertices);
	}
	else
	{
		QrGeometryUploadInfo info = {
			.uniqueID = RT_GetSpriteModelUniqueId (entuniqueid),
			.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT |
			         ((tx && tx->rtalphatest) ? QR_GEOMETRY_UPLOAD_ALPHA_TRANSMISSION_BIT : 0) |
			         ((tx && tx->rtglass) ? QR_GEOMETRY_UPLOAD_GLASS_CUTOUT_BIT : 0) |
			         (RT_UV_TRANSFORM_ACTIVE (tx) ? QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT : 0),
			.geomType = QR_GEOMETRY_TYPE_DYNAMIC,
			.passThroughType = (tx && tx->rtglass)
			    ? QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT
			    : (tx && tx->rtwater)
			          ? QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT
			          : QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED,
			.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
			.vertexCount = countof (vertices),
			.pVertices = vertices,
			.indexCount = RT_GetFanIndexCount (countof (vertices)),
			.pIndices = RT_GetFanIndices (countof (vertices)),
			.layerColors = {RT_COLOR_WHITE, {tx && tx->rtglass ? tx->rtglasscolor[0] : 0.0f, tx && tx->rtglass ? tx->rtglasscolor[1] : 0.0f, tx && tx->rtglass ? tx->rtglasscolor[2] : 0.0f, 0.0f},
			                {tx && tx->rtglass ? tx->rtglassior : 0.0f,
			                 tx && tx->rtglass ? tx->rtglassthickness : 0.0f, 0.0f, 0.0f}},
			.layerBlendingTypes = {QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE},
			.texCoordScale = {tx ? tx->rtuvscale[0] : 1.0f, tx ? tx->rtuvscale[1] : 1.0f},
			.texCoordOffset = {tx ? tx->rtuvoffset[0] : 0.0f, tx ? tx->rtuvoffset[1] : 0.0f},
			.defaultRoughness = CVAR_TO_FLOAT (rt_model_rough),
			.defaultMetallicity = CVAR_TO_FLOAT (rt_model_metal),
			.defaultEmission = 0,
			.geomMaterial = {tx ? tx->rtmaterial : QR_NO_MATERIAL, tx && tx->rtglass ? tx->rtoverlaymaterial : QR_NO_MATERIAL},
			.transform = RT_TRANSFORM_IDENTITY,
		};

		qrUploadLanePush (vulkan_globals.instance, QR_UPLOAD_LANE_SPRITE);
		QrResult r = qrUploadGeometry (vulkan_globals.instance, &info);
		qrUploadLanePop (vulkan_globals.instance);
		QR_CHECK (r);
	}
}

/*
=================
R_DrawSpriteModel_ShowTris
=================
*/
void R_DrawSpriteModel_ShowTris (cb_context_t *cbx, entity_t *e)
{
}
