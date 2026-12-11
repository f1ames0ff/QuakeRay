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
// gl_sky.c

#include "gl_heap.h"
#include "quakedef.h"
#include "rt_phase12_helpers.h"

extern cvar_t rt_brush_metal, rt_brush_rough;

#define RT_SKY_CULLING 0

#define MAX_CLIP_VERTS 64

float Fog_GetDensity (void);
void  Fog_GetColor (float *c);
qboolean Fog_Enabled (void);

extern atomic_uint32_t rs_skypolys;  // for r_speeds readout
extern atomic_uint32_t rs_skypasses; // for r_speeds readout
float                  skyflatcolor[3];
#if RT_SKY_CULLING
float                  skymins[2][6], skymaxs[2][6];
#endif

// Brightest spot of the classic (non-procedural) sky, computed at load time and
// used to aim the god rays when rt_physical_sky 0 (no directional sun light).
// The scrolling 2-layer sky and the static skybox are tracked independently and
// the accessor below picks whichever is actually being drawn.
static qboolean sky_brightest_2layer_valid;
static int      sky_brightest_texel_x, sky_brightest_texel_y;
static int      sky_brightest_width, sky_brightest_height;
static float    sky_brightest_2layer_color[3];

static qboolean sky_brightest_skybox_valid;
static float    sky_brightest_skybox_direction[3];
static float    sky_brightest_skybox_color[3];

#define SKY_BRIGHT_CELLS 16

typedef struct
{
	float luminance;
	float direction[3];
	float color[3];
	float count;
} sky_bright_cell_t;

typedef struct
{
	float luminance;
	float uv[2];
	float color[3];
	float count;
} sky_bright_layer_cell_t;

static sky_bright_cell_t       sky_bright_skybox_cells[6][SKY_BRIGHT_CELLS][SKY_BRIGHT_CELLS];
static sky_bright_layer_cell_t sky_bright_2layer_cells[SKY_BRIGHT_CELLS][SKY_BRIGHT_CELLS];

char skybox_name[1024]; // name of current skybox, or "" if no skybox

gltexture_t *skybox_textures[6];
gltexture_t *solidskytexture, *alphaskytexture;

extern cvar_t gl_farclip;
cvar_t        r_fastsky = {"r_fastsky", "0", CVAR_NONE};
cvar_t        r_sky_quality = {"r_sky_quality", "12", CVAR_NONE};
cvar_t        r_skyalpha = {"r_skyalpha", "1", CVAR_NONE};
cvar_t        r_skyfog = {"r_skyfog", "0.5", CVAR_NONE};

int skytexorder[6] = {0, 2, 1, 3, 4, 5}; // for skybox

vec3_t skyclip[6] = {{1, 1, 0}, {1, -1, 0}, {0, -1, 1}, {0, 1, 1}, {1, 0, 1}, {-1, 0, 1}};

int st_to_vec[6][3] = {
	{3, -1, 2}, {-3, 1, 2}, {1, 3, 2}, {-1, -3, 2}, {-2, -1, 3}, // straight up
	{2, -1, -3}                                                  // straight down
};

int vec_to_st[6][3] = {{-2, 3, 1}, {2, 3, -1}, {1, 3, 2}, {-1, 3, -2}, {-2, -1, 3}, {-2, 1, -3}};

float skyfog; // ericw

static SDL_mutex *load_skytexture_mutex;
static int max_skytexture_index = -1;

typedef struct
{
	float position[3];
	float texcoord1[2];
	float texcoord2[2];
	byte  color[4];
} skylayervertex_t;

extern cvar_t rt_enable_pvs;

typedef struct
{
	QrVertex *verts;
	int       verts_count;
	int       verts_allocated;
} rt_skybatch_t;

static rt_skybatch_t rt_skybatch_solid = {0};
static rt_skybatch_t rt_skybatch_alpha = {0};
static uint32_t     *rt_sky_grid_indices = NULL;
static int           rt_sky_grid_di = 0;
static int           rt_sky_grid_dj = 0;
static uint32_t      rt_sky_grid_index_cap = 0u;

//==============================================================================
//
//  INIT
//
//==============================================================================

static float Sky_Luminance (float r, float g, float b)
{
	return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

static void Sky_StoreBrightestTexel (int x, int y, int width, int height, const float color[3])
{
	sky_brightest_2layer_valid = true;
	sky_brightest_texel_x = x;
	sky_brightest_texel_y = y;
	sky_brightest_width = width;
	sky_brightest_height = height;
	VectorCopy (color, sky_brightest_2layer_color);
}

// Scans an indexed solid sky layer (palette indices) for the brightest texel.
static void Sky_FindBrightestIndexed (const byte *src, int width, int height)
{
	int   bestx = 0, besty = 0;
	float bestlum = -1.0f;
	float bestcolor[3] = {1.0f, 1.0f, 1.0f};

	memset (sky_bright_2layer_cells, 0, sizeof (sky_bright_2layer_cells));

	for (int y = 0; y < height; y++)
	{
		for (int x = 0; x < width; x++)
		{
			const byte *rgba = (const byte *)&d_8to24table[src[y * width + x]];
			const float r = rgba[0] / 255.0f;
			const float g = rgba[1] / 255.0f;
			const float b = rgba[2] / 255.0f;
			const float lum = Sky_Luminance (r, g, b);

			const int cx = x * SKY_BRIGHT_CELLS / width;
			const int cy = y * SKY_BRIGHT_CELLS / height;
			sky_bright_layer_cell_t *cell = &sky_bright_2layer_cells[cy][cx];

			cell->luminance += lum;
			cell->uv[0] += x * lum;
			cell->uv[1] += y * lum;
			cell->color[0] += r * lum;
			cell->color[1] += g * lum;
			cell->color[2] += b * lum;
			cell->count += 1.0f;

			if (lum > bestlum)
			{
				bestlum = lum;
				bestx = x;
				besty = y;
				bestcolor[0] = r;
				bestcolor[1] = g;
				bestcolor[2] = b;
			}
		}
	}

	Sky_StoreBrightestTexel (bestx, besty, width, height, bestcolor);
}

// Scans one RGBA skybox face, accumulating the globally brightest texel. axis is
// the Sky_DrawSkyBox axis, which drives the st_to_vec direction mapping.
static void Sky_ScanSkyBoxFace (const byte *data, int width, int height, int axis, qboolean *found, float *bestlum, vec3_t bestdir, vec3_t bestcolor)
{
	for (int y = 0; y < height; y++)
	{
		for (int x = 0; x < width; x++)
		{
			const byte *px = data + (size_t)(y * width + x) * 4;
			const float r = px[0] / 255.0f;
			const float g = px[1] / 255.0f;
			const float b = px[2] / 255.0f;
			const float lum = Sky_Luminance (r, g, b);

			// Invert Sky_EmitSkyBoxVertex's texcoord mapping (bilerp seam ignored).
			const float s = 2.0f * (x + 0.5f) / width - 1.0f;
			const float t = 1.0f - 2.0f * (y + 0.5f) / height;
			const float bv[3] = {s, t, 1.0f};
			float       dir[3];

			for (int j = 0; j < 3; j++)
			{
				const int k = st_to_vec[axis][j];
				dir[j] = (k < 0) ? -bv[-k - 1] : bv[k - 1];
			}

			const float len = sqrtf (dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
			if (len > 0.0f)
				VectorScale (dir, 1.0f / len, dir);

			const int cx = x * SKY_BRIGHT_CELLS / width;
			const int cy = y * SKY_BRIGHT_CELLS / height;
			sky_bright_cell_t *cell = &sky_bright_skybox_cells[axis][cy][cx];

			cell->luminance += lum;
			cell->direction[0] += dir[0] * lum;
			cell->direction[1] += dir[1] * lum;
			cell->direction[2] += dir[2] * lum;
			cell->color[0] += r * lum;
			cell->color[1] += g * lum;
			cell->color[2] += b * lum;
			cell->count += 1.0f;

			if (*found && lum <= *bestlum)
				continue;

			*found = true;
			*bestlum = lum;
			VectorCopy (dir, bestdir);
			bestcolor[0] = r;
			bestcolor[1] = g;
			bestcolor[2] = b;
		}
	}
}

/*
=============
Sky_GetBrightestPoint

Returns the direction and albedo colour of the brightest spot in the sky that is
currently being drawn (skybox first, then the scrolling 2-layer sky). The 2-layer
sky scrolls, so its direction is recomputed for the current time by inverting
Sky_GetTexCoord's mapping.
==============
*/
static float Sky_BrightThreshold (void)
{
	extern cvar_t rt_sky_godrays_sky_threshold;

	return CVAR_TO_FLOAT (rt_sky_godrays_sky_threshold);
}

static qboolean Sky_QueryBrightSkyBox (vec3_t dir, vec3_t color)
{
	const float threshold = Sky_BrightThreshold ();

	if (threshold <= 0.0f)
		return false;

	float totalLum = 0.0f;
	float sumDir[3] = {0.0f, 0.0f, 0.0f};
	float sumColor[3] = {0.0f, 0.0f, 0.0f};

	for (int face = 0; face < 6; face++)
	{
		for (int cy = 0; cy < SKY_BRIGHT_CELLS; cy++)
		{
			for (int cx = 0; cx < SKY_BRIGHT_CELLS; cx++)
			{
				const sky_bright_cell_t *cell = &sky_bright_skybox_cells[face][cy][cx];

				if (cell->count <= 0.0f || cell->luminance / cell->count < threshold)
					continue;

				totalLum += cell->luminance;
				sumDir[0] += cell->direction[0];
				sumDir[1] += cell->direction[1];
				sumDir[2] += cell->direction[2];
				sumColor[0] += cell->color[0];
				sumColor[1] += cell->color[1];
				sumColor[2] += cell->color[2];
			}
		}
	}

	if (totalLum <= 0.0f)
		return false;

	VectorCopy (sumDir, dir);
	VectorNormalize (dir);
	VectorScale (sumColor, 1.0f / totalLum, color);

	return true;
}

static qboolean Sky_QueryBright2Layer (float time, vec3_t dir, vec3_t color)
{
	const float threshold = Sky_BrightThreshold ();

	if (threshold <= 0.0f)
		return false;

	float totalLum = 0.0f;
	float sumDir[3] = {0.0f, 0.0f, 0.0f};
	float sumColor[3] = {0.0f, 0.0f, 0.0f};

	float scroll = time * 8.0f;
	scroll -= (int)scroll & ~127;

	for (int cy = 0; cy < SKY_BRIGHT_CELLS; cy++)
	{
		for (int cx = 0; cx < SKY_BRIGHT_CELLS; cx++)
		{
			const sky_bright_layer_cell_t *cell = &sky_bright_2layer_cells[cy][cx];

			if (cell->count <= 0.0f || cell->luminance / cell->count < threshold)
				continue;

			const float u = (cell->uv[0] / cell->luminance) * (128.0f / sky_brightest_width) - scroll;
			const float v = (cell->uv[1] / cell->luminance) * (128.0f / sky_brightest_height) - scroll;

			const float A = 6.0f * 63.0f;
			const float r2 = u * u + v * v;
			const float denom = sqrtf (A * A + 8.0f * r2);
			float       cellDir[3];

			cellDir[0] = u * (3.0f / denom);
			cellDir[1] = v * (3.0f / denom);
			cellDir[2] = (A * A - r2 > 0.0f) ? sqrtf (A * A - r2) / denom : 0.0f;

			VectorNormalize (cellDir);

			totalLum += cell->luminance;
			sumDir[0] += cellDir[0] * cell->luminance;
			sumDir[1] += cellDir[1] * cell->luminance;
			sumDir[2] += cellDir[2] * cell->luminance;
			sumColor[0] += cell->color[0];
			sumColor[1] += cell->color[1];
			sumColor[2] += cell->color[2];
		}
	}

	if (totalLum <= 0.0f)
		return false;

	VectorCopy (sumDir, dir);
	VectorNormalize (dir);
	VectorScale (sumColor, 1.0f / totalLum, color);

	return true;
}

qboolean Sky_GetBrightestPoint (float time, vec3_t dir, vec3_t color)
{
	if (skybox_name[0] && sky_brightest_skybox_valid)
	{
		if (Sky_QueryBrightSkyBox (dir, color))
			return true;

		VectorCopy (sky_brightest_skybox_direction, dir);
		VectorCopy (sky_brightest_skybox_color, color);
		return true;
	}

	if (!sky_brightest_2layer_valid)
		return false;

	if (Sky_QueryBright2Layer (time, dir, color))
		return true;

	VectorCopy (sky_brightest_2layer_color, color);

	// The solid layer drifts at 8 texels/sec (Sky_DrawFaceQuad uses speed 8 for
	// it) and Sky_GetTexCoord wraps the scroll to [0,128) with its hardcoded 128
	// texture period. Recompute where the brightest texel has scrolled to, then
	// invert Sky_GetTexCoord's flattened-sphere mapping to a unit direction.
	float scroll = time * 8.0f;
	scroll -= (int)scroll & ~127;

	const float u = sky_brightest_texel_x * (128.0f / sky_brightest_width) - scroll;
	const float v = sky_brightest_texel_y * (128.0f / sky_brightest_height) - scroll;

	const float A = 6.0f * 63.0f;
	const float r2 = u * u + v * v;
	const float denom = sqrtf (A * A + 8.0f * r2);

	dir[0] = u * (3.0f / denom);
	dir[1] = v * (3.0f / denom);
	dir[2] = (A * A - r2 > 0.0f) ? sqrtf (A * A - r2) / denom : 0.0f;

	VectorNormalize (dir);

	return true;
}

/*
=============
Sky_LoadTexture

A sky texture is 256*128, with the left side being a masked overlay
==============
*/
void Sky_LoadTexture (qmodel_t *mod, texture_t *mt, int tex_index)
{
	char     texturename[64];
	char     rtname[64];
	char     mapname[64];
	unsigned x, y, p, r, g, b, count, halfwidth, *rgba;
	byte    *src, *front_data, *back_data;

	if (mt->width != 256 || mt->height != 128)
	{
		Con_Warning ("Sky texture %s is %d x %d, expected 256 x 128\n", mt->name, mt->width, mt->height);
		if (mt->width < 2 || mt->height < 1)
			return;
	}

	COM_StripExtension (mod->name, mapname, sizeof (mapname));

	halfwidth = mt->width / 2;
	back_data = (byte *)Mem_Alloc (halfwidth * mt->height * 2);
	front_data = back_data + halfwidth * mt->height;
	src = (byte *)(mt + 1);

	// extract back layer and upload
	for (y = 0; y < mt->height; y++)
		memcpy (back_data + y * halfwidth, src + halfwidth + y * mt->width, halfwidth);

	q_snprintf (texturename, sizeof (texturename), "%s:%s_back", mod->name, mt->name);
	q_snprintf (rtname, sizeof (rtname), "%s/%s_back", mapname, mt->name);
	solidskytexture = TexMgr_LoadImage (rtname, mod, texturename, halfwidth, mt->height, SRC_INDEXED, back_data, "", (src_offset_t)back_data, TEXPREF_NONE);

	Sky_FindBrightestIndexed (back_data, halfwidth, mt->height);

	// extract front layer and upload
	r = g = b = count = 0;
	for (y = 0; y < mt->height; src += mt->width, front_data += halfwidth, y++)
	{
		for (x = 0; x < halfwidth; x++)
		{
			p = src[x];
			if (p == 0)
				p = 255;
			else
			{
				rgba = &d_8to24table[p];
				r += ((byte *)rgba)[0];
				g += ((byte *)rgba)[1];
				b += ((byte *)rgba)[2];
				count++;
			}
			front_data[x] = p;
		}
	}

	front_data = back_data + halfwidth * mt->height;
	q_snprintf (texturename, sizeof (texturename), "%s:%s_front", mod->name, mt->name);
	q_snprintf (rtname, sizeof (rtname), "%s/%s_front", mapname, mt->name);

	// This is horrible but it matches the non-threaded behavior. Does this even make sense?
	SDL_LockMutex (load_skytexture_mutex);
	if (tex_index > max_skytexture_index)
	{
		max_skytexture_index = tex_index;
		if (alphaskytexture)
			TexMgr_FreeTexture (alphaskytexture);
		alphaskytexture = TexMgr_LoadImage (texturename, mod, texturename, halfwidth, mt->height, SRC_INDEXED, front_data, "", (src_offset_t)front_data, TEXPREF_ALPHA);

		// calculate r_fastsky color based on average of all opaque foreground colors
		skyflatcolor[0] = (float)r / (count * 255);
		skyflatcolor[1] = (float)g / (count * 255);
		skyflatcolor[2] = (float)b / (count * 255);
	}
	SDL_UnlockMutex (load_skytexture_mutex);

	Mem_Free (back_data);
}

/*
=============
Sky_LoadTextureQ64

Quake64 sky textures are 32*64
==============
*/
void Sky_LoadTextureQ64 (qmodel_t *mod, texture_t *mt, int tex_index)
{
	char     texturename[64];
	char     rtname[64];
	char     mapname[64];
	unsigned i, p, r, g, b, count, halfheight, *rgba;
	byte    *front, *back, *front_rgba;

	if (mt->width != 32 || mt->height != 64)
	{
		Con_DWarning ("Q64 sky texture %s is %d x %d, expected 32 x 64\n", mt->name, mt->width, mt->height);
		if (mt->width < 1 || mt->height < 2)
			return;
	}

	COM_StripExtension (mod->name, mapname, sizeof (mapname));

	// pointers to both layer textures
	halfheight = mt->height / 2;
	front = (byte *)(mt + 1);
	back = (byte *)(mt + 1) + mt->width * halfheight;
	front_rgba = (byte *)Mem_Alloc (4 * mt->width * halfheight);

	// Normal indexed texture for the back layer
	q_snprintf (texturename, sizeof (texturename), "%s:%s_back", mod->name, mt->name);
	q_snprintf (rtname, sizeof (rtname), "%s/%s_back", mapname, mt->name);
	solidskytexture = TexMgr_LoadImage (texturename, mod, texturename, mt->width, halfheight, SRC_INDEXED, back, "", (src_offset_t)back, TEXPREF_NONE);

	Sky_FindBrightestIndexed (back, mt->width, halfheight);

	// front layer, convert to RGBA and upload
	p = r = g = b = count = 0;

	for (i = mt->width * halfheight; i != 0; i--)
	{
		rgba = &d_8to24table[*front++];

		// RGB
		front_rgba[p++] = ((byte *)rgba)[0];
		front_rgba[p++] = ((byte *)rgba)[1];
		front_rgba[p++] = ((byte *)rgba)[2];
		// Alpha
		front_rgba[p++] = 128; // this look ok to me!

		// Fast sky
		r += ((byte *)rgba)[0];
		g += ((byte *)rgba)[1];
		b += ((byte *)rgba)[2];
		count++;
	}

	q_snprintf (texturename, sizeof (texturename), "%s:%s_front", mod->name, mt->name);
	q_snprintf (rtname, sizeof (rtname), "%s/%s_front", mapname, mt->name);

    // This is horrible but it matches the non-threaded behavior. Does this even make sense?
	SDL_LockMutex (load_skytexture_mutex);
	if (tex_index > max_skytexture_index)
	{
		max_skytexture_index = tex_index;
		if (alphaskytexture)
			TexMgr_FreeTexture (alphaskytexture);

		alphaskytexture = TexMgr_LoadImage (texturename, mod, texturename, mt->width, halfheight, SRC_RGBA, front_rgba, "", (src_offset_t)front_rgba, TEXPREF_ALPHA);
		// calculate r_fastsky color based on average of all opaque foreground colors
		skyflatcolor[0] = (float)r / (count * 255);
		skyflatcolor[1] = (float)g / (count * 255);
		skyflatcolor[2] = (float)b / (count * 255);
	}
	SDL_UnlockMutex (load_skytexture_mutex);

	Mem_Free (front_rgba);
}

/*
==================
Sky_LoadSkyBox
==================
*/
const char *suf[6] = {"rt", "bk", "lf", "ft", "up", "dn"};
void        Sky_LoadSkyBox (const char *name)
{
	int      i, width, height;
	char     filename[MAX_OSPATH];
	byte    *data;
	qboolean nonefound = true;
	qboolean skybox_found = false;
	float    skybox_bestlum = -1.0f;
	vec3_t   skybox_bestdir = {0, 0, 1};
	vec3_t   skybox_bestcolor = {1, 1, 1};

	if (strcmp (skybox_name, name) == 0)
		return; // no change

	// purge old textures
	for (i = 0; i < 6; i++)
	{
		if (skybox_textures[i] && skybox_textures[i] != notexture)
			TexMgr_FreeTexture (skybox_textures[i]);
		skybox_textures[i] = NULL;
	}

	memset (sky_bright_skybox_cells, 0, sizeof (sky_bright_skybox_cells));

	// turn off skybox if sky is set to ""
	if (name[0] == 0)
	{
		skybox_name[0] = 0;
		sky_brightest_skybox_valid = false;
		return;
	}

	// load textures
	for (i = 0; i < 6; i++)
	{
		q_snprintf (filename, sizeof (filename), "gfx/env/%s%s", name, suf[i]);
		data = Image_LoadImage (filename, &width, &height);
		if (data)
		{
			skybox_textures[i] = TexMgr_LoadImage (filename, cl.worldmodel, filename, width, height, SRC_RGBA, data, filename, 0, TEXPREF_NONE);
			nonefound = false;

			// skytexorder maps the stored face index to the axis whose st_to_vec
			// basis describes the face orientation; it is its own inverse here
			// (faces 1 and 2 are swapped).
			const int axis = (i == 1) ? 2 : (i == 2) ? 1 : i;
			Sky_ScanSkyBoxFace (data, width, height, axis, &skybox_found, &skybox_bestlum, skybox_bestdir, skybox_bestcolor);

			Mem_Free (data);
		}
		else
		{
			Con_Printf ("Couldn't load %s\n", filename);
			skybox_textures[i] = notexture;
		}
	}

	if (nonefound) // go back to scrolling sky if skybox is totally missing
	{
		for (i = 0; i < 6; i++)
		{
			if (skybox_textures[i] && skybox_textures[i] != notexture)
				TexMgr_FreeTexture (skybox_textures[i]);
			skybox_textures[i] = NULL;
		}
		skybox_name[0] = 0;
		sky_brightest_skybox_valid = false;
		return;
	}

	sky_brightest_skybox_valid = true;
	VectorCopy (skybox_bestdir, sky_brightest_skybox_direction);
	VectorCopy (skybox_bestcolor, sky_brightest_skybox_color);

	q_strlcpy (skybox_name, name, sizeof (skybox_name));
}

/*
=================
Sky_ClearAll

Called on map unload/game change to avoid keeping pointers to freed data
=================
*/
void Sky_ClearAll (void)
{
	int i;

	skybox_name[0] = 0;
	for (i = 0; i < 6; i++)
		skybox_textures[i] = NULL;
	solidskytexture = NULL;
	alphaskytexture = NULL;
	max_skytexture_index = -1;
	sky_brightest_2layer_valid = false;
	sky_brightest_skybox_valid = false;
}

/*
=================
Sky_NewMap
=================
*/
void Sky_NewMap (void)
{
	char        key[128], value[4096];
	const char *data;

	skyfog = r_skyfog.value;

	//
	// read worldspawn (this is so ugly, and shouldn't it be done on the server?)
	//
	data = cl.worldmodel->entities;
	if (!data)
		return; // FIXME: how could this possibly ever happen? -- if there's no
	// worldspawn then the sever wouldn't send the loadmap message to the client

	data = COM_Parse (data);
	if (!data)               // should never happen
		return;              // error
	if (com_token[0] != '{') // should never happen
		return;              // error
	while (1)
	{
		data = COM_Parse (data);
		if (!data)
			return; // error
		if (com_token[0] == '}')
			break; // end of worldspawn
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

		if (!strcmp ("sky", key))
			Sky_LoadSkyBox (value);

		if (!strcmp ("skyfog", key))
			skyfog = atof (value);

#if 1                                      // also accept non-standard keys
		else if (!strcmp ("skyname", key)) // half-life
			Sky_LoadSkyBox (value);
		else if (!strcmp ("qlsky", key)) // quake lives
			Sky_LoadSkyBox (value);
#endif
	}
}

/*
=================
Sky_SkyCommand_f
=================
*/
void Sky_SkyCommand_f (void)
{
	switch (Cmd_Argc ())
	{
	case 1:
		Con_Printf ("\"sky\" is \"%s\"\n", skybox_name);
		break;
	case 2:
		Sky_LoadSkyBox (Cmd_Argv (1));
		break;
	default:
		Con_Printf ("usage: sky <skyname>\n");
	}
}

/*
====================
R_SetSkyfog_f -- ericw
====================
*/
static void R_SetSkyfog_f (cvar_t *var)
{
	// clear any skyfog setting from worldspawn
	skyfog = var->value;
}

/*
=============
Sky_Init
=============
*/
void Sky_Init (void)
{
	int i;

	Cvar_RegisterVariable (&r_fastsky);
	Cvar_RegisterVariable (&r_sky_quality);
	Cvar_RegisterVariable (&r_skyalpha);
	Cvar_RegisterVariable (&r_skyfog);
	Cvar_SetCallback (&r_skyfog, R_SetSkyfog_f);

	Cmd_AddCommand ("sky", Sky_SkyCommand_f);

	skybox_name[0] = 0;
	for (i = 0; i < 6; i++)
		skybox_textures[i] = NULL;

	load_skytexture_mutex = SDL_CreateMutex ();
}

//==============================================================================
//
//  PROCESS SKY SURFS
//
//==============================================================================

#if RT_SKY_CULLING

/*
=================
Sky_ProjectPoly

update sky bounds
=================
*/
void Sky_ProjectPoly (int nump, vec3_t vecs)
{
	int    i, j;
	vec3_t v, av;
	float  s, t, dv;
	int    axis;
	float *vp;

	// decide which face it maps to
	VectorCopy (vec3_origin, v);
	for (i = 0, vp = vecs; i < nump; i++, vp += 3)
	{
		VectorAdd (vp, v, v);
	}
	av[0] = fabs (v[0]);
	av[1] = fabs (v[1]);
	av[2] = fabs (v[2]);
	if (av[0] > av[1] && av[0] > av[2])
	{
		if (v[0] < 0)
			axis = 1;
		else
			axis = 0;
	}
	else if (av[1] > av[2] && av[1] > av[0])
	{
		if (v[1] < 0)
			axis = 3;
		else
			axis = 2;
	}
	else
	{
		if (v[2] < 0)
			axis = 5;
		else
			axis = 4;
	}

	// project new texture coords
	for (i = 0; i < nump; i++, vecs += 3)
	{
		j = vec_to_st[axis][2];
		if (j > 0)
			dv = vecs[j - 1];
		else
			dv = -vecs[-j - 1];

		j = vec_to_st[axis][0];
		if (j < 0)
			s = -vecs[-j - 1] / dv;
		else
			s = vecs[j - 1] / dv;
		j = vec_to_st[axis][1];
		if (j < 0)
			t = -vecs[-j - 1] / dv;
		else
			t = vecs[j - 1] / dv;

		if (s < skymins[0][axis])
			skymins[0][axis] = s;
		if (t < skymins[1][axis])
			skymins[1][axis] = t;
		if (s > skymaxs[0][axis])
			skymaxs[0][axis] = s;
		if (t > skymaxs[1][axis])
			skymaxs[1][axis] = t;
	}
}

/*
=================
Sky_ClipPoly
=================
*/
void Sky_ClipPoly (int nump, vec3_t vecs, int stage)
{
	float   *norm;
	float   *v;
	qboolean front, back;
	float    d, e;
	float    dists[MAX_CLIP_VERTS];
	int      sides[MAX_CLIP_VERTS];
	vec3_t   newv[2][MAX_CLIP_VERTS];
	int      newc[2];
	int      i, j;

	if (nump > MAX_CLIP_VERTS - 2)
		Sys_Error ("Sky_ClipPoly: MAX_CLIP_VERTS");
	if (stage == 6) // fully clipped
	{
		Sky_ProjectPoly (nump, vecs);
		return;
	}

	front = back = false;
	norm = skyclip[stage];
	for (i = 0, v = vecs; i < nump; i++, v += 3)
	{
		d = DotProduct (v, norm);
		if (d > ON_EPSILON)
		{
			front = true;
			sides[i] = SIDE_FRONT;
		}
		else if (d < ON_EPSILON)
		{
			back = true;
			sides[i] = SIDE_BACK;
		}
		else
			sides[i] = SIDE_ON;
		dists[i] = d;
	}

	if (!front || !back)
	{ // not clipped
		Sky_ClipPoly (nump, vecs, stage + 1);
		return;
	}

	// clip it
	sides[i] = sides[0];
	dists[i] = dists[0];
	VectorCopy (vecs, (vecs + (i * 3)));
	newc[0] = newc[1] = 0;

	for (i = 0, v = vecs; i < nump; i++, v += 3)
	{
		switch (sides[i])
		{
		case SIDE_FRONT:
			VectorCopy (v, newv[0][newc[0]]);
			newc[0]++;
			break;
		case SIDE_BACK:
			VectorCopy (v, newv[1][newc[1]]);
			newc[1]++;
			break;
		case SIDE_ON:
			VectorCopy (v, newv[0][newc[0]]);
			newc[0]++;
			VectorCopy (v, newv[1][newc[1]]);
			newc[1]++;
			break;
		}

		if (sides[i] == SIDE_ON || sides[i + 1] == SIDE_ON || sides[i + 1] == sides[i])
			continue;

		d = dists[i] / (dists[i] - dists[i + 1]);
		for (j = 0; j < 3; j++)
		{
			e = v[j] + d * (v[j + 3] - v[j]);
			newv[0][newc[0]][j] = e;
			newv[1][newc[1]][j] = e;
		}
		newc[0]++;
		newc[1]++;
	}

	// continue
	Sky_ClipPoly (newc[0], newv[0][0], stage + 1);
	Sky_ClipPoly (newc[1], newv[1][0], stage + 1);
}

#endif // RT_SKY_CULLING

static void RT_GetSkyTintColor (float color[3])
{
    extern cvar_t rt_sky_brightness, rt_brightness;
    extern cvar_t rt_materials_only;

	if (CVAR_TO_BOOL (rt_materials_only))
	{
		color[0] = color[1] = color[2] = 0.0f;
		return;
	}

	const float mult = RT_SKY_RADIANCE_SCALE * CVAR_TO_FLOAT (rt_sky_brightness) * CVAR_TO_FLOAT (rt_brightness);
	RT_GetSkyColor (color);
	VectorScale (color, mult, color);
}

static uint64_t sky_batch_uniqueid;

static void Sky_FlushPolyBatch (cb_context_t *cbx, float color[3])
{
	if (cbx->batch_verts_count == 0 || cbx->batch_indices_count == 0)
		return;

	const static QrTransform tr = RT_TRANSFORM_IDENTITY;

	QrGeometryUploadInfo info = {
		.uniqueID = sky_batch_uniqueid,
		.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT,
		.geomType = QR_GEOMETRY_TYPE_DYNAMIC,
		.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
		.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_SKY,
		.vertexCount = (uint32_t)cbx->batch_verts_count,
		.pVertices = cbx->batch_verts,
		.indexCount = (uint32_t)cbx->batch_indices_count,
		.pIndices = cbx->batch_indices,
		.layerColors = {{color[0], color[1], color[2], 1.0f}},
		.layerBlendingTypes = {QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE},
		.geomMaterial = {QR_NO_MATERIAL},
		.defaultRoughness = CVAR_TO_FLOAT (rt_brush_rough),
		.defaultMetallicity = CVAR_TO_FLOAT (rt_brush_metal),
		.defaultEmission = 0,
		.transform = tr,
	};

	QrResult r = qrUploadGeometry (vulkan_globals.instance, &info);
	QR_CHECK (r);

	// Mirror world sky polygons into the raster overlay depth buffer so overlays behind sky
	// cannot bleed through pixels where RT primary rays report far-plane depth (1.0) for FSR/DLSS.
	QrRasterizedGeometryUploadInfo depth_info = {
		.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT,
		.vertexCount = (uint32_t)cbx->batch_verts_count,
		.pVertices = cbx->batch_verts,
		.indexCount = (uint32_t)cbx->batch_indices_count,
		.pIndices = cbx->batch_indices,
		.transform = tr,
		.color = {{1.0f, 1.0f, 1.0f, 1.0f}},
		.texCoordScale = {1.0f, 1.0f},
		.texCoordOffset = {0.0f, 0.0f},
		.material = QR_NO_MATERIAL,
		.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
		                 QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE |
		                 QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY,
		.blendFuncSrc = 0,
		.blendFuncDst = 0,
	};

	r = qrUploadRasterizedGeometry (vulkan_globals.instance, &depth_info, NULL, NULL);
	QR_CHECK (r);

	if (RT_Bench_Active () && info.geomType == QR_GEOMETRY_TYPE_DYNAMIC)
	{
		RT_Bench_AddChurn (RT_CHURN_SKY_BATCHES, 1u);
		RT_Bench_AddChurn (RT_CHURN_SKY_VERTS, info.vertexCount);
	}

	cbx->batch_verts_count = 0;
	cbx->batch_indices_count = 0;
}

static void Sky_AppendPoly (cb_context_t *cbx, glpoly_t *p, float color[3], uint64_t uniqueid)
{
	const int numverts = p->numverts;

	if (numverts == 0)
		return;

	const int numindices = RT_GetFanIndexCount (numverts);

	if (numverts > MAX_BATCH_VERTS || numindices > MAX_BATCH_INDICES)
		return;

	if (cbx->batch_verts_count + numverts > MAX_BATCH_VERTS ||
		cbx->batch_indices_count + numindices > MAX_BATCH_INDICES)
	{
		Sky_FlushPolyBatch (cbx, color);
	}

	QrVertex    *dst = &cbx->batch_verts[cbx->batch_verts_count];
	const float *v = p->verts[0];

	for (int i = 0; i < numverts; ++i, v += VERTEXSIZE)
	{
		dst[i] = (QrVertex){0};
		dst[i].position[0] = v[0];
		dst[i].position[1] = v[1];
		dst[i].position[2] = v[2];
		dst[i].texCoord[0] = v[3];
		dst[i].texCoord[1] = v[4];
		dst[i].packedColor = RT_PACKED_COLOR_WHITE;
	}

	RT_WriteFanIndices (cbx->batch_verts_count, numverts, &cbx->batch_indices[cbx->batch_indices_count]);

	cbx->batch_verts_count += numverts;
	cbx->batch_indices_count += numindices;
	sky_batch_uniqueid = uniqueid;
}

/*
================
Sky_ProcessPoly
================
*/
static void Sky_ProcessPoly (cb_context_t *cbx, glpoly_t *p, float color[3], uint64_t uniqueid)
{
	const static QrTransform tr = RT_TRANSFORM_IDENTITY;

	// draw it
	DrawGLPoly (cbx, uniqueid, p, color, 1.0f, &tr, NULL, DRAW_GL_POLY_TYPE_SKY);
	Atomic_IncrementUInt32 (&rs_brushpasses);

#if RT_SKY_CULLING
	int    i;
	vec3_t verts[MAX_CLIP_VERTS];
	float *poly_vert;

	// update sky bounds
	if (!CVAR_TO_BOOL(r_fastsky))
	{
		for (i = 0; i < p->numverts; i++)
		{
			poly_vert = &p->verts[0][0] + (i * VERTEXSIZE);
			VectorSubtract (poly_vert, r_origin, verts[i]);
		}
		Sky_ClipPoly (p->numverts, verts[0], 0);
	}
#endif // RT_SKY_CULLING
}

/*
================
Sky_ProcessTextureChains -- handles sky polys in world model
================
*/
void Sky_ProcessTextureChains (cb_context_t *cbx, float color[3])
{
	int         i;
	msurface_t *s;
	texture_t  *t;

	if (!r_drawworld_cheatsafe)
		return;

	cbx->batch_verts_count = 0;
	cbx->batch_indices_count = 0;

	for (i = 0; i < cl.worldmodel->numtextures; i++)
	{
		t = cl.worldmodel->textures[i];

		if (!t || !t->texturechains[chain_world] || !(t->texturechains[chain_world]->flags & SURF_DRAWSKY))
			continue;

		for (s = t->texturechains[chain_world]; s; s = s->texturechains[chain_world])
		{
			Sky_AppendPoly (cbx, s->polys, color, RT_GetBrushSurfUniqueId (ENT_UNIQUEID_WORLD, cl.worldmodel, s, 0));
			Atomic_IncrementUInt32 (&rs_brushpasses);
		}
	}

	Sky_FlushPolyBatch (cbx, color);
}

/*
================
Sky_DrawSkySurface
================
*/
static void Sky_DrawSkySurface (cb_context_t *cbx, float color[3], int entuniqueid, entity_t *e, qmodel_t *model, msurface_t *s, qboolean rotated, vec3_t forward, vec3_t right, vec3_t up)
{
	// copy the polygon and translate manually, since Sky_ProcessPoly needs it to be in world space
	glpoly_t *p;
	TEMP_ALLOC (glpoly_t, p, s->polys->numverts);
	p->numverts = s->polys->numverts;
	for (int k = 0; k < p->numverts; k++)
	{
		if (rotated)
		{
			p->verts[k][0] = e->origin[0] + s->polys->verts[k][0] * forward[0] - s->polys->verts[k][1] * right[0] + s->polys->verts[k][2] * up[0];
			p->verts[k][1] = e->origin[1] + s->polys->verts[k][0] * forward[1] - s->polys->verts[k][1] * right[1] + s->polys->verts[k][2] * up[1];
			p->verts[k][2] = e->origin[2] + s->polys->verts[k][0] * forward[2] - s->polys->verts[k][1] * right[2] + s->polys->verts[k][2] * up[2];
		}
		else
		{
			float *s_poly_vert = &s->polys->verts[0][0] + (k * VERTEXSIZE);
			float *poly_vert = &p->verts[0][0] + (k * VERTEXSIZE);
			VectorAdd (s_poly_vert, e->origin, poly_vert);
		}
	}

	Sky_ProcessPoly (cbx, p, color, RT_GetBrushSurfUniqueId (entuniqueid, model, s, 0));
	TEMP_FREE (p);
}

/*
================
Sky_ProcessEntities -- handles sky polys on brush models
================
*/
void Sky_ProcessEntities (cb_context_t *cbx, float color[3])
{
	entity_t   *e;
	msurface_t *s;
	int         i, j;
	float       dot;
	qboolean    rotated;
	vec3_t      temp, forward, right, up;
	vec3_t      modelorg;

	if (!r_drawentities.value)
		return;

	int        num_sky_edicts = 0;
	entity_t **sky_edicts = RT_GetSkyBrushEdicts (&num_sky_edicts);

	for (i = 0; i < num_sky_edicts; i++)
	{
		e = sky_edicts[i];

		if (e->model->type != mod_brush)
			continue;

		if (!(e->model->used_specials & SURF_DRAWSKY))
			continue;

		if (CVAR_TO_BOOL (rt_enable_pvs))
		{
		    if (R_CullModelForEntity (e))
			    continue;
		}

		if (e->alpha == ENTALPHA_ZERO)
			continue;

		VectorSubtract (r_refdef.vieworg, e->origin, modelorg);
		if (e->angles[0] || e->angles[1] || e->angles[2])
		{
			rotated = true;
			AngleVectors (e->angles, forward, right, up);
			VectorCopy (modelorg, temp);
			modelorg[0] = DotProduct (temp, forward);
			modelorg[1] = -DotProduct (temp, right);
			modelorg[2] = DotProduct (temp, up);
		}
		else
			rotated = false;

		s = &e->model->surfaces[e->model->firstmodelsurface];

		for (j = 0; j < e->model->nummodelsurfaces; j++, s++)
		{
			if (s->flags & SURF_DRAWSKY)
			{
				dot = DotProduct (modelorg, s->plane->normal) - s->plane->dist;
				if (((s->flags & SURF_PLANEBACK) && (dot < -BACKFACE_EPSILON)) || (!(s->flags & SURF_PLANEBACK) && (dot > BACKFACE_EPSILON)))
				{
					Sky_DrawSkySurface (cbx, color, RT_GetEntityUniqueId (e), e, e->model, s, rotated, forward, right, up);
				}
			}
		}
	}
}

//==============================================================================
//
//  RENDER SKYBOX
//
//==============================================================================

/*
==============
Sky_EmitSkyBoxVertex
==============
*/
void Sky_EmitSkyBoxVertex (QrVertex *vertex, float s, float t, int axis)
{
	vec3_t v, b;
	int    j, k;
	float  w, h;

	b[0] = s * gl_farclip.value / sqrt (3.0);
	b[1] = t * gl_farclip.value / sqrt (3.0);
	b[2] = gl_farclip.value / sqrt (3.0);

	for (j = 0; j < 3; j++)
	{
		k = st_to_vec[axis][j];
		if (k < 0)
			v[j] = -b[-k - 1];
		else
			v[j] = b[k - 1];
		v[j] += r_origin[j];
	}

	// convert from range [-1,1] to [0,1]
	s = (s + 1) * 0.5;
	t = (t + 1) * 0.5;

	// avoid bilerp seam
	w = skybox_textures[skytexorder[axis]]->width;
	h = skybox_textures[skytexorder[axis]]->height;
	s = s * (w - 1) / w + 0.5 / w;
	t = t * (h - 1) / h + 0.5 / h;

	t = 1.0 - t;

	vertex->position[0] = v[0];
	vertex->position[1] = v[1];
	vertex->position[2] = v[2];

	vertex->texCoord[0] = s;
	vertex->texCoord[1] = t;

	vertex->packedColor = RT_PACKED_COLOR_WHITE;
}

/*
==============
Sky_DrawSkyBox

FIXME: eliminate cracks by adding an extra vert on tjuncs
==============
*/
void Sky_DrawSkyBox (cb_context_t *cbx, const float skyTint[3])
{
	int i;

	for (i = 0; i < 6; i++)
	{
#if RT_SKY_CULLING
		if (skymins[0][i] >= skymaxs[0][i] || skymins[1][i] >= skymaxs[1][i])
			continue;
#endif

		gltexture_t *texture = skybox_textures[skytexorder[i]];

		QrVertex vertices[4] = {0};

#if RT_SKY_CULLING
    #if 1 // FIXME: this is to avoid tjunctions until i can do it the right way
		skymins[0][i] = -1;
		skymins[1][i] = -1;
		skymaxs[0][i] = 1;
		skymaxs[1][i] = 1;
    #endif
		Sky_EmitSkyBoxVertex (vertices + 0, skymins[0][i], skymins[1][i], i);
		Sky_EmitSkyBoxVertex (vertices + 1, skymins[0][i], skymaxs[1][i], i);
		Sky_EmitSkyBoxVertex (vertices + 2, skymaxs[0][i], skymaxs[1][i], i);
		Sky_EmitSkyBoxVertex (vertices + 3, skymaxs[0][i], skymins[1][i], i);
#else
		float skymins[] = {-1, -1};
		float skymaxs[] = { 1,  1};
		Sky_EmitSkyBoxVertex (vertices + 0, skymins[0], skymins[1], i);
		Sky_EmitSkyBoxVertex (vertices + 1, skymins[0], skymaxs[1], i);
		Sky_EmitSkyBoxVertex (vertices + 2, skymaxs[0], skymaxs[1], i);
		Sky_EmitSkyBoxVertex (vertices + 3, skymaxs[0], skymins[1], i);
#endif

		QrRasterizedGeometryUploadInfo info = {
			.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY,
			.vertexCount = countof (vertices),
			.pVertices = vertices,
			.indexCount = RT_GetFanIndexCount (countof (vertices)),
			.pIndices = RT_GetFanIndices (countof (vertices)),
			.transform = RT_TRANSFORM_IDENTITY,
			.color = {skyTint[0], skyTint[1], skyTint[2], 1.0f},
			.material = texture ? texture->rtmaterial : QR_NO_MATERIAL,
			.pipelineState = 0,
			.blendFuncSrc = 0,
			.blendFuncDst = 0,
		};

		QrResult r = qrUploadRasterizedGeometry (vulkan_globals.instance, &info, NULL, NULL);
		QR_CHECK (r);

		Atomic_IncrementUInt32 (&rs_skypolys);
		Atomic_IncrementUInt32 (&rs_skypasses);
	}
}

//==============================================================================
//
//  RENDER CLOUDS
//
//==============================================================================

/*
==============
Sky_SetBoxVert
==============
*/
void Sky_SetBoxVert (float s, float t, int axis, vec3_t v)
{
	vec3_t b;
	int    j, k;

	b[0] = s * gl_farclip.value / sqrt (3.0);
	b[1] = t * gl_farclip.value / sqrt (3.0);
	b[2] = gl_farclip.value / sqrt (3.0);

	for (j = 0; j < 3; j++)
	{
		k = st_to_vec[axis][j];
		if (k < 0)
			v[j] = -b[-k - 1];
		else
			v[j] = b[k - 1];
		v[j] += r_origin[j];
	}
}

/*
=============
Sky_GetTexCoord
=============
*/
void Sky_GetTexCoord (const vec3_t v, float speed, float *s, float *t)
{
	vec3_t dir;
	float  length, scroll;

	VectorSubtract (v, r_origin, dir);
	dir[2] *= 3; // flatten the sphere

	length = dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2];
	length = sqrtf (length);
	length = 6 * 63 / length;

	scroll = (float)cl.time * speed;
	scroll -= (int)scroll & ~127;

	*s = (scroll + dir[0] * length) * (1.0f / 128);
	*t = (scroll + dir[1] * length) * (1.0f / 128);
}

/*
==============
Sky_DrawFace
==============
*/

static void Sky_EnsureBatchVertexCapacity (rt_skybatch_t *batch, int needed)
{
	if (needed > batch->verts_allocated)
	{
		batch->verts_allocated = needed;
		batch->verts = Mem_Realloc (batch->verts, sizeof (QrVertex) * (size_t)batch->verts_allocated);
	}
}

void Sky_DrawFace (cb_context_t *cbx, int axis, float alpha, const float skyTint[3])
{
	(void)cbx;

	vec3_t verts[4];
	vec3_t up, right, temp, temp2;

	Sky_SetBoxVert (-1.0, -1.0, axis, verts[0]);
	Sky_SetBoxVert (-1.0, 1.0, axis, verts[1]);
	Sky_SetBoxVert (1.0, 1.0, axis, verts[2]);
	Sky_SetBoxVert (1.0, -1.0, axis, verts[3]);

	VectorSubtract (verts[2], verts[3], up);
	VectorSubtract (verts[2], verts[1], right);

	const int      di = q_max ((int)r_sky_quality.value, 1);
	const int      dj = (axis < 4) ? di * 2 : di; // subdivide vertically more than horizontally on skybox sides
	const float    qi = 1.0f / (float)di;
	const float    qj = 1.0f / (float)dj;
	const uint32_t vert_count = RT_SkyGridVertexCount (di, dj);
	const uint32_t index_count = RT_SkyGridIndexCount (di, dj);
	const uint32_t quad_count = (uint32_t)(di * dj);

	if (rt_sky_grid_di != di || rt_sky_grid_dj != dj || !rt_sky_grid_indices)
	{
		if (index_count > rt_sky_grid_index_cap)
		{
			rt_sky_grid_indices = Mem_Realloc (rt_sky_grid_indices, sizeof (uint32_t) * (size_t)index_count);
			rt_sky_grid_index_cap = index_count;
		}
		RT_SkyBuildGridIndices (di, dj, rt_sky_grid_indices);
		rt_sky_grid_di = di;
		rt_sky_grid_dj = dj;
	}

	Sky_EnsureBatchVertexCapacity (&rt_skybatch_solid, (int)vert_count);
	Sky_EnsureBatchVertexCapacity (&rt_skybatch_alpha, (int)vert_count);
	rt_skybatch_solid.verts_count = (int)vert_count;
	rt_skybatch_alpha.verts_count = (int)vert_count;

	const uint32_t packedTint = RT_PackColorToUint32_FromFloat01 (skyTint[0], skyTint[1], skyTint[2], 1.0f);
	float          scroll_solid = (float)cl.time * 8.0f;
	float          scroll_alpha = (float)cl.time * 16.0f;
	scroll_solid -= (int)scroll_solid & ~127;
	scroll_alpha -= (int)scroll_alpha & ~127;

	uint32_t idx = 0u;
	for (int i = 0; i <= di; i++)
	{
		VectorScale (right, qi * (float)i, temp);
		for (int j = 0; j <= dj; j++, idx++)
		{
			vec3_t pos, dir;
			VectorScale (up, qj * (float)j, temp2);
			VectorAdd (temp, temp2, dir);
			VectorAdd (verts[0], dir, pos);

			VectorSubtract (pos, r_origin, dir);
			dir[2] *= 3.0f; // flatten the sphere

			const float len_sq = dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2];
			const float length = 6.0f * 63.0f / sqrtf (len_sq);
			const float dx = dir[0] * length;
			const float dy = dir[1] * length;

			rt_skybatch_solid.verts[idx] = (QrVertex){
				.position = {pos[0], pos[1], pos[2]},
				.texCoord = {(scroll_solid + dx) * (1.0f / 128.0f), (scroll_solid + dy) * (1.0f / 128.0f)},
				.packedColor = packedTint,
			};
			rt_skybatch_alpha.verts[idx] = (QrVertex){
				.position = {pos[0], pos[1], pos[2]},
				.texCoord = {(scroll_alpha + dx) * (1.0f / 128.0f), (scroll_alpha + dy) * (1.0f / 128.0f)},
				.packedColor = packedTint,
			};
		}
	}

	Atomic_AddUInt32 (&rs_skypolys, quad_count);
	Atomic_AddUInt32 (&rs_skypasses, quad_count);

	for (int alphalayer = 0; alphalayer <= 1; alphalayer++)
	{
		gltexture_t *texture = alphalayer ? alphaskytexture : solidskytexture;

		QrRasterizedGeometryUploadInfo info = {
			.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY,
			.vertexCount = vert_count,
			.pVertices = alphalayer ? rt_skybatch_alpha.verts : rt_skybatch_solid.verts,
			.indexCount = index_count,
			.pIndices = rt_sky_grid_indices,
			.transform = RT_TRANSFORM_IDENTITY,
			.color = {1.0f, 1.0f, 1.0f, alpha},
			.material = texture ? texture->rtmaterial : QR_NO_MATERIAL,
			.pipelineState = alphalayer ? QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE : 0,
			.blendFuncSrc = alphalayer ? QR_BLEND_FACTOR_SRC_ALPHA : 0,
			.blendFuncDst = alphalayer ? QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : 0,
		};

		QrResult r = qrUploadRasterizedGeometry (vulkan_globals.instance, &info, NULL, NULL);
		QR_CHECK (r);
	}

	rt_skybatch_solid.verts_count = 0;
	rt_skybatch_alpha.verts_count = 0;
}

/*
==============
Sky_DrawSkyLayers

draws the old-style scrolling cloud layers
==============
*/
void Sky_DrawSkyLayers (cb_context_t *cbx, const float skyTint[3])
{
	int i;
	if (!solidskytexture || !alphaskytexture)
		return;

	for (i = 0; i < 6; i++)
		//if (skymins[0][i] < skymaxs[0][i] && skymins[1][i] < skymaxs[1][i])
			Sky_DrawFace (cbx, i, r_skyalpha.value, skyTint);
}

/*
==============
Sky_DrawSky

called once per frame before drawing anything else
==============
*/
void Sky_DrawSky (cb_context_t *cbx)
{
	if (r_lightmap_cheatsafe)
		return;

	R_BeginDebugUtilsLabel (cbx, "Sky");

#if 0
	const qboolean slow_sky = !CVAR_TO_BOOL (r_fastsky) && !(Fog_GetDensity () > 0 && skyfog >= 1);
#else
	const qboolean slow_sky = !CVAR_TO_BOOL (r_fastsky);
#endif
	//
	// reset sky bounds
	//
#if RT_SKY_CULLING
	for (int i = 0; i < 6; i++)
	{
		skymins[0][i] = skymins[1][i] = FLT_MAX;
		skymaxs[0][i] = skymaxs[1][i] = -FLT_MAX;
	}
#endif

	//
	// process world and bmodels: draw flat-shaded sky surfs, and update skybounds
	//
	Fog_DisableGFog (cbx);

	float color[4];
	if (Fog_Enabled () && Fog_GetDensity () > 0)
		Fog_GetColor (color);
	else
		memcpy (color, skyflatcolor, 3 * sizeof (float));

	float skyTint[3];
	RT_GetSkyTintColor (skyTint);
	color[0] *= skyTint[0];
	color[1] *= skyTint[1];
	color[2] *= skyTint[2];

	Sky_ProcessTextureChains (cbx, color);
	Sky_ProcessEntities (cbx, color);

	//
	// render slow sky: cloud layers or skybox
	//
	if (slow_sky)
	{
#if 0
		float fog_density = (Fog_GetDensity () > 0) ? skyfog : 0.0f;
		float fog_color[4];
		Fog_GetColor (fog_color);
		float fog_values[4] = {CLAMP (0.0f, fog_color[0], 1.0f), CLAMP (0.0f, fog_color[1], 1.0f), CLAMP (0.0f, fog_color[2], 1.0f), fog_density};
#endif

		if (skybox_name[0])
			Sky_DrawSkyBox (cbx, skyTint);
		else
			Sky_DrawSkyLayers (cbx, skyTint);
	}

	Fog_EnableGFog (cbx);

	R_EndDebugUtilsLabel (cbx);
}
