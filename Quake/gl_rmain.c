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
// r_main.c

#include "quakedef.h"
#include "tasks.h"
#include "atomics.h"
#include "rt_lights.h"
#include "rt_distortions.h"
#include "rt_effects.h"
#include "r_pinned_nails.h"
#include "qr_physics.h"
#include "rt_render_ownership.h"

// The GUI task depends on this task when tasks are on (see gl_screen.c).
task_handle_t rt_gui_draw_done_task = INVALID_TASK_HANDLE;
#include "photocam.h"
#include "observer.h"

int r_visframecount; // bumped when going to a new PVS
int r_framecount;    // used for dlight push checking
atomic_uint32_t rt_require_static_submit;
atomic_uint32_t rt_require_world_light_recollect;

mplane_t frustum[4];

QrMediaType rt_cameramedia = QR_MEDIA_TYPE_VACUUM;
qboolean    rt_lavaeffects = false;

// johnfitz -- rendering statistics
atomic_uint32_t rs_brushpolys, rs_aliaspolys, rs_skypolys, rs_particles;
atomic_uint32_t rs_covered_surfaces, rs_covered_models, rs_covered_emissive_us;
atomic_uint32_t rs_brushpasses, rs_aliaspasses, rs_skypasses;
float           rt_world_draw_ms;

//
// view origin
//
vec3_t vup;
vec3_t vpn;
vec3_t vright;
vec3_t r_origin;
qboolean r_vieworg_valid;

float r_fovx, r_fovy; // johnfitz -- rendering fov may be different becuase of r_waterwarp

//
// screen size info
//
refdef_t r_refdef;

mleaf_t *r_viewleaf, *r_oldviewleaf;

int d_lightstylevalue[256]; // 8.8 fraction of base light value

cvar_t r_drawentities = {"r_drawentities", "1", CVAR_NONE};
cvar_t r_drawviewmodel = {"r_drawviewmodel", "1", CVAR_ARCHIVE};
cvar_t r_speeds = {"r_speeds", "0", CVAR_NONE};
cvar_t r_pos = {"r_pos", "0", CVAR_NONE};
cvar_t r_fullbright = {"r_fullbright", "0", CVAR_NONE};
cvar_t r_lightmap = {"r_lightmap", "0", CVAR_NONE};
cvar_t r_wateralpha = {"r_wateralpha", "1", CVAR_ARCHIVE};
#if defined(USE_SIMD)
cvar_t r_simd = {"r_simd", "1", CVAR_ARCHIVE};
#endif

cvar_t gl_nocolors = {"gl_nocolors", "0", CVAR_NONE};

// johnfitz -- new cvars
cvar_t r_flatlightstyles = {"r_flatlightstyles", "0", CVAR_NONE};
cvar_t r_lerplightstyles = {"r_lerplightstyles", "1", CVAR_ARCHIVE}; // 0=off; 1=skip abrupt transitions; 2=always lerp
cvar_t gl_fullbrights = {"gl_fullbrights", "1", CVAR_ARCHIVE};
cvar_t gl_farclip = {"gl_farclip", "16384", CVAR_ARCHIVE};
cvar_t r_oldskyleaf = {"r_oldskyleaf", "0", CVAR_NONE};
cvar_t r_drawworld = {"r_drawworld", "1", CVAR_NONE};
cvar_t r_showtris = {"r_showtris", "0", CVAR_NONE};
cvar_t r_showbboxes = {"r_showbboxes", "0", CVAR_NONE};
cvar_t r_lerpmodels = {"r_lerpmodels", "1", CVAR_NONE};
cvar_t r_lerpmove = {"r_lerpmove", "1", CVAR_NONE};
cvar_t r_nolerp_list = {
	"r_nolerp_list",
	"progs/flame.mdl,progs/flame2.mdl,progs/braztall.mdl,progs/brazshrt.mdl,progs/longtrch.mdl,progs/flame_pyre.mdl,progs/v_saw.mdl,progs/"
	"v_xfist.mdl,progs/h2stuff/newfire.mdl",
	CVAR_NONE};

// johnfitz

cvar_t gl_zfix = {"gl_zfix", "1", CVAR_ARCHIVE}; // QuakeSpasm z-fighting fix

cvar_t r_lavaalpha = {"r_lavaalpha", "0", CVAR_NONE};
cvar_t r_telealpha = {"r_telealpha", "0", CVAR_NONE};
cvar_t r_slimealpha = {"r_slimealpha", "0", CVAR_NONE};

float map_wateralpha, map_lavaalpha, map_telealpha, map_slimealpha;
float map_fallbackalpha;

qboolean r_drawworld_cheatsafe, r_fullbright_cheatsafe, r_lightmap_cheatsafe; // johnfitz

cvar_t r_gpulightmapupdate = {"r_gpulightmapupdate", "0", CVAR_NONE};

extern cvar_t rt_dlight_intensity;
extern cvar_t rt_dlight_radius;
extern cvar_t rt_flashlight;
extern cvar_t rt_sky_sun;
extern cvar_t rt_sky_sun_pitch;
extern cvar_t rt_sky_sun_yaw;
extern cvar_t rt_physical_sun;
extern cvar_t rt_physical_sky;
extern cvar_t rt_sky_time_enable;
extern cvar_t rt_sky_moon;
extern cvar_t rt_sky_moon_phase;
extern cvar_t rt_materials_only;
extern cvar_t rt_particle_proxy_gate;
extern cvar_t rt_glass_particles;
extern cvar_t rt_viewm_scale;

/*
=================
R_CullBox -- johnfitz -- replaced with new function from lordhavoc

Returns true if the box is completely outside the frustum
=================
*/
qboolean R_CullBox (vec3_t emins, vec3_t emaxs)
{
	int       i;
	mplane_t *p;
	byte      signbits;
	float     vec[3];
	for (i = 0; i < 4; i++)
	{
		p = frustum + i;
		signbits = p->signbits;
		vec[0] = ((signbits % 2) < 1) ? emaxs[0] : emins[0];
		vec[1] = ((signbits % 4) < 2) ? emaxs[1] : emins[1];
		vec[2] = ((signbits % 8) < 4) ? emaxs[2] : emins[2];
		if (p->normal[0] * vec[0] + p->normal[1] * vec[1] + p->normal[2] * vec[2] < p->dist)
			return true;
	}
	return false;
}
/*
===============
R_CullModelForEntity -- johnfitz -- uses correct bounds based on rotation
===============
*/
qboolean R_CullModelForEntity (entity_t *e)
{
	vec3_t mins, maxs;

	if (cl.entities != NULL && e > cl.entities && e < cl.entities + cl.max_edicts)
	{
		float rag_org[3];
		if (QR_Ragdoll_GetWorldOrigin ((int)(e - cl.entities), e->model, rag_org))
		{
			for (int k = 0; k < 3; k++)
			{
				mins[k] = rag_org[k] - 128.0f;
				maxs[k] = rag_org[k] + 128.0f;
			}
			return R_CullBox (mins, maxs);
		}
	}

	if (e->angles[0] || e->angles[2]) // pitch or roll
	{
		VectorAdd (e->origin, e->model->rmins, mins);
		VectorAdd (e->origin, e->model->rmaxs, maxs);
	}
	else if (e->angles[1]) // yaw
	{
		VectorAdd (e->origin, e->model->ymins, mins);
		VectorAdd (e->origin, e->model->ymaxs, maxs);
	}
	else // no rotation
	{
		VectorAdd (e->origin, e->model->mins, mins);
		VectorAdd (e->origin, e->model->maxs, maxs);
	}

	return R_CullBox (mins, maxs);
}

/*
===============
R_RotateForEntity -- johnfitz -- modified to take origin and angles instead of pointer to entity
===============
*/
#define DEG2RAD(a) ((a)*M_PI_DIV_180)
void R_RotateForEntity (float matrix[16], vec3_t origin, vec3_t angles)
{
	float translation_matrix[16];
	TranslationMatrix (translation_matrix, origin[0], origin[1], origin[2]);
	MatrixMultiply (matrix, translation_matrix);

	float rotation_matrix[16];
	RotationMatrix (rotation_matrix, DEG2RAD (angles[1]), 0, 0, 1);
	MatrixMultiply (matrix, rotation_matrix);
	RotationMatrix (rotation_matrix, DEG2RAD (-angles[0]), 0, 1, 0);
	MatrixMultiply (matrix, rotation_matrix);
	RotationMatrix (rotation_matrix, DEG2RAD (angles[2]), 1, 0, 0);
	MatrixMultiply (matrix, rotation_matrix);
}

//==============================================================================
//
// SETUP FRAME
//
//==============================================================================

int SignbitsForPlane (mplane_t *out)
{
	int bits, j;

	// for fast box on planeside test

	bits = 0;
	for (j = 0; j < 3; j++)
	{
		if (out->normal[j] < 0)
			bits |= 1 << j;
	}
	return bits;
}

/*
===============
TurnVector -- johnfitz

turn forward towards side on the plane defined by forward and side
if angle = 90, the result will be equal to side
assumes side and forward are perpendicular, and normalized
to turn away from side, use a negative angle
===============
*/
#define DEG2RAD(a) ((a)*M_PI_DIV_180)
void TurnVector (vec3_t out, const vec3_t forward, const vec3_t side, float angle)
{
	float scale_forward, scale_side;

	scale_forward = cos (DEG2RAD (angle));
	scale_side = sin (DEG2RAD (angle));

	out[0] = scale_forward * forward[0] + scale_side * side[0];
	out[1] = scale_forward * forward[1] + scale_side * side[1];
	out[2] = scale_forward * forward[2] + scale_side * side[2];
}

/*
===============
R_SetFrustum -- johnfitz -- rewritten
===============
*/
void R_SetFrustum (float fovx, float fovy)
{
	int i;

	TurnVector (frustum[0].normal, vpn, vright, fovx / 2 - 90); // right plane
	TurnVector (frustum[1].normal, vpn, vright, 90 - fovx / 2); // left plane
	TurnVector (frustum[2].normal, vpn, vup, 90 - fovy / 2);    // bottom plane
	TurnVector (frustum[3].normal, vpn, vup, fovy / 2 - 90);    // top plane

	for (i = 0; i < 4; i++)
	{
		frustum[i].type = PLANE_ANYZ;
		frustum[i].dist = DotProduct (r_origin, frustum[i].normal); // FIXME: shouldn't this always be zero?
		frustum[i].signbits = SignbitsForPlane (&frustum[i]);
	}
}

#define NEARCLIP 4
float GL_GetCameraNear (float radfovx, float radfovy)
{
	const float w = 1.0f / tanf (radfovx * 0.5f);
	const float h = 1.0f / tanf (radfovy * 0.5f);

    // reduce near clip distance at high FOV's to avoid seeing through walls
    const float d = 12.f * q_min (w, h);

    // The weapon is drawn smaller and closer by rt_viewm_scale, and the near clip
    // distance is where "closer" ends: the weapon keeps its picture on screen only if
    // the clip comes along with it, by the same factor.
    const float viewmscale = CVAR_TO_FLOAT (rt_viewm_scale) > 0 ? CVAR_TO_FLOAT (rt_viewm_scale) : 1.0f;
    const float min_near = q_max (1.0f * viewmscale, 0.25f);
    const float max_near = q_max (min_near, NEARCLIP * viewmscale);

    return CLAMP (min_near, d * viewmscale, max_near);
}

float GL_GetCameraFar (void)
{
	return gl_farclip.value;
}

#define INVERSE_ZDEPTH 0

/*
=============
GL_FrustumMatrix
=============
*/
static void GL_FrustumMatrix (float matrix[16], float radfovx, float radfovy)
{
	const float w = 1.0f / tanf (radfovx * 0.5f);
	const float h = 1.0f / tanf (radfovy * 0.5f);

	const float n = GL_GetCameraNear (radfovx, radfovy);
	const float f = GL_GetCameraFar ();

	memset (matrix, 0, 16 * sizeof (float));

	// First column
	matrix[0 * 4 + 0] = w;

	// Second column
	matrix[1 * 4 + 1] = -h;

#if INVERSE_ZDEPTH
	// Third column
	matrix[2 * 4 + 2] = n / (f - n);
	matrix[2 * 4 + 3] = -1.0f;

	// Fourth column
	matrix[3 * 4 + 2] = (f * n) / (f - n);
#else
	// Third column
	matrix[2 * 4 + 2] = f / (n - f);
	matrix[2 * 4 + 3] = -1.0f;

	// Fourth column
	matrix[3 * 4 + 2] = (f * n) / (n - f);
#endif
}

/*
=============
R_SetupMatrices
=============
*/
static void R_SetupMatrices ()
{
	// Projection matrix
	GL_FrustumMatrix (vulkan_globals.projection_matrix, DEG2RAD (r_fovx), DEG2RAD (r_fovy));

	// View matrix
	float rotation_matrix[16];
	RotationMatrix (vulkan_globals.view_matrix, -M_PI / 2.0f, 1.0f, 0.0f, 0.0f);
	RotationMatrix (rotation_matrix, M_PI / 2.0f, 0.0f, 0.0f, 1.0f);
	MatrixMultiply (vulkan_globals.view_matrix, rotation_matrix);
	RotationMatrix (rotation_matrix, DEG2RAD (-r_refdef.viewangles[2]), 1.0f, 0.0f, 0.0f);
	MatrixMultiply (vulkan_globals.view_matrix, rotation_matrix);
	RotationMatrix (rotation_matrix, DEG2RAD (-r_refdef.viewangles[0]), 0.0f, 1.0f, 0.0f);
	MatrixMultiply (vulkan_globals.view_matrix, rotation_matrix);
	RotationMatrix (rotation_matrix, DEG2RAD (-r_refdef.viewangles[1]), 0.0f, 0.0f, 1.0f);
	MatrixMultiply (vulkan_globals.view_matrix, rotation_matrix);

	float translation_matrix[16];
	TranslationMatrix (translation_matrix, -r_refdef.vieworg[0], -r_refdef.vieworg[1], -r_refdef.vieworg[2]);
	MatrixMultiply (vulkan_globals.view_matrix, translation_matrix);

	// View projection matrix
	memcpy (vulkan_globals.view_projection_matrix, vulkan_globals.projection_matrix, 16 * sizeof (float));
	MatrixMultiply (vulkan_globals.view_projection_matrix, vulkan_globals.view_matrix);
}

/*
=============
R_SetupContext
=============
*/
static void R_SetupContext (cb_context_t *cbx)
{
	GL_Viewport (
		cbx, glx + r_refdef.vrect.x, gly + glheight - r_refdef.vrect.y - r_refdef.vrect.height, r_refdef.vrect.width, r_refdef.vrect.height, 0.0f, 1.0f);
}

static qboolean RT_ResolveSunLightState (float sun_gain, vec3_t upload_dir, vec3_t color)
{
	vec3_t to_sun, to_moon;
	float  celestial_rot = 0.0f;
	RT_ComputeCelestialFrame (cl.time, to_sun, to_moon, &celestial_rot);
	const float eff_gain = sun_gain > 0.001f ? sun_gain : 1.0f;

	if (!CVAR_TO_BOOL (rt_sky_time_enable))
	{
		RT_GetSunColor (color);
		VectorScale (color, eff_gain, color);
		VectorScale (to_sun, -1.0f, upload_dir);
		return true;
	}

	vec3_t trans;
	RT_EvalSunGroundTransmittance (to_sun, trans);
	if (trans[0] + trans[1] + trans[2] > 1e-4f)
	{
		RT_GetSunColor (color);
		color[0] *= trans[0] * eff_gain;
		color[1] *= trans[1] * eff_gain;
		color[2] *= trans[2] * eff_gain;
		VectorScale (to_sun, -1.0f, upload_dir);
		return true;
	}

	if (to_moon[2] > 0.0f && CVAR_TO_FLOAT (rt_sky_moon) > 0.001f)
	{
		const float phase = CVAR_TO_FLOAT (rt_sky_moon_phase);
		const float phase_scale = phase >= 0.0f
			? (0.18f + 0.82f * CLAMP (0.0f, phase, 1.0f))
			: 0.7f;
		const float moon_scale = eff_gain * 0.006f * q_max (0.0f, CVAR_TO_FLOAT (rt_sky_moon)) *
		                         phase_scale * q_min (1.0f, to_moon[2] * 5.0f);
		RT_GetMoonColor (color);
		VectorScale (color, moon_scale, color);
		VectorScale (to_moon, -1.0f, upload_dir);
		return true;
	}

	return false;
}

static void RT_UploadSunLight (void)
{
	const qboolean time_sun = CVAR_TO_BOOL (rt_physical_sky) && CVAR_TO_BOOL (rt_sky_time_enable);
	if (CVAR_TO_BOOL (rt_materials_only) || (!CVAR_TO_BOOL (rt_physical_sun) && !time_sun))
	{
		return;
	}

	const float sun_gain = CVAR_TO_FLOAT (rt_sky_sun);
	if (sun_gain > 0.001f || time_sun)
	{
		vec3_t upload_dir, color;
		if (!RT_ResolveSunLightState (sun_gain, upload_dir, color))
		{
			return;
		}

		// The sun is a light source like every other one, so it needs the same
		// radiometric fixup the world and dlight sources get. Without it its 0..1
		// colour reached the shading orders of magnitude below them, which is
		// why rt_sky_sun only did anything from ~10^4 up.
		RT_FIXUP_LIGHT_INTENSITY (color, true);
		// A sun emits from no area and covers the whole sky, so it takes that
		// fixup at a fraction of its strength (RT_SUN_LIGHT_INTENSITY_SCALE) --
		// otherwise rt_sky_sun 1 overdrives the scene. The god rays read this colour,
		// so they follow the sun too, including the fraction.
		VectorScale (color, RT_SUN_LIGHT_INTENSITY_SCALE, color);

		// Reserve a distinct uniqueID above flashlight (+0) and custom lights
		// (+1 .. +RT_CUSTOM_LIGHTS_MAX) so Custom Light #0 cannot shadow the sun.
		QrDirectionalLightUploadInfo info = {
			.uniqueID = (uint64_t)UINT32_MAX + 2 + RT_CUSTOM_LIGHTS_MAX,
			.color = {color[0], color[1], color[2]},
			.direction = {upload_dir[0], upload_dir[1], upload_dir[2]},
			.angularDiameterDegrees = 0.05f,
		};

		QrResult r = qrUploadDirectionalLight (vulkan_globals.instance, &info);
		QR_CHECK (r);
	}
}

static void RT_FillCustomSphereShafts (QrSphericalLightUploadInfo *info, const rt_custom_light_t *l)
{
	info->lightShafts = l->light_shafts ? 1 : 0;
	info->lightShaftsPower = q_max (0.0f, l->light_shafts_power);
	info->lightShaftsDistance = q_max (0.0f, l->light_shafts_distance);
	info->lightShaftsFalloff = q_max (0.01f, l->light_shafts_falloff);
}

static void RT_FillCustomSpotShafts (QrSpotLightUploadInfo *spot, const rt_custom_light_t *l)
{
	spot->lightShafts = l->light_shafts ? 1 : 0;
	spot->lightShaftsPower = q_max (0.0f, l->light_shafts_power);
	spot->lightShaftsDistance = q_max (0.0f, l->light_shafts_distance);
	spot->lightShaftsFalloff = q_max (0.01f, l->light_shafts_falloff);
}

static void RT_UploadAllDlights ()
{
	if (CVAR_TO_BOOL (rt_materials_only))
	{
		return;
	}

	if (RT_AllowFakeLights ())
	{
	for (int i = 0; i < MAX_DLIGHTS; i++)
	{
		const dlight_t *l = &cl_dlights[i];

		if (l->die < cl.time || !l->radius)
		{
			continue;
		}

		if (l->key > 0 && l->key < cl.num_entities)
		{
			entity_t *src = &cl.entities[l->key];
			if (src->model && (src->model->flags & MF_RT_LUMA))
			{
				continue;
			}
		}

		/* A legacy dlight belongs to the entity that asked for it (a lava ball, a
		   monster): its model names the emitter a lights.yaml entry may override. */
		const char *light_name = NULL;

		if (l->key > 0 && l->key < cl.num_entities && cl.entities[l->key].model)
			light_name = cl.entities[l->key].model->name;

		rt_emitter_light_t light;

		memset (&light, 0, sizeof (light));
		light.name = light_name ? light_name : "";
		light.uniqueID = (uint64_t)i;
		light.kind = RT_LIGHT_KIND_DLIGHT;
		VectorCopy (l->origin, light.position);
		VectorCopy (l->color, light.color);
		light.intensity = CVAR_TO_FLOAT (rt_dlight_intensity);
		light.radius = CVAR_TO_FLOAT (rt_dlight_radius);
		light.style = -1;

		RT_LIGHT_Emit (&light);
	}
	}

	// The lights the light editor authored (its Custom tab). Their file is read
	// once at world load and they do not move on their own, so the renderer keeps
	// their slots: its light lists change only when the editor moves or edits one.
	{
		int                custom_count = 0;
		rt_custom_light_t *custom = RT_CustomLights (&custom_count);

		for (int i = 0; i < custom_count; i++)
		{
			const rt_custom_light_t *l = &custom[i];
			float                    intensity = q_max (0.0f, l->intensity);

			if (!RT_LightBudgetTake (1))
			{
				continue;
			}
			vec3_t                   position, color;
			uint64_t                 uid = (uint64_t)UINT32_MAX + 1 + (uint64_t)i;

			VectorCopy (l->origin, position);
			if (l->has_offset)
			{
				position[0] += l->offset[0];
				position[1] += l->offset[1];
				position[2] += l->offset[2];
			}

			VectorCopy (l->color, color);
			if (l->style > 0 && l->style < RT_CUSTOM_STYLE_COUNT)
				intensity *= CLAMP (0.0f, (float)d_lightstylevalue[l->style] / 256.0f, 1.0f);
			VectorScale (color, intensity, color);
			RT_FIXUP_LIGHT_INTENSITY (color, true);
			RT_KeepPointLightColor (color);

			QrSphericalLightUploadInfo info = {
				.uniqueID = uid,
				.color = {color[0], color[1], color[2]},
				.position = {position[0], position[1], position[2]},
				.radius = METRIC_TO_QUAKEUNIT (l->radius),
			};
			RT_FillCustomSphereShafts (&info, l);

			if (l->spot && (l->dir[0] != 0.0f || l->dir[1] != 0.0f || l->dir[2] != 0.0f))
			{
				vec3_t direction;
				float  angleInner, angleOuter;

				VectorCopy (l->dir, direction);
				VectorNormalize (direction);
				angleInner = DEG2RAD (q_min (l->angle_inner, l->angle_outer));
				angleOuter = DEG2RAD (q_max (l->angle_inner, l->angle_outer));

				QrSpotLightUploadInfo spot = {
					.uniqueID = info.uniqueID,
					.color = {info.color.data[0], info.color.data[1], info.color.data[2]},
					.position = {info.position.data[0], info.position.data[1], info.position.data[2]},
					.direction = {direction[0], direction[1], direction[2]},
					.radius = info.radius,
					.angleOuter = angleOuter,
					.angleInner = angleInner,
				};
				RT_FillCustomSpotShafts (&spot, l);

				QrResult r = qrUploadSpotLight (vulkan_globals.instance, &spot);
				QR_CHECK (r);
			}
			else
			{
				QrResult r = qrUploadSphericalLight (vulkan_globals.instance, &info);
				QR_CHECK (r);
			}
		}
	}

	if (CVAR_TO_FLOAT (rt_flashlight) > 0.1f && RT_LightBudgetTake (1))
	{
		vec3_t pos;
		VectorCopy (r_origin, pos);
		VectorMA (pos, METRIC_TO_QUAKEUNIT (-0.3f), vup, pos);
		VectorMA (pos, METRIC_TO_QUAKEUNIT (-0.4f), vright, pos);

		vec3_t color;
		RT_INIT_DEFAULT_LIGHT_COLOR (color);
		VectorScale (color, CVAR_TO_FLOAT (rt_flashlight), color);
		RT_FIXUP_LIGHT_INTENSITY (color, true);

		QrSpotLightUploadInfo info = {
			.uniqueID = (uint64_t)UINT32_MAX + 0,
			.color = {color[0], color[1], color[2]},
			.position = {pos[0], pos[1], pos[2]},
			.direction = {vpn[0], vpn[1], vpn[2]},
			.radius = METRIC_TO_QUAKEUNIT (0.1f),
			.angleOuter = DEG2RAD (30),
			.angleInner = 0,
		};

		QrResult r = qrUploadSpotLight (vulkan_globals.instance, &info);
		QR_CHECK (r);
	}

	RT_UploadSunLight ();
}

static void R_UpdateLiquidPulse (int contents, qboolean forced)
{
	const float liquid_target = (!forced &&
	                             (contents == CONTENTS_WATER || contents == CONTENTS_LAVA || contents == CONTENTS_SLIME))
	                                ? 1.0f
	                                : 0.0f;
	const float liquid_rate = (liquid_target > rt_ef_liquid_pulse) ? 0.15f : 0.25f;
	rt_ef_liquid_pulse += (liquid_target - rt_ef_liquid_pulse) * (float)CLAMP (0.0, host_frametime / (double)liquid_rate, 1.0);
}

static void R_CheckDeathScreenBlood (int contents, qboolean forced)
{
	static int prev_alive_health = 0;

	if (cls.signon != SIGNONS)
	{
		prev_alive_health = 0;
		return;
	}

	const qboolean drops_frozen = cl.paused || PhotoCam_Frozen () || Observer_Frozen ();
	const qboolean submerged = (!forced && (contents == CONTENTS_WATER || contents == CONTENTS_SLIME));
	if (!drops_frozen && prev_alive_health > 0 && cl.stats[STAT_HEALTH] <= 0 && !submerged)
	{
		RT_TriggerDeathBloodDrops ();
	}
	prev_alive_health = cl.stats[STAT_HEALTH];
}

/*
===============
R_SetupViewBeforeMark
===============
*/
void R_SetupViewBeforeMark (void *unused)
{
	double prof_start = RT_Prof_Begin ();

	R_AnimateLight ();

	// build the transformation matrix for the given view angles
	VectorCopy (r_refdef.vieworg, r_origin);
	r_vieworg_valid = true;
	AngleVectors (r_refdef.viewangles, vpn, vright, vup);

	// current viewleaf
	r_oldviewleaf = r_viewleaf;
	r_viewleaf = Mod_PointInLeaf (r_origin, cl.worldmodel);

	V_SetContentsColor (r_viewleaf->contents);
	V_CalcBlend ();

	// johnfitz -- calculate r_fovx and r_fovy here
	r_fovx = r_refdef.fov_x;
	r_fovy = r_refdef.fov_y;

	{
		int		 contents = Mod_PointInLeaf (r_origin, cl.worldmodel)->contents;
		qboolean forced = M_ForcedUnderwater ();
		double	 warp_time = forced ? realtime : cl.time;

		rt_lavaeffects = false;

		if (contents == CONTENTS_WATER || forced)
		{
			rt_cameramedia = QR_MEDIA_TYPE_WATER;
		}
		else if (contents == CONTENTS_LAVA)
		{
			rt_cameramedia = QR_MEDIA_TYPE_WATER;
			rt_lavaeffects = true;
		}
		else if (contents == CONTENTS_SLIME)
		{
			rt_cameramedia = QR_MEDIA_TYPE_ACID;
		}
		else
		{
			rt_cameramedia = QR_MEDIA_TYPE_VACUUM;
		}

		R_UpdateLiquidPulse (contents, forced);
		R_CheckDeathScreenBlood (contents, forced);

		if (rt_cameramedia != QR_MEDIA_TYPE_VACUUM && CVAR_TO_INT32 (r_waterwarp) == 2)
		{
			// variance is a percentage of width, where width = 2 * tan(fov / 2) otherwise the effect is too dramatic at high FOV and too subtle at low FOV.
			// what a mess!
			r_fovx = atan (tan (DEG2RAD (r_refdef.fov_x) / 2) * (0.97 + sin (warp_time * 1.5) * 0.03)) * 2 / M_PI_DIV_180;
			r_fovy = atan (tan (DEG2RAD (r_refdef.fov_y) / 2) * (1.03 - sin (warp_time * 1.5) * 0.03)) * 2 / M_PI_DIV_180;
		}
	}
	// johnfitz

	R_SetFrustum (r_fovx, r_fovy); // johnfitz -- use r_fov* vars
	R_SetupMatrices ();

	// johnfitz -- cheat-protect some draw modes
	r_fullbright_cheatsafe = false;
	r_lightmap_cheatsafe = false;
	r_drawworld_cheatsafe = true;
	if (cl.maxclients == 1)
	{
		if (!r_drawworld.value)
			r_drawworld_cheatsafe = false;
		if (r_lightmap.value)
			r_lightmap_cheatsafe = true;
		else if (r_fullbright.value)
			r_fullbright_cheatsafe = true;
	}
	if (!cl.worldmodel->lightdata)
	{
		r_fullbright_cheatsafe = true;
		r_lightmap_cheatsafe = false;
	}
	// johnfitz

	RT_LightGridReachReset ();

	RT_UploadAllDlights ();

	qrSetParticleProxyGate (vulkan_globals.instance, (uint32_t)rt_particle_proxy_gate.value,
	                        CVAR_TO_BOOL (rt_glass_particles) ? 1u : 0u);

	RT_Prof_End (RT_PROF_SETUP, prof_start);
}

//==============================================================================
//
// RENDER VIEW
//
//==============================================================================

static entity_t     **rt_opaque_edicts = NULL;
static entity_t     **rt_alpha_edicts = NULL;
static entity_t     **rt_sky_brush_edicts = NULL;
static int            rt_partition_edicts_cap = 0;
static int            rt_num_opaque_edicts = 0;
static int            rt_num_alpha_edicts = 0;
static int            rt_num_sky_brush_edicts = 0;
static const void   **rt_partition_dedup_keys = NULL;
static uint32_t      *rt_partition_dedup_stamps = NULL;
static uint32_t       rt_partition_dedup_cap = 0u;
static rt_ptr_dedup_t rt_partition_dedup = {0};
static double         rt_render_view_start_time = 0.0;

#define RT_ENTITY_BATCH_SIZE 16u
#define RT_ALPHA_BATCH_SIZE  8u
static atomic_uint32_t rt_opaque_batch_cursor;
static atomic_uint32_t rt_alpha_batch_cursor;

static cb_context_t *R_GetWorkerCbContext (int *out_worker_idx)
{
	int worker_idx = Tasks_WorkerIndex ();
	int count = vulkan_globals.num_worker_cb_contexts;

	if (count < 1)
		count = 1;
	if (worker_idx < 0 || worker_idx >= count)
		worker_idx = 0;

	if (out_worker_idx != NULL)
		*out_worker_idx = worker_idx;

	return &vulkan_globals.worker_cb_contexts[worker_idx];
}

entity_t **RT_GetSkyBrushEdicts (int *out_count)
{
	if (out_count)
		*out_count = rt_num_sky_brush_edicts;
	return rt_sky_brush_edicts;
}

typedef struct rt_partition_counts_s
{
	uint32_t static_alias_cnt;
	uint32_t brush_ent_cnt;
	uint32_t covered_models;
	uint32_t covered_surfaces;
	uint32_t brushpolys;
} rt_partition_counts_t;

static void R_PartitionClassifyEntity (entity_t *e, rt_partition_counts_t *counts)
{
	if (!e || !e->model)
		return;

	if (e->model->type == mod_brush && (e->model->used_specials & SURF_DRAWSKY) && e->alpha != ENTALPHA_ZERO)
		rt_sky_brush_edicts[rt_num_sky_brush_edicts++] = e;

	if (e->eflags & EFLAGS_EXTERIORMODEL)
		return;

	if (e->model->type == mod_alias && RT_StaticAliasCovers (e) && !e->rt_static_alias_emissive)
	{
		counts->static_alias_cnt++;
		return;
	}

	if (e->model->type == mod_brush && RT_StaticBrushOrMovableFastSkipNoEmissive (e))
	{
		const uint32_t num_surfs = (uint32_t)e->model->nummodelsurfaces;
		counts->brush_ent_cnt++;
		counts->covered_models++;
		counts->covered_surfaces += num_surfs;
		counts->brushpolys += num_surfs;
		return;
	}

	if (ENTALPHA_DECODE (e->alpha) < 1.0f)
		rt_alpha_edicts[rt_num_alpha_edicts++] = e;
	else
		rt_opaque_edicts[rt_num_opaque_edicts++] = e;
}

static void R_PartitionVisEdictsTask (void *unused)
{
	(void)unused;

	rt_num_opaque_edicts = 0;
	rt_num_alpha_edicts = 0;
	rt_num_sky_brush_edicts = 0;
	Atomic_StoreUInt32 (&rt_opaque_batch_cursor, 0u);
	Atomic_StoreUInt32 (&rt_alpha_batch_cursor, 0u);

	R_AdvanceAliasEntityLerp (&cl.viewent);

	if (!r_drawentities.value)
		return;

	RT_PtrDedupReset (&rt_partition_dedup);

	const int             count = q_min (cl_numvisedicts, rt_partition_edicts_cap);
	rt_partition_counts_t counts = {0};

	for (int i = 0; i < count; i++)
	{
		entity_t *ent = cl_visedicts[i];
		if (!ent || !ent->model)
			continue;
		if (!RT_PtrDedupTryInsert (&rt_partition_dedup, ent))
			continue;
		if (ent->model->type == mod_alias)
			R_AdvanceAliasEntityLerp (ent);
		R_PartitionClassifyEntity (ent, &counts);
	}

	if (counts.brushpolys != 0)
		Atomic_AddUInt32 (&rs_brushpolys, counts.brushpolys);
	if (counts.covered_surfaces != 0)
		Atomic_AddUInt32 (&rs_covered_surfaces, counts.covered_surfaces);
	if (counts.covered_models != 0)
		Atomic_AddUInt32 (&rs_covered_models, counts.covered_models);

	if (RT_Bench_Active ())
	{
		if (counts.static_alias_cnt)
			RT_Bench_AddChurn (RT_CHURN_STATIC_ALIAS, counts.static_alias_cnt);
		if (counts.brush_ent_cnt)
			RT_Bench_AddChurn (RT_CHURN_BRUSH_ENTS, counts.brush_ent_cnt);
	}
}

typedef struct rt_draw_list_counts_s
{
	uint32_t static_alias_cnt;
	uint32_t brush_ent_cnt;
	uint32_t sprite_ent_cnt;
} rt_draw_list_counts_t;

static void R_DrawOneEntityFromList (
	cb_context_t *cbx, qboolean alphapass, int chain, entity_t *currententity, rt_draw_list_counts_t *counts)
{
	if ((ENTALPHA_DECODE (currententity->alpha) < 1 && !alphapass) ||
	    (ENTALPHA_DECODE (currententity->alpha) == 1 && alphapass))
		return;

	if ((currententity->eflags & EFLAGS_EXTERIORMODEL) || !currententity->model)
		return;

	const int    entuniqueid = RT_GetEntityUniqueId (currententity);
	const double prof_entity = RT_Prof_Begin ();

	switch (currententity->model->type)
	{
	case mod_alias:
		{
			qboolean keep_light = false;
			if (RT_Effects_ShouldHideEntity (currententity, &keep_light))
			{
				if (keep_light && currententity->rt_static_alias_emissive)
					RT_StaticAliasEmitLights (currententity, entuniqueid);
				return;
			}
		}
		if (RT_StaticAliasCovers (currententity))
		{
			counts->static_alias_cnt++;
			if (currententity->rt_static_alias_emissive)
				RT_StaticAliasEmitLights (currententity, entuniqueid);
			return;
		}
		R_DrawAliasModel (cbx, currententity, entuniqueid);
		RT_Prof_End (RT_PROF_ENTS_ALIAS, prof_entity);
		break;
	case mod_brush:
		counts->brush_ent_cnt++;
		R_DrawBrushModel (cbx, currententity, chain, entuniqueid);
		RT_Prof_End (RT_PROF_ENTS_BRUSH, prof_entity);
		break;
	case mod_sprite:
		counts->sprite_ent_cnt++;
		R_DrawSpriteModel (cbx, currententity, entuniqueid);
		RT_Prof_End (RT_PROF_ENTS_SPRITE, prof_entity);
		break;
	default:
		break;
	}
}

/*
=============
R_DrawEntitiesOnList
=============
*/
static void R_DrawEntitiesFromList (
	cb_context_t *cbx, qboolean alphapass, int chain, entity_t **list, int startedict, int endedict, int step)
{
	if (!r_drawentities.value)
		return;

	rt_draw_list_counts_t counts = {0};

	R_BeginDebugUtilsLabel (cbx, alphapass ? "Entities Alpha Pass" : "Entities");
	R_SpriteBatchBegin ();
	for (int i = startedict; i < endedict; i += step)
		R_DrawOneEntityFromList (cbx, alphapass, chain, list[i], &counts);
	R_SpriteBatchFlush ();

	if (RT_Bench_Active ())
	{
		if (counts.static_alias_cnt)
			RT_Bench_AddChurn (RT_CHURN_STATIC_ALIAS, counts.static_alias_cnt);
		if (counts.brush_ent_cnt)
			RT_Bench_AddChurn (RT_CHURN_BRUSH_ENTS, counts.brush_ent_cnt);
		if (counts.sprite_ent_cnt)
			RT_Bench_AddChurn (RT_CHURN_SPRITE_ENTS, counts.sprite_ent_cnt);
	}
	R_EndDebugUtilsLabel (cbx);
}

void R_DrawEntitiesOnList (cb_context_t *cbx, qboolean alphapass, int chain, int startedict, int endedict) // johnfitz -- added parameter
{
	R_DrawEntitiesFromList (cbx, alphapass, chain, cl_visedicts, startedict, endedict, 1);
}

/*
=============
R_DrawViewModel -- johnfitz -- gutted
=============
*/
void R_DrawViewModel (cb_context_t *cbx)
{
	if (!r_drawentities.value || chase_active.value || PhotoCam_Active () || Observer_Active () || !r_drawviewmodel.value)
		return;

	if (cl.stats[STAT_HEALTH] <= 0)
		return;

	entity_t *currententity = &cl.viewent;
	if (!currententity->model)
		return;

	// johnfitz -- this fixes a crash
	if (currententity->model->type != mod_alias)
		return;
	// johnfitz

	R_BeginDebugUtilsLabel (cbx, "View Model");

	// hack the depth range to prevent view model from poking into walls
	GL_Viewport (
		cbx, glx + r_refdef.vrect.x, gly + glheight - r_refdef.vrect.y - r_refdef.vrect.height, r_refdef.vrect.width, r_refdef.vrect.height, 0.7f, 1.0f);

	R_DrawAliasModel (cbx, currententity, ENT_UNIQUEID_VIEWMODEL);

	GL_Viewport (
		cbx, glx + r_refdef.vrect.x, gly + glheight - r_refdef.vrect.y - r_refdef.vrect.height, r_refdef.vrect.width, r_refdef.vrect.height, 0.0f, 1.0f);

	R_EndDebugUtilsLabel (cbx);
}

/*
================
R_EmitWirePoint -- johnfitz -- draws a wireframe cross shape for point entities
================
*/
void R_EmitWirePoint (cb_context_t *cbx, vec3_t origin)
{
	const int size = 8;

	QrVertex vertices[6] = {0};

	vertices[0].position[0] = origin[0] - size;
	vertices[0].position[1] = origin[1];
	vertices[0].position[2] = origin[2];
	vertices[1].position[0] = origin[0] + size;
	vertices[1].position[1] = origin[1];
	vertices[1].position[2] = origin[2];
	vertices[2].position[0] = origin[0];
	vertices[2].position[1] = origin[1] - size;
	vertices[2].position[2] = origin[2];
	vertices[3].position[0] = origin[0];
	vertices[3].position[1] = origin[1] + size;
	vertices[3].position[2] = origin[2];
	vertices[4].position[0] = origin[0];
	vertices[4].position[1] = origin[1];
	vertices[4].position[2] = origin[2] - size;
	vertices[5].position[0] = origin[0];
	vertices[5].position[1] = origin[1];
	vertices[5].position[2] = origin[2] + size;

	for (int i = 0; i < (int)countof (vertices); i++)
	{
		vertices[i].packedColor = RT_PACKED_COLOR_WHITE;
	}

	QrRasterizedGeometryUploadInfo info = {
		.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT,
		.vertexCount = countof (vertices),
		.pVertices = vertices,
		.indexCount = 0,
		.pIndices = NULL,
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

/*
================
R_EmitWireBox -- johnfitz -- draws one axis aligned bounding box
================
*/
void R_EmitWireBox (cb_context_t *cbx, vec3_t mins, vec3_t maxs)
{
	const static uint32_t box_indices[24] = {0, 1, 2, 3, 4, 5, 6, 7, 0, 4, 1, 5, 2, 6, 3, 7, 0, 2, 1, 3, 4, 6, 5, 7};

	QrVertex vertices[8] = {0};

	for (int i = 0; i < 8; ++i)
	{
		vertices[i].position[0] = ((i % 2) < 1) ? mins[0] : maxs[0];
		vertices[i].position[1] = ((i % 4) < 2) ? mins[1] : maxs[1];
		vertices[i].position[2] = ((i % 8) < 4) ? mins[2] : maxs[2];
		vertices[i].packedColor = RT_PACKED_COLOR_WHITE;
	}

	QrRasterizedGeometryUploadInfo info = {
		.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT,
		.vertexCount = countof (vertices),
		.pVertices = vertices,
		.indexCount = countof (box_indices),
		.pIndices = box_indices,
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

/*
================
R_ShowBoundingBoxes -- johnfitz

draw bounding boxes -- the server-side boxes, not the renderer cullboxes
================
*/
void R_ShowBoundingBoxes (cb_context_t *cbx)
{
	extern edict_t *sv_player;
	vec3_t          mins, maxs;
	edict_t        *ed;
	int             i;

	if (!r_showbboxes.value || cl.maxclients > 1 || !r_drawentities.value || !sv.active)
		return;

	R_BeginDebugUtilsLabel (cbx, "show bboxes");

	PR_SwitchQCVM (&sv.qcvm);
	for (i = 0, ed = NEXT_EDICT (qcvm->edicts); i < qcvm->num_edicts; i++, ed = NEXT_EDICT (ed))
	{
		if (ed == sv_player)
			continue; // don't draw player's own bbox

		if (ed->v.mins[0] == ed->v.maxs[0] && ed->v.mins[1] == ed->v.maxs[1] && ed->v.mins[2] == ed->v.maxs[2])
		{
			// point entity
			R_EmitWirePoint (cbx, ed->v.origin);
		}
		else
		{
			// box entity
			VectorAdd (ed->v.mins, ed->v.origin, mins);
			VectorAdd (ed->v.maxs, ed->v.origin, maxs);
			R_EmitWireBox (cbx, mins, maxs);
		}
	}
	PR_SwitchQCVM (NULL);

	R_EndDebugUtilsLabel (cbx);
}


/*
================
R_ShowTris -- johnfitz
================
*/
void R_ShowTris (cb_context_t *cbx)
{
	extern cvar_t r_particles;
	int           i;

	if (r_showtris.value < 1 || r_showtris.value > 2 || cl.maxclients > 1 || !vulkan_globals.non_solid_fill)
		return;

	R_BeginDebugUtilsLabel (cbx, "show tris");
	if (r_drawworld.value)
		R_DrawWorld_ShowTris (cbx);

	if (r_drawentities.value)
	{
		for (i = 0; i < cl_numvisedicts; i++)
		{
			entity_t *currententity = cl_visedicts[i];

			switch (currententity->model->type)
			{
			case mod_brush:
				R_DrawBrushModel_ShowTris (cbx, currententity);
				break;
			case mod_alias:
				R_DrawAliasModel_ShowTris (cbx, currententity);
				break;
			case mod_sprite:
				R_DrawSpriteModel_ShowTris (cbx, currententity);
				break;
			default:
				break;
			}
		}

		// viewmodel
		entity_t *currententity = &cl.viewent;
		if (r_drawviewmodel.value && !chase_active.value && cl.stats[STAT_HEALTH] > 0 && !(cl.items & IT_INVISIBILITY) && currententity->model &&
		    currententity->model->type == mod_alias)
		{
			R_DrawAliasModel_ShowTris (cbx, currententity);
		}
	}

	if (r_particles.value)
	{
		R_DrawParticles_ShowTris (cbx);
#ifdef PSET_SCRIPT
		PScript_DrawParticles_ShowTris (cbx);
#endif
	}

	R_EndDebugUtilsLabel (cbx);
}

/*
================
R_DrawWorldTask
================
*/
void R_DrawWorldTask (void *unused)
{
	double prof_start = RT_Prof_Begin ();

	qrUploadLanePush (vulkan_globals.instance, QR_UPLOAD_LANE_WORLD);

	qrBeginDeferredLightUploads (vulkan_globals.instance, 0);

	const qboolean static_submit = Atomic_ExchangeUInt32 (&rt_require_static_submit, false) != 0;
	const qboolean light_recollect = Atomic_ExchangeUInt32 (&rt_require_world_light_recollect, false) != 0;

	if (static_submit && !RT_ChainFullFrame ())
	{
		Con_DWarning ("RT: a static submit was deferred; the frame's chains were built before the request\n");

		Atomic_StoreUInt32 (&rt_require_static_submit, true);

		if (light_recollect)
			Atomic_StoreUInt32 (&rt_require_world_light_recollect, true);

		RT_StaticMovableUpdate ();
		qrEndDeferredLightUploads (vulkan_globals.instance);
		qrUploadLanePop (vulkan_globals.instance);
		RT_Prof_End (RT_PROF_WORLD, prof_start);
		RT_CritPath_BeginWave ();
		return;
	}

	if (!static_submit && !light_recollect)
	{
		RT_StaticMovableUpdate ();
		qrEndDeferredLightUploads (vulkan_globals.instance);
		qrUploadLanePop (vulkan_globals.instance);
		RT_Prof_End (RT_PROF_WORLD, prof_start);
		RT_CritPath_BeginWave ();
		return;
	}

	if (!static_submit)
	{
		RT_RecollectWorldEmissiveLights ();
		RT_StaticMovableUpdate ();

		qrEndDeferredLightUploads (vulkan_globals.instance);
		qrUploadLanePop (vulkan_globals.instance);
		RT_Prof_End (RT_PROF_WORLD, prof_start);
		RT_CritPath_BeginWave ();
		return;
	}

	QrResult r;
	
	r = qrBeginStaticGeometries (vulkan_globals.instance);
	QR_CHECK (r);

	cb_context_t *cbx = &vulkan_globals.secondary_cb_contexts[CBX_WORLD_0];
	R_SetupContext (cbx);
	Fog_EnableGFog (cbx);
	R_DrawWorld (cbx);

	RT_StaticMovableUpload (cbx);
	RT_StaticAliasUpload ();
	QR_Physics_StaticChunksUpload ();

	r = qrSubmitStaticGeometries (vulkan_globals.instance);
	QR_CHECK (r);

	Atomic_StoreUInt32 (&rt_require_static_submit, false);
	Atomic_StoreUInt32 (&rt_require_world_light_recollect, false);

	RT_StaticMovableUpdate ();

	qrEndDeferredLightUploads (vulkan_globals.instance);
	qrUploadLanePop (vulkan_globals.instance);
	RT_Prof_End (RT_PROF_WORLD, prof_start);
	RT_CritPath_BeginWave ();
}

/*
================
R_DrawSkyTask
================
*/
static void R_DrawSkyTask (void *unused)
{
	(void)unused;
	const double prof_start = RT_Prof_Begin ();

	R_SetupContext (&vulkan_globals.secondary_cb_contexts[CBX_SKY_AND_WATER]);
	Fog_EnableGFog (&vulkan_globals.secondary_cb_contexts[CBX_SKY_AND_WATER]);
	qrUploadLanePush (vulkan_globals.instance, QR_UPLOAD_LANE_SKY);
	Sky_DrawSky (&vulkan_globals.secondary_cb_contexts[CBX_SKY_AND_WATER]);
	qrUploadLanePop (vulkan_globals.instance);

	RT_Prof_End (RT_PROF_SKY, prof_start);
	RT_CritPath_EndBranch (RT_CRITPATH_SKY);
}

/*
================
R_DrawWaterAnimTask
================
*/
static void R_DrawWaterAnimTask (void *unused)
{
	(void)unused;
	const double prof_start = RT_Prof_Begin ();
	int          worker_idx = 0;
	(void)R_GetWorkerCbContext (&worker_idx);

	qrBeginDeferredLightUploads (vulkan_globals.instance, 1u + (uint32_t)worker_idx);
	R_SetupContext (&vulkan_globals.secondary_cb_contexts[CBX_WATER_ANIM]);
	Fog_EnableGFog (&vulkan_globals.secondary_cb_contexts[CBX_WATER_ANIM]);
	qrUploadLanePush (vulkan_globals.instance, QR_UPLOAD_LANE_WATER);
	R_DrawWorld_Water (&vulkan_globals.secondary_cb_contexts[CBX_WATER_ANIM]);
	qrUploadLanePop (vulkan_globals.instance);
	qrUploadLanePush (vulkan_globals.instance, QR_UPLOAD_LANE_ANIMATED);
	R_DrawWorld_Animated (&vulkan_globals.secondary_cb_contexts[CBX_WATER_ANIM]);
	qrUploadLanePop (vulkan_globals.instance);
	qrEndDeferredLightUploads (vulkan_globals.instance);

	RT_Prof_End (RT_PROF_SKY, prof_start);
	RT_CritPath_EndBranch (RT_CRITPATH_SKY);
}

/*
================
R_DrawEntitiesTask
================
*/
static void R_DrawEntitiesTask (int index, void *unused)
{
	(void)index;
	(void)unused;
	COMPILE_TIME_ASSERT (rt_ents_chunk_slots, RT_PROF_ENTS_CHUNK_5 - RT_PROF_ENTS_CHUNK_0 + 1 == NUM_ENTITIES_CBX);

	const uint32_t total = (uint32_t)rt_num_opaque_edicts;
	if (total == 0u || Atomic_LoadUInt32 (&rt_opaque_batch_cursor) >= total)
		return;

	const double  prof_start = RT_Prof_Begin ();
	int           worker_idx = 0;
	cb_context_t *cbx = R_GetWorkerCbContext (&worker_idx);
	const int     lane_bucket = worker_idx % NUM_ENTITIES_CBX;

	qrBeginDeferredLightUploads (vulkan_globals.instance, 1u + (uint32_t)worker_idx);
	R_SetupContext (cbx);
	Fog_EnableGFog (cbx); // johnfitz
	qrUploadLanePush (vulkan_globals.instance, (uint32_t)(QR_UPLOAD_LANE_ENTITIES_0 + lane_bucket));

	const double prof_chunk = RT_Prof_Begin ();
	for (;;)
	{
		const uint32_t start = Atomic_AddUInt32 (&rt_opaque_batch_cursor, RT_ENTITY_BATCH_SIZE);
		if (start >= total)
			break;
		const uint32_t end = q_min (start + RT_ENTITY_BATCH_SIZE, total);
		R_DrawEntitiesFromList (
			cbx, false, chain_model_0 + lane_bucket, rt_opaque_edicts, (int)start, (int)end, 1);
	}
	RT_Prof_End (RT_PROF_ENTS_CHUNK_0 + lane_bucket, prof_chunk);
	qrUploadLanePop (vulkan_globals.instance);

	qrEndDeferredLightUploads (vulkan_globals.instance);

	RT_Prof_End (RT_PROF_ENTS, prof_start);
	RT_CritPath_EndBranch (RT_CRITPATH_ENTS_0 + lane_bucket);
}

/*
================
R_DrawAlphaEntitiesTask
================
*/
static void R_DrawAlphaEntitiesTask (int index, void *unused)
{
	(void)index;
	(void)unused;

	const uint32_t total = (uint32_t)rt_num_alpha_edicts;
	if (total == 0u || Atomic_LoadUInt32 (&rt_alpha_batch_cursor) >= total)
		return;

	const double  prof_start = RT_Prof_Begin ();
	int           worker_idx = 0;
	cb_context_t *cbx = R_GetWorkerCbContext (&worker_idx);

	R_SetupContext (cbx);
	Fog_EnableGFog (cbx);
	qrBeginDeferredLightUploads (vulkan_globals.instance, 1u + (uint32_t)worker_idx);
	qrUploadLanePush (vulkan_globals.instance, QR_UPLOAD_LANE_ALPHA);

	for (;;)
	{
		const uint32_t start = Atomic_AddUInt32 (&rt_alpha_batch_cursor, RT_ALPHA_BATCH_SIZE);
		if (start >= total)
			break;
		const uint32_t end = q_min (start + RT_ALPHA_BATCH_SIZE, total);
		R_DrawEntitiesFromList (cbx, true, chain_alpha_model, rt_alpha_edicts, (int)start, (int)end, 1);
	}

	qrUploadLanePop (vulkan_globals.instance);
	qrEndDeferredLightUploads (vulkan_globals.instance);

	RT_Prof_End (RT_PROF_ALPHA, prof_start);
	RT_CritPath_EndBranch (RT_CRITPATH_ALPHA);
}

/*
================
R_DrawParticlesTask
================
*/
static void R_DrawParticlesTask (void *unused)
{
	(void)unused;
	double prof_start = RT_Prof_Begin ();

	R_SetupContext (&vulkan_globals.secondary_cb_contexts[CBX_PARTICLES]);
	Fog_EnableGFog (&vulkan_globals.secondary_cb_contexts[CBX_PARTICLES]); // johnfitz
	qrUploadLanePush (vulkan_globals.instance, QR_UPLOAD_LANE_PARTICLES);
	R_DrawSmoke (&vulkan_globals.secondary_cb_contexts[CBX_PARTICLES]);
	R_DrawParticles (&vulkan_globals.secondary_cb_contexts[CBX_PARTICLES]);
#ifdef PSET_SCRIPT
	PScript_DrawParticles (&vulkan_globals.secondary_cb_contexts[CBX_PARTICLES]);
#endif
	qrUploadLanePop (vulkan_globals.instance);

	RT_Prof_End (RT_PROF_PARTICLES, prof_start);
	RT_CritPath_EndBranch (RT_CRITPATH_PARTICLES);
}

/*
================
R_DrawViewModelTask
================
*/
static void R_DrawViewModelTask (void *unused)
{
	(void)unused;
	int           worker_idx = 0;
	cb_context_t *cbx = R_GetWorkerCbContext (&worker_idx);
	const double  prof_start = RT_Prof_Begin ();

	qrBeginDeferredLightUploads (vulkan_globals.instance, 1u + (uint32_t)worker_idx);
	qrUploadLanePush (vulkan_globals.instance, QR_UPLOAD_LANE_VIEWMODEL);
	R_SetupContext (cbx);
	R_DrawViewModel (cbx); // johnfitz -- moved here from R_RenderView
	qrUploadLanePop (vulkan_globals.instance);
	qrEndDeferredLightUploads (vulkan_globals.instance);

	RT_Prof_End (RT_PROF_VIEWMODEL_DRAW, prof_start);
}

/*
================
R_SceneFlushTask
================
*/
static void R_SceneFlushTask (void *unused)
{
	(void)unused;
	double prof_task = RT_Prof_Begin ();
	double prof_start;

	qrUploadLanePush (vulkan_globals.instance, QR_UPLOAD_LANE_VIEWMODEL);

	R_SetupContext (&vulkan_globals.secondary_cb_contexts[CBX_VIEW_MODEL]);

	prof_start = RT_Prof_Begin ();
	QR_CHECK (qrFlushDeferredLightUploads (vulkan_globals.instance));
	RT_Prof_End (RT_PROF_LIGHT_FLUSH, prof_start);

	prof_start = RT_Prof_Begin ();
	RT_UploadAllElights (); // RT
	RT_Prof_End (RT_PROF_ELIGHTS, prof_start);

	R_ShowTris (&vulkan_globals.secondary_cb_contexts[CBX_VIEW_MODEL]);          // johnfitz
	R_ShowBoundingBoxes (&vulkan_globals.secondary_cb_contexts[CBX_VIEW_MODEL]); // johnfitz

	prof_start = RT_Prof_Begin ();
	RT_UploadAllWorldModelLights (); // RT
	RT_Prof_End (RT_PROF_WMODEL_LIGHTS, prof_start);

	prof_start = RT_Prof_Begin ();
	RT_UploadAllTeleports (); // RT
	RT_Prof_End (RT_PROF_TELEPORTS, prof_start);
	RT_Effects_UploadFrame (); // after every entity task: cl_visedicts is complete
	RT_Distortion_UploadFrame (); // collects distortions produced by RT_Effects_UploadFrame
	R_PinnedNails_Upload ();
	QR_Physics_UploadChunks ();
	qrUploadLanePop (vulkan_globals.instance);
	prof_start = RT_Prof_Begin ();
	RT_LightGridReachFlush ();
	RT_Prof_End (RT_PROF_GRID_REACH, prof_start);

	RT_Prof_End (RT_PROF_VIEWMODEL, prof_task);
	RT_CritPath_EndViewModel ();
}

/*
================
R_ReportFrameSpeeds
================
*/
void R_ReportFrameSpeeds (void)
{
	if (rt_render_view_start_time <= 0.0)
		return;

	const double elapsed = Sys_DoubleTime () - rt_render_view_start_time;
	rt_render_view_start_time = 0.0;
	rt_world_draw_ms = (float)(elapsed * 1000.0);

	if (r_pos.value)
		Con_Printf (
			"x %i y %i z %i (pitch %i yaw %i roll %i)\n", (int)cl.entities[cl.viewentity].origin[0],
			(int)cl.entities[cl.viewentity].origin[1], (int)cl.entities[cl.viewentity].origin[2],
			(int)cl.viewangles[PITCH], (int)cl.viewangles[YAW], (int)cl.viewangles[ROLL]);
	else if (r_speeds.value == 2)
		Con_Printf (
			"%6.3f ms  %4u/%4u wpoly %4u/%4u epoly %4u/%4u sky\n", elapsed * 1000.0,
			Atomic_LoadUInt32 (&rs_brushpolys), Atomic_LoadUInt32 (&rs_brushpasses),
			Atomic_LoadUInt32 (&rs_aliaspolys), Atomic_LoadUInt32 (&rs_aliaspasses),
			Atomic_LoadUInt32 (&rs_skypolys), Atomic_LoadUInt32 (&rs_skypasses));
	else if (r_speeds.value)
		Con_Printf (
			"%3i ms  %4i wpoly %4i epoly\n", (int)(elapsed * 1000.0),
			(int)Atomic_LoadUInt32 (&rs_brushpolys), (int)Atomic_LoadUInt32 (&rs_aliaspolys));
}

/*
================
R_EnsurePartitionScratch
================
*/
static void R_EnsurePartitionScratch (void)
{
	const int needed_partition_cap = q_max (cl_maxvisedicts, cl_numvisedicts);
	if (needed_partition_cap > rt_partition_edicts_cap)
	{
		const size_t part_bytes = sizeof (uintptr_t) * (size_t)needed_partition_cap;
		rt_opaque_edicts = (entity_t **)Mem_Realloc ((void *)rt_opaque_edicts, part_bytes);
		rt_alpha_edicts = (entity_t **)Mem_Realloc ((void *)rt_alpha_edicts, part_bytes);
		rt_sky_brush_edicts = (entity_t **)Mem_Realloc ((void *)rt_sky_brush_edicts, part_bytes);
		rt_partition_edicts_cap = needed_partition_cap;
	}

	uint32_t needed_dedup_cap = 16u;
	while (needed_dedup_cap < (uint32_t)needed_partition_cap * 2u && needed_dedup_cap < (1u << 24))
		needed_dedup_cap <<= 1u;
	if (needed_dedup_cap > rt_partition_dedup_cap)
	{
		rt_partition_dedup_keys =
			(const void **)Mem_Realloc ((void *)rt_partition_dedup_keys, sizeof (const void *) * needed_dedup_cap);
		rt_partition_dedup_stamps =
			(uint32_t *)Mem_Realloc ((void *)rt_partition_dedup_stamps, sizeof (uint32_t) * needed_dedup_cap);
		rt_partition_dedup_cap = needed_dedup_cap;
		RT_PtrDedupInit (&rt_partition_dedup, rt_partition_dedup_keys, rt_partition_dedup_stamps, rt_partition_dedup_cap);
	}
}

/*
================
R_ResetRenderStats
================
*/
static void R_ResetRenderStats (void)
{
	Atomic_StoreUInt32 (&rs_brushpolys, 0u);
	Atomic_StoreUInt32 (&rs_aliaspolys, 0u);
	Atomic_StoreUInt32 (&rs_covered_surfaces, 0u);
	Atomic_StoreUInt32 (&rs_covered_models, 0u);
	Atomic_StoreUInt32 (&rs_covered_emissive_us, 0u);
	Atomic_StoreUInt32 (&rs_skypolys, 0u);
	Atomic_StoreUInt32 (&rs_particles, 0u);
	Atomic_StoreUInt32 (&rs_aliaspasses, 0u);
	Atomic_StoreUInt32 (&rs_skypasses, 0u);
	Atomic_StoreUInt32 (&rs_brushpasses, 0u);
}

/*
================
R_RenderView
================
*/
void R_RenderView (task_handle_t begin_rendering_task, task_handle_t setup_frame_task, task_handle_t draw_done_task)
{
	if (!cl.worldmodel)
		Sys_Error ("R_RenderView: NULL worldmodel");

	rt_gui_draw_done_task = INVALID_TASK_HANDLE;

	RT_ColorsRefresh ();

	if (RT_StaticAliasNeedsSubmit () || RT_StaticBrushNeedsSubmit ())
		Atomic_StoreUInt32 (&rt_require_static_submit, true);

	if (Atomic_LoadUInt32 (&rt_require_static_submit) != 0)
	{
		RT_StaticMovablePrepare ();
		RT_StaticAliasPrepare ();
		QR_Physics_StaticChunksPrepare ();
	}

	R_EnsurePartitionScratch ();

	rt_render_view_start_time = Sys_DoubleTime ();

	// johnfitz -- rendering statistics
	R_ResetRenderStats ();

	{
		task_handle_t before_mark = Task_AllocateAndAssignFunc (R_SetupViewBeforeMark, NULL, 0);
		Task_AddDependency (setup_frame_task, before_mark);
		Task_AddDependency (begin_rendering_task, setup_frame_task);
		Task_AddDependency (begin_rendering_task, before_mark);

		task_handle_t store_efrags = INVALID_TASK_HANDLE;
		task_handle_t cull_surfaces = INVALID_TASK_HANDLE;
		task_handle_t chain_surfaces = INVALID_TASK_HANDLE;
		R_MarkSurfaces (before_mark, &store_efrags, &cull_surfaces, &chain_surfaces);

		task_handle_t draw_world_task = Task_AllocateAndAssignFunc (R_DrawWorldTask, NULL, 0);
		Task_AddDependency (chain_surfaces, draw_world_task);
		Task_AddDependency (begin_rendering_task, draw_world_task);
		Task_AddDependency (draw_world_task, draw_done_task);

		task_handle_t partition_visedicts = Task_AllocateAndAssignFunc (R_PartitionVisEdictsTask, NULL, 0);
		Task_AddDependency (store_efrags, partition_visedicts);
		Task_AddDependency (draw_world_task, partition_visedicts);

		const int num_workers = q_max (1, q_min (Tasks_NumWorkers (), MAX_TASK_WORKERS));

		task_handle_t draw_sky_task = Task_AllocateAndAssignFunc (R_DrawSkyTask, NULL, 0);
		Task_AddDependency (partition_visedicts, draw_sky_task);
		Task_AddDependency (chain_surfaces, draw_sky_task);
		Task_AddDependency (draw_world_task, draw_sky_task);
		Task_AddDependency (begin_rendering_task, draw_sky_task);

		task_handle_t draw_water_anim_task = Task_AllocateAndAssignFunc (R_DrawWaterAnimTask, NULL, 0);
		Task_AddDependency (partition_visedicts, draw_water_anim_task);
		Task_AddDependency (chain_surfaces, draw_water_anim_task);
		Task_AddDependency (draw_world_task, draw_water_anim_task);
		Task_AddDependency (begin_rendering_task, draw_water_anim_task);

		task_handle_t draw_entities_task =
			Task_AllocateAndAssignIndexedFunc (R_DrawEntitiesTask, num_workers, NULL, 0);
		Task_AddDependency (partition_visedicts, draw_entities_task);
		Task_AddDependency (draw_world_task, draw_entities_task);
		Task_AddDependency (begin_rendering_task, draw_entities_task);

		task_handle_t draw_alpha_entities_task =
			Task_AllocateAndAssignIndexedFunc (R_DrawAlphaEntitiesTask, num_workers, NULL, 0);
		Task_AddDependency (partition_visedicts, draw_alpha_entities_task);
		Task_AddDependency (draw_world_task, draw_alpha_entities_task);
		Task_AddDependency (begin_rendering_task, draw_alpha_entities_task);

		task_handle_t draw_particles_task = Task_AllocateAndAssignFunc (R_DrawParticlesTask, NULL, 0);
		Task_AddDependency (before_mark, draw_particles_task);
		Task_AddDependency (draw_world_task, draw_particles_task);
		Task_AddDependency (begin_rendering_task, draw_particles_task);

		task_handle_t draw_view_model_task = Task_AllocateAndAssignFunc (R_DrawViewModelTask, NULL, 0);
		Task_AddDependency (before_mark, draw_view_model_task);
		Task_AddDependency (partition_visedicts, draw_view_model_task);
		Task_AddDependency (draw_world_task, draw_view_model_task);
		Task_AddDependency (begin_rendering_task, draw_view_model_task);

		task_handle_t scene_flush_task = Task_AllocateAndAssignFunc (R_SceneFlushTask, NULL, 0);
		Task_AddDependency (before_mark, scene_flush_task);
		Task_AddDependency (begin_rendering_task, scene_flush_task);
		Task_AddDependency (draw_world_task, scene_flush_task);
		Task_AddDependency (draw_sky_task, scene_flush_task);
		Task_AddDependency (draw_water_anim_task, scene_flush_task);
		Task_AddDependency (draw_entities_task, scene_flush_task);
		Task_AddDependency (draw_alpha_entities_task, scene_flush_task);
		Task_AddDependency (draw_particles_task, scene_flush_task);
		Task_AddDependency (draw_view_model_task, scene_flush_task);
		Task_AddDependency (scene_flush_task, draw_done_task);

		// The GUI debug overlays (DTAL arrows) depend on scene upload and view
		// matrix setup completing before SCR_DrawGUI runs.
		rt_gui_draw_done_task = scene_flush_task;

		task_handle_t tasks[] = {before_mark,
		                         store_efrags,
		                         draw_world_task,
		                         partition_visedicts,
		                         draw_sky_task,
		                         draw_water_anim_task,
		                         draw_entities_task,
		                         draw_alpha_entities_task,
		                         draw_particles_task,
		                         draw_view_model_task,
		                         scene_flush_task};
		Tasks_Submit ((sizeof (tasks) / sizeof (task_handle_t)), tasks);
		if (store_efrags != cull_surfaces)
		{
			Task_Submit (cull_surfaces);
			Task_Submit (chain_surfaces);
		}
	}
}
